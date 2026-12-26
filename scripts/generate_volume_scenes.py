"""Generate matching Lux, Mitsuba and PBRT homogeneous-volume fixtures."""

import argparse
import json
from collections import Counter
from itertools import pairwise
from pathlib import Path
from xml.etree import ElementTree as ET

import numpy as np
import OpenEXR
from format_lux import format_lux

ROOT = Path(__file__).resolve().parents[1]
SCENES = ROOT / "scenes"


def numbers(values):
    return " ".join(f"{float(value):.9g}" for value in values)


def rgb(value):
    return np.broadcast_to(np.asarray(value, dtype=float), (3,))


def parameter(node, tag, name, value):
    ET.SubElement(node, tag, name=name, value=str(value))


def matrix(node, value):
    transform = ET.SubElement(node, "transform", name="to_world")
    ET.SubElement(transform, "matrix", value=numbers(value.ravel()))


def ply(path, points, faces, normals=None):
    """Write a triangle mesh usable by all three renderers."""
    lines = ["ply", "format ascii 1.0", f"element vertex {len(points)}"]
    lines.extend(f"property float {axis}" for axis in "xyz")
    if normals is not None:
        lines.extend(f"property float n{axis}" for axis in "xyz")
        points = np.column_stack((points, normals))
    lines += [
        f"element face {len(faces)}",
        "property list uchar int vertex_indices",
        "end_header",
    ]
    lines.extend(numbers(point) for point in points)
    lines.extend("3 " + " ".join(map(str, face)) for face in faces)
    path.write_text("\n".join(lines) + "\n", encoding="ascii")


def camera_basis(camera):
    def unit(v):
        return v / np.linalg.norm(v)

    eye = np.asarray(camera["origin"])
    forward = unit(np.asarray(camera["target"]) - eye)
    left = unit(np.cross(camera["up"], forward))
    up = np.cross(forward, left)
    right = -left if camera.get("flipX") else left
    return eye, right, up, forward


