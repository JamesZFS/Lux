"""Generate matched Lux fixtures from the supplied Mitsuba XML."""

import argparse
import json
import math
import os
import xml.etree.ElementTree as ET
from functools import lru_cache
from pathlib import Path

import drjit as dr
import mitsuba as mi

from scripts.format_lux import format_lux


def prop(node, name, fallback=None):
    child = node.find(f'*[@name="{name}"]')
    return child.get("value", fallback) if child is not None else fallback


def rgb(text):
    return [float(v) for v in text.replace(",", " ").split()]


def columns(node):
    matrix = node.find("transform/matrix")
    if matrix is None:
        return [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1]
    row = rgb(matrix.get("value"))
    return [row[4 * r + c] for c in range(4) for r in range(4)]


@lru_cache
def coat_data(kind, eta, alpha):
    """Read the diffuse response of Mitsuba's coat, independently of scene radiance."""
    if mi.variant() is None:
        variant = os.getenv("MITSUBA_VARIANT")
        if not variant:
            raise RuntimeError(
                "Set MITSUBA_VARIANT to an RGB variant for BSDF queries."
            )
        mi.set_variant(variant)
    config = {"type": kind, "int_ior": eta, "ext_ior": 1.0, "diffuse_reflectance": 0.5}
    if kind == "roughplastic":
        config.update(alpha=alpha, distribution="ggx")
    linear = mi.load_dict(dict(config, nonlinear=False))
    nonlinear = mi.load_dict(dict(config, nonlinear=True))
    ctx = mi.BSDFContext()
    ctx.component = 1

    def diffuse(bsdf, cosine):
        si = mi.SurfaceInteraction3f()
        si.wi = mi.Vector3f(math.sqrt(1 - cosine * cosine), 0, cosine)
        return float(dr.slice(bsdf.eval(ctx, si, mi.Vector3f(0, 0, 1))[0], 0))

    normal = diffuse(linear, 1)
    ratio = diffuse(nonlinear, 1) / normal
    internal = (1 - ratio) / (1 - 0.5 * ratio)
    return {
        "diffuseScale": normal * math.pi * (1 - internal) * 2,
        "internalReflectance": internal,
        "transmission": [
            diffuse(linear, max(1e-6, i / 255)) / normal for i in range(256)
        ],
    }


def material(node):
    extras = {}
    while node.get("type") in ("twosided", "mask", "bumpmap"):
        kind = node.get("type")
        if kind == "mask":
            extras["opacity"] = {
                "file": prop(node.find('texture[@name="opacity"]'), "filename")
            }
        if kind == "bumpmap":
            raise ValueError(
                "A referenced bump wrapper is outside the interior sync subset"
            )
        node = node.find("bsdf")
    kind = node.get("type")
    eta = float(prop(node, "int_ior", "1.5")) / float(prop(node, "ext_ior", "1"))
    result = {}
    if kind == "blendbsdf":
        # A Lambertian sheet is represented in Mitsuba as a blend of
        # two-sided diffuse reflection and a purely diffuse transmission lobe.
        reflection, transmission = node.findall("bsdf")
        if (
            reflection.get("type") != "twosided"
            or reflection.find("bsdf").get("type") != "diffuse"
            or transmission.get("type") != "principledthin"
            or float(prop(transmission, "diff_trans", "0")) != 2
            or float(prop(transmission, "spec_trans", "1")) != 0
        ):
            raise ValueError("Unsupported blend for a Lambertian sheet")
        weight = float(prop(node, "weight"))
        result = {
            "type": "diffusetransmission",
            "reflectance": [
                (1 - weight) * value
                for value in rgb(prop(reflection.find("bsdf"), "reflectance"))
            ],
            "transmittance": [
                weight * value for value in rgb(prop(transmission, "base_color"))
            ],
        }
    elif kind in ("diffuse", "plastic", "roughplastic"):
        result["type"] = "diffuse" if kind == "diffuse" else "plastic"
        key = "reflectance" if kind == "diffuse" else "diffuse_reflectance"
        texture = node.find(f'texture[@name="{key}"]')
        if texture is not None:
            result["texture"] = {"file": prop(texture, "filename")}
        else:
            result["reflectance"] = rgb(prop(node, key, ".5 .5 .5"))
        if kind != "diffuse":
            alpha = float(prop(node, "alpha", "0"))
            if kind == "roughplastic":
                assert prop(node, "distribution") == "ggx"
            result.update(
                roughness=alpha,
                eta=eta,
                nonlinear=prop(node, "nonlinear") == "true",
                **coat_data(kind, eta, alpha),
            )
    elif kind in ("dielectric", "thindielectric"):
        result.update(
            type="dielectric" if kind == "dielectric" else "thinDielectric", eta=eta
        )
    elif kind in ("conductor", "roughconductor"):
        tint = rgb(prop(node, "specular_reflectance", "1 1 1"))
        if prop(node, "material") == "none":
            result.update(type="mirror", reflectance=tint)
        else:
            if kind == "roughconductor":
                assert prop(node, "distribution") == "ggx"
            result.update(
                type="conductor",
                eta=rgb(prop(node, "eta")),
                k=rgb(prop(node, "k")),
                reflectance=tint,
                roughness=float(prop(node, "alpha", "0")),
                smithMasking="separable",
            )
    else:
        raise ValueError(f"Unsupported material {kind}")
    return result, extras


