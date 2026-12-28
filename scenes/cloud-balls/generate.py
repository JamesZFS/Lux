"""Generate the Cloud Balls fixture and its Lux, Mitsuba and PBRT scene files."""

import argparse
import sys
from pathlib import Path
from xml.etree import ElementTree as ET

import numpy as np
import OpenEXR

SCENE_DIR = Path(__file__).resolve().parent
sys.path.insert(0, str(SCENE_DIR.parents[1] / "scripts"))
from format_lux import format_lux


def numbers(values):
    return " ".join(f"{float(value):.9g}" for value in values)


def parameter(node, tag, name, value):
    ET.SubElement(node, tag, name=name, value=str(value))


def matrix(node, value):
    transform = ET.SubElement(node, "transform", name="to_world")
    ET.SubElement(transform, "matrix", value=numbers(value.ravel()))


def camera_basis(camera):
    def unit(v):
        return v / np.linalg.norm(v)

    eye = np.asarray(camera["origin"])
    forward = unit(np.asarray(camera["target"]) - eye)
    left = unit(np.cross(camera["up"], forward))
    up = np.cross(forward, left)
    right = -left if camera.get("flipX") else left
    return eye, right, up, forward


def export(folder, scene):
    """Export the same clouds, camera and environment to all three renderers."""
    folder.mkdir(parents=True, exist_ok=True)
    (folder / "scene.lux").write_text(format_lux(scene), encoding="utf-8")
    root = ET.Element("scene", version="3.0.0")
    integrator = ET.SubElement(root, "integrator", type="volpath")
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
    ET.SubElement(film, "rfilter", type="box")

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
        'PixelFilter "box"',
        "WorldBegin",
    ]
    phase = scene["phases"]["cloud"]
    for name, medium in scene["media"].items():
        node = ET.SubElement(root, "medium", type="homogeneous", id=name)
        mu_t = np.full(3, medium["mu_t"])
        albedo = np.asarray(medium["albedo"])
        # Mitsuba stores RGB extinction as a bounded spectrum times a density scale.
        scale = max(1.0, float(mu_t.max()))
        parameter(node, "float", "scale", scale)
        parameter(node, "rgb", "sigma_t", numbers(mu_t / scale))
        parameter(node, "rgb", "albedo", numbers(albedo))
        phase_node = ET.SubElement(node, "phase", type="hg")
        parameter(phase_node, "float", "g", phase["g"])
        parameter(node, "boolean", "sample_emitters", "false")
        pbrt.append(
            f'MakeNamedMedium "{name}" "string type" ["homogeneous"] '
            f'"rgb sigma_a" [{numbers(mu_t * (1 - albedo))}] '
            f'"rgb sigma_s" [{numbers(mu_t * albedo)}] "float g" [{phase["g"]}]'
        )

    ET.SubElement(root, "bsdf", type="null", id="Boundary")
    for cloud in scene["scene"]:
        shape = ET.SubElement(root, "shape", type="sphere")
        parameter(shape, "point", "center", numbers(cloud["center"]))
        parameter(shape, "float", "radius", cloud["radius"])
        ET.SubElement(shape, "ref", id=cloud["material"])
        ET.SubElement(shape, "ref", name="interior", id=cloud["interior"])
        pbrt.extend(
            [
                "AttributeBegin",
                'Material "interface"',
                f'MediumInterface "{cloud["interior"]}" ""',
                f"Translate {numbers(cloud['center'])}",
                f'Shape "sphere" "float radius" [{cloud["radius"]}]',
                "AttributeEnd",
            ]
        )
    emitter = ET.SubElement(root, "emitter", type="envmap")
    parameter(emitter, "string", "filename", "textures/sky-latlong.exr")
    filename = scene["environment"]["file"]
    pbrt.append(f'LightSource "infinite" "string filename" ["{filename}"]')
    tree = ET.ElementTree(root)
    ET.indent(tree, space="    ")
    tree.write(folder / "scene.xml", encoding="utf-8", xml_declaration=True)
    (folder / "scene.pbrt").write_text("\n".join(pbrt) + "\n", encoding="utf-8")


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
    OpenEXR.File(
        {"compression": OpenEXR.ZIP_COMPRESSION}, {"RGB": sky_gradient(directions)}
    ).write(str(textures / "sky-latlong.exr"))


def generate_cloud_balls(args, folder):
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
    write_cloud_environment(folder)
    export(folder, scene)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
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
    generate_cloud_balls(args, SCENE_DIR)


if __name__ == "__main__":
    main()