def export(
    folder,
    scene,
    mitsuba_environment=None,
    *,
    reference_integrator="volpathmis",
    sample_medium_emitters=True,
):
    """Export the common fixture subset with identical shapes and coefficients."""
    folder.mkdir(parents=True, exist_ok=True)
    (folder / "scene.lux").write_text(format_lux(scene), encoding="utf-8")
    root = ET.Element("scene", version="3.0.0")
    integrator = ET.SubElement(root, "integrator", type=reference_integrator)
    parameter(integrator, "integer", "max_depth", scene["depth"] + 1)
    sensor = ET.SubElement(root, "sensor", type="perspective")
    camera = scene["camera"]
    parameter(sensor, "float", "fov", camera["fov"])
    parameter(sensor, "string", "fov_axis", "smaller")
    eye, right, up, forward = camera_basis(camera)
    pose = np.eye(4)
    pose[:3, :] = np.column_stack((-right, up, forward, eye))
    matrix(sensor, pose)
    sampler = ET.SubElement(sensor, "sampler", type="independent")
    parameter(sampler, "integer", "sample_count", scene["spp"])
    film = ET.SubElement(sensor, "film", type="hdrfilm")
    width, height = scene["resolution"]
    parameter(film, "integer", "width", width)
    parameter(film, "integer", "height", height)
    parameter(film, "string", "file_format", "openexr")
    parameter(film, "string", "pixel_format", "rgb")
    parameter(film, "string", "component_format", "float32")
    ET.SubElement(
        film, "rfilter", type="tent" if scene["filter"] == "triangle" else "box"
    )

    view = np.eye(4)
    view[:3, :3] = np.stack((right, up, forward))
    view[:3, 3] = -(view[:3, :3] @ eye)
    pbrt = [
        f'Integrator "volpath" "integer maxdepth" [{scene["depth"]}]',
        f"Transform [{numbers(view.T.ravel())}]",
        f'Camera "perspective" "float fov" [{camera["fov"]}]',
        f'Sampler "independent" "integer pixelsamples" [{scene["spp"]}]',
        (
            f'Film "rgb" "integer xresolution" [{width}] "integer yresolution" [{height}] '
            '"string filename" ["PbrtRender.exr"]'
        ),
        (
            'PixelFilter "triangle" "float xradius" [1] "float yradius" [1]'
            if scene["filter"] == "triangle"
            else 'PixelFilter "box"'
        ),
        "WorldBegin",
    ]
    volumes = scene["media"]
    for name, medium in volumes.items():
        node = ET.SubElement(root, "medium", type="homogeneous", id=name)
        mu_t, albedo = rgb(medium["mu_t"]), rgb(medium["albedo"])
        # Mitsuba stores RGB extinction as a bounded spectrum times a density scale.
        scale = max(1.0, float(mu_t.max()))
        parameter(node, "float", "scale", scale)
        parameter(node, "rgb", "sigma_t", numbers(mu_t / scale))
        parameter(node, "rgb", "albedo", numbers(albedo))
        phase = scene["phases"][medium["phase"]]
        phase_node = ET.SubElement(node, "phase", type=phase["type"])
        if phase["type"] == "hg":
            parameter(phase_node, "float", "g", phase["g"])
        if not sample_medium_emitters or any(
            obj.get("interior") == name
            and scene["materials"][obj["material"]]["type"] == "dielectric"
            for obj in scene["scene"]
        ):
            parameter(node, "boolean", "sample_emitters", "false")
        pbrt.append(
            f'MakeNamedMedium "{name}" "string type" ["homogeneous"] '
            f'"rgb sigma_a" [{numbers(mu_t * (1 - albedo))}] '
            f'"rgb sigma_s" [{numbers(mu_t * albedo)}] "float g" [{phase.get("g", 0)}]'
        )

    for name, material in scene["materials"].items():
        kind = material["type"]
        if kind == "diffuse":
            outer = ET.SubElement(root, "bsdf", type="twosided", id=name)
            node = ET.SubElement(outer, "bsdf", type="diffuse")
            reflectance = numbers(rgb(material["reflectance"]))
            parameter(node, "rgb", "reflectance", reflectance)
            pbrt.append(
                f'MakeNamedMaterial "{name}" "string type" ["diffuse"] '
                f'"rgb reflectance" [{reflectance}]'
            )
        elif kind == "dielectric":
            node = ET.SubElement(root, "bsdf", type=kind, id=name)
            parameter(node, "float", "int_ior", material["eta"])
            parameter(node, "float", "ext_ior", 1)
            pbrt.append(
                f'MakeNamedMaterial "{name}" "string type" ["dielectric"] '
                f'"float eta" [{material["eta"]}]'
            )
        else:
            assert kind == "null"
            ET.SubElement(root, "bsdf", type=kind, id=name)

    models = folder / "models"
    for index, obj in enumerate(scene["scene"]):
        kind = obj["type"]
        if kind == "sphere":
            shape = ET.SubElement(root, "shape", type="sphere")
            parameter(shape, "point", "center", numbers(obj["center"]))
            parameter(shape, "float", "radius", obj["radius"])
        else:
            shape = ET.SubElement(root, "shape", type="ply")
            filename = obj.get("file")
            if filename is None:
                models.mkdir(exist_ok=True)
                filename = f"models/mesh-{index:02}.ply"
                ply(
                    folder / filename,
                    np.asarray(obj["positions"]).reshape(-1, 3),
                    np.asarray(obj["indices"]).reshape(-1, 3),
                    obj.get("normals"),
                )
            parameter(shape, "string", "filename", filename)
            if "matrix" in obj:
                matrix(shape, np.asarray(obj["matrix"]).reshape(4, 4).T)
            if "normals" not in obj and "file" not in obj:
                parameter(shape, "boolean", "face_normals", "true")

        material = obj["material"]
        ET.SubElement(shape, "ref", id=material)
        for side in ("interior", "exterior"):
            if obj.get(side):
                ET.SubElement(shape, "ref", name=side, id=obj[side])
        pbrt.append("AttributeBegin")
        if "matrix" in obj:
            pbrt.append(f"ConcatTransform [{numbers(obj['matrix'])}]")
        if scene["materials"][material]["type"] == "null":
            pbrt.append('Material "interface"')
        else:
            pbrt.append(f'NamedMaterial "{material}"')
        if obj.get("interior") or obj.get("exterior"):
            pbrt.append(
                f'MediumInterface "{obj.get("interior", "")}" "{obj.get("exterior", "")}"'
            )
        if "emission" in obj:
            radiance = numbers(rgb(obj["emission"]))
            parameter(
                ET.SubElement(shape, "emitter", type="area"),
                "rgb",
                "radiance",
                radiance,
            )
            pbrt.append(f'AreaLightSource "diffuse" "rgb L" [{radiance}]')
        if kind == "sphere":
            pbrt.append(f"Translate {numbers(obj['center'])}")
            pbrt.append(f'Shape "sphere" "float radius" [{obj["radius"]}]')
        elif "file" in obj:
            pbrt.append(f'Shape "plymesh" "string filename" ["{filename}"]')
        else:
            text = (
                f'Shape "trianglemesh" "point3 P" [{numbers(obj["positions"])}] '
                f'"integer indices" [{" ".join(map(str, obj["indices"]))}]'
            )
            if "normals" in obj:
                text += f' "normal N" [{numbers(np.asarray(obj["normals"]).ravel())}]'
            pbrt.append(text)
        pbrt.append("AttributeEnd")
    if mitsuba_environment is not None:
        root.append(mitsuba_environment)
        filename = scene["environment"]["file"]
        pbrt.append(f'LightSource "infinite" "string filename" ["{filename}"]')
    elif "environment" in scene:
        radiance = numbers(rgb(scene["environment"]))
        parameter(
            ET.SubElement(root, "emitter", type="constant"), "rgb", "radiance", radiance
        )
        pbrt.append(f'LightSource "infinite" "rgb L" [{radiance}]')
    tree = ET.ElementTree(root)
    ET.indent(tree, space="    ")
    tree.write(folder / "scene.xml", encoding="utf-8", xml_declaration=True)
    (folder / "scene.pbrt").write_text("\n".join(pbrt) + "\n", encoding="utf-8")