def scene(folder):
    xml = ET.parse(folder / "scene.xml").getroot()
    defaults = {n.get("name"): n.get("value") for n in xml.findall("default")}
    sensor = xml.find("sensor")
    matrix = columns(sensor)
    width, height = [
        int(defaults[prop(sensor.find("film"), key)[1:]]) for key in ("width", "height")
    ]
    fov = float(prop(sensor, "fov"))
    fov = math.degrees(
        2 * math.atan(math.tan(math.radians(fov) / 2) * min(width, height) / width)
    )
    eye = matrix[12:15]
    target = [p + d for p, d in zip(eye, matrix[8:11])]
    depth = int(defaults[prop(xml.find("integrator"), "max_depth")[1:]]) - 1
    materials, extras = {}, {}
    # A reference to a named child bypasses any unnamed wrapper around it.
    named = {node.get("id"): node for node in xml.iter("bsdf") if node.get("id")}
    for name in {
        node.get("id")
        for node in xml.findall("shape/ref")
        if node.get("name") not in ("interior", "exterior")
    }:
        materials[name], extras[name] = material(named[name])
    materials = dict(sorted(materials.items()))
    media, phases = {}, {}
    named_media = {node.get("id"): node for node in xml.findall("medium")}

    def register_medium(name, medium):
        if name in media:
            return
        if medium.get("type") != "homogeneous":
            raise ValueError(f"Unsupported medium type for {name}")
        scale = float(prop(medium, "scale", "1"))
        phase = medium.find("phase")
        phase_type = phase.get("type") if phase is not None else "isotropic"
        phase_data = {"type": phase_type}
        if phase_type == "hg":
            phase_data["g"] = float(prop(phase, "g", "0"))
        elif phase_type != "isotropic":
            raise ValueError(f"Unsupported phase function {phase_type}")
        phases[name] = phase_data
        media[name] = {
            "type": "homogeneous",
            "mu_t": [scale * value for value in rgb(prop(medium, "sigma_t", "1"))],
            "albedo": rgb(prop(medium, "albedo", "0.75")),
            "phase": name,
        }
        for field in ("mu_t", "albedo"):
            if len(media[name][field]) == 1:
                media[name][field] = media[name][field][0]

    meshes = []
    for i, node in enumerate(xml.findall("shape")):
        ref = next(
            (
                ref
                for ref in node.findall("ref")
                if ref.get("name") not in ("interior", "exterior")
            ),
            None,
        )
        if ref is None:
            name = f"inline-{i}"
            materials[name], extras[name] = material(node.find("bsdf"))
        else:
            name = ref.get("id")
        mat = columns(node)
        mesh = dict(type="mesh", material=name, matrix=mat, **extras[name])
        kind = node.get("type")
        if kind == "obj":
            mesh.update(
                file=prop(node, "filename"),
                faceNormals=prop(node, "face_normals") == "true",
            )
        elif kind in ("rectangle", "disk"):
            if kind == "rectangle":
                mesh.update(
                    positions=[-1, -1, 0, 1, -1, 0, 1, 1, 0, -1, 1, 0],
                    indices=[0, 1, 2, 0, 2, 3],
                    uv=[[0, 1], [1, 1], [1, 0], [0, 0]],
                )
            else:
                n = 128
                mesh.update(
                    positions=[0, 0, 0]
                    + [
                        v
                        for j in range(n)
                        for v in (
                            math.cos(2 * math.pi * j / n),
                            math.sin(2 * math.pi * j / n),
                            0,
                        )
                    ],
                    indices=[v for j in range(n) for v in (0, j + 1, (j + 1) % n + 1)],
                )
            det = sum(
                mat[j]
                * (
                    mat[4 + (j + 1) % 3] * mat[8 + (j + 2) % 3]
                    - mat[4 + (j + 2) % 3] * mat[8 + (j + 1) % 3]
                )
                for j in range(3)
            )
            if det < 0:
                inds = mesh["indices"]
                for j in range(0, len(inds), 3):
                    inds[j + 1], inds[j + 2] = inds[j + 2], inds[j + 1]
        else:
            raise ValueError(f"Unsupported shape {kind}")
        for side in ("interior", "exterior"):
            medium = node.find(f'medium[@name="{side}"]')
            ref = node.find(f'ref[@name="{side}"]')
            if medium is not None:
                name = medium.get("id") or f"shape-{i}-{side}"
            elif ref is not None:
                name = ref.get("id")
                medium = named_media[name]
            else:
                continue
            register_medium(name, medium)
            mesh[side] = name
        emitter = node.find("emitter")
        if emitter is not None:
            assert emitter.get("type") == "area"
            mesh["emission"] = rgb(prop(emitter, "radiance"))
        meshes.append(mesh)
    result = {
        "camera": {
            "origin": eye,
            "target": target,
            "up": matrix[4:7],
            "flipX": True,
            "fov": fov,
        },
        "resolution": [width, height],
        "depth": depth,
        "spp": 64,
        "filter": "triangle",
        "output": "LuxRender.exr",
        "materials": materials,
        "scene": [],
    }
    for emitter in xml.findall("emitter"):
        kind = emitter.get("type")
        if kind == "envmap":
            # Pair this fixture with its existing Lux equal-area environment.
            # The XML uses a latitude-longitude reprojection of that same map.
            existing = json.loads((folder / "scene.lux").read_text())
            result["environment"] = existing["environment"]
        elif kind == "directional":
            direction = emitter.find('vector[@name="direction"]')
            result["scene"].append(
                {
                    "type": "distantLight",
                    "direction": [-float(direction.get(axis)) for axis in "xyz"],
                    "intensity": rgb(prop(emitter, "irradiance")),
                }
            )
        else:
            raise ValueError(f"Unsupported emitter {kind}")
    if media:
        result.update(media=media, phases=phases)
    result["scene"].extend(meshes)
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("scene", type=Path, nargs="+")
    for folder in parser.parse_args().scene:
        (folder / "scene.lux").write_text(format_lux(scene(folder)), encoding="utf-8")