def quad(material, corners, **properties):
    return dict(
        type="mesh",
        material=material,
        positions=np.ravel(corners).tolist(),
        indices=[0, 1, 2, 0, 2, 3],
        **properties,
    )


def cbox_fog():
    scene = json.loads((SCENES / "cbox/scene.lux").read_text())
    scene.update(
        resolution=[1024, 1024],
        depth=10,
        phases={"isotropic": {"type": "isotropic"}},
        media={
            "fog": {
                "type": "homogeneous",
                "mu_t": 0.42,
                "albedo": 0.88,
                "phase": "isotropic",
            }
        },
    )
    scene["materials"]["FrontBoundary"] = {"type": "null"}
    for obj in scene["scene"]:
        if obj["material"] not in {
            "Floor",
            "Ceiling",
            "BackWall",
            "LeftWall",
            "RightWall",
        }:
            continue
        points = np.asarray(obj["positions"]).reshape(-1, 3)
        points = np.rint(points)
        faces = np.asarray(obj["indices"]).reshape(-1, 3).copy()
        a, b, c = points[faces[0]]
        if np.dot(np.cross(b - a, c - a), np.array([0, 1, 0]) - a) < 0:
            faces[:, [1, 2]] = faces[:, [2, 1]]
        obj.update(
            positions=points.ravel().tolist(),
            indices=faces.ravel().tolist(),
            exterior="fog",
        )
        obj.pop("normals", None)
    scene["scene"].append(
        quad(
            "FrontBoundary",
            [[-1, 0, 1], [-1, 2, 1], [1, 2, 1], [1, 0, 1]],
            exterior="fog",
        )
    )
    export(SCENES / "cbox-fog", scene)


def sky_gradient(direction):
    direction = np.asarray(direction)
    base = np.array([0.56, 0.71, 0.91])
    sunset = np.array([1.54, 1.24, 0.81])
    axis = np.array([-0.65, 0.60, -0.46])
    axis /= np.linalg.norm(axis)
    warm = np.exp(5 * (direction @ axis - 1))
    brightness = 0.70 + 0.32 * (direction[..., 1] + 1) / 2
    return (base * brightness[..., None] + sunset * warm[..., None]).astype(np.float16)


def latlong_directions(width, height):
    # Mitsuba centers azimuthal texels and includes both elevation poles.
    phi, theta = np.meshgrid(
        2 * np.pi * (np.arange(width) + 0.5) / width,
        np.pi * np.arange(height) / (height - 1),
    )
    return np.sin(theta) * np.sin(phi), np.cos(theta), -np.sin(theta) * np.cos(phi)


def write_mitsuba_environment(folder, image):
    filename = "textures/sky-latlong.exr"
    (folder / filename).parent.mkdir(parents=True, exist_ok=True)
    OpenEXR.File({"compression": OpenEXR.ZIP_COMPRESSION}, {"RGB": image}).write(
        str(folder / filename)
    )
    emitter = ET.Element("emitter", type="envmap")
    parameter(emitter, "string", "filename", filename)
    return emitter


def write_cloud_environment(folder):
    textures = folder / "textures"
    textures.mkdir(parents=True, exist_ok=True)
    axis = 2 * (np.arange(512) + 0.5) / 512 - 1
    x, y = np.meshgrid(axis, axis)
    diagonal = 1 - np.abs(x) - np.abs(y)
    r = 1 - np.abs(diagonal)
    phi = (
        (1 + np.divide(np.abs(y) - np.abs(x), r, out=np.zeros_like(r), where=r > 0))
        * np.pi
        / 4
    )
    s = r * np.sqrt(2 - r**2)
    equal_area = np.stack(
        (
            np.copysign(s * np.cos(phi), x),
            np.copysign(s * np.sin(phi), y),
            np.copysign(1 - r**2, diagonal),
        ),
        axis=-1,
    )
    OpenEXR.File(
        {"compression": OpenEXR.ZIP_COMPRESSION}, {"RGB": sky_gradient(equal_area)}
    ).write(str(textures / "sky-equal-area.exr"))
    directions = np.stack(latlong_directions(1024, 512), axis=-1)
    return write_mitsuba_environment(folder, sky_gradient(directions))


def cloud_balls(args):
    folder = SCENES / "cloud-balls"
    rng = np.random.default_rng(args.seed)
    low, high = np.array([-11.0, -0.5, -17]), np.array([11.0, 2.7, 7.0])
    count = max(1, round(args.density * np.prod(high - low)))
    objects, media, centers, radii = [], {}, [], []
    for index in range(count):
        radius = float(max(0.18, rng.normal(args.size_mean, args.size_std)))
        for _ in range(5000):
            center = rng.uniform(low, high)
            if all(
                np.linalg.norm(center - other) > radius + size + 0.035
                for other, size in zip(centers, radii)
            ):
                break
        else:
            raise ValueError(
                f"Could not fit cloud {index + 1}/{count}; reduce density or size"
            )
        centers.append(center)
        radii.append(radius)
        albedo = np.clip(rng.normal(args.albedo_mean, args.albedo_std, 3), 0.05, 0.995)
        mu_t = float(max(0.15, rng.normal(args.mu_t_mean, args.mu_t_std)))
        name = f"cloud-{index:03}"
        media[name] = {
            "type": "homogeneous",
            "mu_t": mu_t,
            "albedo": albedo.tolist(),
            "phase": "cloud",
        }
        objects.append(
            {
                "type": "sphere",
                "material": "Boundary",
                "center": center.tolist(),
                "radius": radius,
                "interior": name,
            }
        )
    scene = {
        "resolution": [1280, 720],
        "spp": 64,
        "depth": 10,
        "filter": "box",
        "output": "LuxRender.exr",
        "camera": {
            "origin": [0, 4.8, 11],
            "target": [0, 0.7, -6.5],
            "up": [0, 1, 0],
            "fov": 33,
            "flipX": True,
        },
        "phases": {"cloud": {"type": "hg", "g": 0.35}},
        "media": media,
        "materials": {"Boundary": {"type": "null"}},
        "scene": objects,
        "environment": {"file": "textures/sky-equal-area.exr"},
    }
    export(
        folder,
        scene,
        write_cloud_environment(folder),
        reference_integrator="volpath",
        sample_medium_emitters=False,
    )


def close_bunny(source, destination):
    with source.open() as stream:
        counts = {}
        for line in stream:
            fields = line.split()
            if fields and fields[0] == "element":
                counts[fields[1]] = int(fields[2])
            if fields == ["end_header"]:
                break
        points = [
            list(map(float, stream.readline().split()[:3]))
            for _ in range(counts["vertex"])
        ]
        faces = [
            list(map(int, stream.readline().split()[1:])) for _ in range(counts["face"])
        ]
    # Close scan holes by reversing each boundary edge and fanning to its loop center.
    directed = Counter(
        (a, b) for face in faces for a, b in zip(face, face[1:] + face[:1])
    )
    boundary = {a: b for a, b in directed if not directed[b, a]}
    while boundary:
        start = next(iter(boundary))
        loop = [start]
        current = boundary.pop(start)
        while current != start:
            loop.append(current)
            current = boundary.pop(current)
        center = len(points)
        points.append(np.mean([points[i] for i in loop], axis=0).tolist())
        faces.extend([b, a, center] for a, b in zip(loop, loop[1:] + loop[:1]))

    vertices, remapped = np.unique(faces, return_inverse=True)
    points = np.asarray(points)[vertices]
    faces = remapped.reshape(-1, 3)
    directed = Counter(
        (int(a), int(b))
        for face in faces.tolist()
        for a, b in zip(face, face[1:] + face[:1])
    )
    if any(count != 1 or directed[b, a] != 1 for (a, b), count in directed.items()):
        raise ValueError("The sealed bunny is not a consistently oriented closed mesh")
    low, high = np.min(points, axis=0), np.max(points, axis=0)
    points -= [(low[0] + high[0]) / 2, low[1], (low[2] + high[2]) / 2]
    points *= 1.45 / (high[1] - low[1])
    points[:, 1] += 0.003
    a, b, c = (points[faces[:, i]] for i in range(3))
    if np.sum(a * np.cross(b, c)) < 0:
        faces[:, [1, 2]] = faces[:, [2, 1]]
        b, c = c, b
    normals = np.zeros_like(points)
    crosses = np.cross(b - a, c - a)
    for ids in faces.T:
        np.add.at(normals, ids, crosses)
    normals /= np.linalg.norm(normals, axis=1)[:, None]
    destination.parent.mkdir(parents=True, exist_ok=True)
    ply(destination, points, faces, normals)


def checker_backdrop(right, front):
    radius, curve_start, tile = 2.1, 1.6, 0.65
    curve_end = curve_start + radius * np.pi / 2

    def surface(x, depth):
        arc = np.clip((depth - curve_start) / radius, 0, np.pi / 2)
        horizontal = min(depth, curve_start) + radius * np.sin(arc)
        height = radius * (1 - np.cos(arc)) + max(0, depth - curve_end)
        return x * right - horizontal * front + np.array([0, height, 0])

    tiles = [
        {"type": "mesh", "material": material, "positions": [], "indices": []}
        for material in ("DarkTile", "LightTile")
    ]
    for row in range(-9, 13):
        near, far = row * tile, (row + 1) * tile
        # Subdivide tiles where the floor curves up into the background.
        cuts = np.linspace(
            near, far, 9 if far > curve_start and near < curve_end else 2
        )
        for column in range(-10, 10):
            mesh = tiles[(row + column) % 2]
            x0, x1 = column * tile, (column + 1) * tile
            for lower, upper in pairwise(cuts):
                start = len(mesh["positions"]) // 3
                corners = [
                    surface(x0, lower),
                    surface(x1, lower),
                    surface(x1, upper),
                    surface(x0, upper),
                ]
                mesh["positions"].extend(np.ravel(corners))
                mesh["indices"].extend(start + i for i in (0, 1, 2, 0, 2, 3))
    return tiles


def bunny(args):
    folder = SCENES / "bunny"
    destination = folder / "models/bunny.ply"
    if args.bunny_source:
        close_bunny(args.bunny_source, destination)
    if not destination.is_file():
        raise ValueError(
            "Provide the original Stanford bun_zipper.ply via --bunny-source"
        )

    azimuth = np.deg2rad(40)
    front = np.array([np.sin(azimuth), 0, np.cos(azimuth)])
    right = np.cross([0, 1, 0], front)
    target = np.array([-0.02, 0.79, 0])
    eye = 4.8 * front + np.array([0, 3.08, 0])
    camera = {
        "origin": eye.tolist(),
        "target": target.tolist(),
        "up": [0, 1, 0],
        "fov": 24.0,
        "flipX": True,
    }

    yaw = np.deg2rad(44)
    c, s = np.cos(yaw), np.sin(yaw)
    pose = np.eye(4)
    pose[:3, :3] = 1.12 * np.array([[c, 0, s], [0, 1, 0], [-s, 0, c]])
    pose[:3, 3] = [-0.025, -0.0002, 0.025]
    jade = {
        "type": "mesh",
        "material": "Jade",
        "file": "models/bunny.ply",
        "interior": "jade",
        "matrix": pose.T.ravel().tolist(),
    }

    center = -2.15 * right + 2.8 * front + np.array([0, 3.25, 0])
    aim = target - center
    width = np.cross(aim, [0, 1, 0])
    width *= 1.12 / np.linalg.norm(width)
    height = np.cross(aim, width)
    height *= 1.06 / np.linalg.norm(height)
    softbox = quad(
        "Softbox",
        [
            center - width - height,
            center + width - height,
            center + width + height,
            center - width + height,
        ],
        emission=[11.0, 10.78, 10.34],
    )

    scene = {
        "resolution": [1280, 720],
        "spp": 64,
        "depth": 16,
        "filter": "triangle",
        "output": "LuxRender.exr",
        "camera": camera,
        "phases": {"jade": {"type": "hg", "g": 0.22}},
        "media": {
            "jade": {
                "type": "homogeneous",
                "mu_t": 8.8,
                "albedo": [0.75, 0.985, 0.855],
                "phase": "jade",
            }
        },
        "materials": {
            "DarkTile": {"type": "diffuse", "reflectance": 0.30},
            "LightTile": {"type": "diffuse", "reflectance": 0.64},
            "Jade": {"type": "dielectric", "eta": 1.45},
            "Softbox": {"type": "diffuse", "reflectance": 0},
        },
        "scene": [*checker_backdrop(right, front), jade, softbox],
        "environment": [0.50, 0.52, 0.54],
    }
    export(folder, scene)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "scene", nargs="?", choices=("cbox-fog", "cloud-balls", "bunny")
    )
    parser.add_argument("--seed", type=int, default=13)
    parser.add_argument(
        "--density", type=float, default=0.10, help="Cloud count per unit volume."
    )
    parser.add_argument(
        "--size-mean", type=float, default=0.56, help="Mean sphere radius."
    )
    parser.add_argument("--size-std", type=float, default=0.19)
    parser.add_argument(
        "--mu-t-mean", type=float, default=3.0, help="Mean gray extinction."
    )
    parser.add_argument("--mu-t-std", type=float, default=0.9)
    parser.add_argument(
        "--albedo-mean", nargs=3, type=float, default=[0.87, 0.92, 0.95]
    )
    parser.add_argument("--albedo-std", type=float, default=0.07)
    parser.add_argument(
        "--bunny-source", type=Path, help="Original Stanford bun_zipper.ply."
    )
    args = parser.parse_args()
    if (
        args.density <= 0
        or args.size_mean <= 0
        or args.mu_t_mean <= 0
        or min(args.size_std, args.mu_t_std, args.albedo_std) < 0
        or any(not 0 < channel <= 1 for channel in args.albedo_mean)
    ):
        parser.error(
            "Use positive density and means, nonnegative deviations, and albedo in (0,1]"
        )
    if args.scene in (None, "cbox-fog"):
        cbox_fog()
    if args.scene in (None, "cloud-balls"):
        cloud_balls(args)
    if args.scene in (None, "bunny"):
        bunny(args)


if __name__ == "__main__":
    main()
