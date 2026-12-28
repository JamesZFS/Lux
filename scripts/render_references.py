"""Render and average Mitsuba metal_ad_rgb passes for each scene reference."""

import argparse
import secrets
import shutil
import subprocess
import tempfile
from pathlib import Path
from xml.etree import ElementTree

import numpy as np
import OpenEXR

MITSUBA_EXE = "mitsuba"
TOTAL_SPP = 16384
SPP_PER_PASS = 2048
SCENES_DIR = Path(__file__).resolve().parents[1] / "scenes"


def render_partial(scene_file, output_file, seed, spp_per_pass):
    tree = ElementTree.parse(scene_file)
    root = tree.getroot()
    integrator = root.find("integrator")
    if integrator is not None and (
        integrator.get("type") == "volpathmis"
        or next(root.iter("medium"), None) is not None
    ):
        integrator.set("type", "volpath")
    sampler = next(
        (
            element
            for element in root.iter("sampler")
            if any(
                child.tag == "integer" and child.attrib.get("name") == "sample_count"
                for child in element
            )
        ),
        None,
    )
    if sampler is None:
        raise ValueError(
            f"Scene file {scene_file} does not contain a sampler sample_count."
        )

    sample_count = next(
        child
        for child in sampler
        if child.tag == "integer" and child.attrib.get("name") == "sample_count"
    )
    sample_count.attrib["value"] = str(spp_per_pass)
    seed_element = next(
        (
            child
            for child in sampler
            if child.tag == "integer" and child.attrib.get("name") == "seed"
        ),
        None,
    )
    if seed_element is None:
        seed_element = ElementTree.SubElement(sampler, "integer", {"name": "seed"})
    seed_element.attrib["value"] = str(seed)

    with tempfile.NamedTemporaryFile(
        dir=scene_file.parent, suffix=".xml", delete=False
    ) as temporary_scene:
        temporary_scene_file = Path(temporary_scene.name)
    try:
        tree.write(temporary_scene_file, encoding="utf-8", xml_declaration=True)
        subprocess.run(
            [
                MITSUBA_EXE,
                "-m",
                "metal_ad_rgb",
                temporary_scene_file,
                "-o",
                output_file,
            ],
            check=True,
        )
    finally:
        temporary_scene_file.unlink(missing_ok=True)


def read_rgb(path):
    channels = OpenEXR.File(str(path)).channels()
    if "RGB" in channels:
        pixels = channels["RGB"].pixels
    elif "RGBA" in channels:
        pixels = channels["RGBA"].pixels[..., :3]
    else:
        pixels = np.stack([channels[name].pixels for name in ("R", "G", "B")], axis=-1)
    if pixels.ndim != 3 or pixels.shape[2] != 3 or not np.isfinite(pixels).all():
        raise ValueError(f"{path} must contain finite RGB pixels")
    return pixels


def merge_partials(partial_files, output_file):
    first = OpenEXR.File(str(partial_files[0]))
    first_rgb = read_rgb(partial_files[0])
    total = np.zeros(first_rgb.shape, dtype=np.float64)
    total += first_rgb

    for path in partial_files[1:]:
        pixels = read_rgb(path)
        if pixels.shape != first_rgb.shape:
            raise ValueError(
                f"{path} has dimensions {pixels.shape}, expected {first_rgb.shape}"
            )
        total += pixels

    averaged = (total / len(partial_files)).astype(first_rgb.dtype)
    header = dict(first.header())
    header.pop("channels", None)
    OpenEXR.File(header, {"RGB": averaged}).write(str(output_file))


def render_scene(scene_dir, total_spp, spp_per_pass):
    scene_file = scene_dir / "scene.xml"
    print(f"Rendering reference for scene {scene_dir.name}...")

    pass_count, remainder = divmod(total_spp, spp_per_pass)
    if remainder:
        raise ValueError(f"{total_spp} SPP must be a multiple of {spp_per_pass}")

    seeds = []
    while len(seeds) < pass_count:
        seed = secrets.randbits(32)
        if seed not in seeds:
            seeds.append(seed)

    partial_dir = scene_dir / "partial_reference"
    partial_dir.mkdir()
    try:
        partial_files = []
        for pass_index, seed in enumerate(seeds):
            output_file = partial_dir / f"pass_{pass_index:04d}.exr"
            print(
                f"  Pass {pass_index + 1}/{pass_count}: {spp_per_pass} SPP, seed {seed}"
            )
            render_partial(scene_file, output_file, seed, spp_per_pass)
            partial_files.append(output_file)

        reference_file = scene_dir / "reference.exr"
        merge_partials(partial_files, reference_file)
    finally:
        shutil.rmtree(partial_dir)

    print(f"Reference rendered at {scene_dir / 'reference.exr'}.")


def parse_args():
    parser = argparse.ArgumentParser(
        description="Render independent Mitsuba metal_ad_rgb reference passes, using volpath for media."
    )
    parser.add_argument("--spp-per-pass", type=int, default=SPP_PER_PASS)
    parser.add_argument(
        "scene_specs",
        nargs="*",
        metavar="SCENE [SPP]",
        help=(
            "Scene name, optionally followed by its total SPP "
            f"(a positive multiple of --spp-per-pass, default {SPP_PER_PASS}). "
            f"Omit to render all scenes at {TOTAL_SPP} SPP."
        ),
    )
    args = parser.parse_args()
    spp_per_pass = args.spp_per_pass
    if spp_per_pass < 1:
        parser.error("--spp-per-pass must be positive")

    scene_dirs = {
        scene_dir.name: scene_dir
        for scene_dir in sorted(SCENES_DIR.iterdir())
        if scene_dir.is_dir() and (scene_dir / "scene.xml").is_file()
    }
    if not args.scene_specs:
        if TOTAL_SPP % spp_per_pass:
            parser.error(f"{TOTAL_SPP} must be a multiple of --spp-per-pass")
        return [
            (scene_dir, TOTAL_SPP, spp_per_pass) for scene_dir in scene_dirs.values()
        ]

    selected = []
    seen = set()
    index = 0
    while index < len(args.scene_specs):
        name = args.scene_specs[index]
        index += 1
        if name not in scene_dirs:
            parser.error(
                f"Unknown scene {name!r}; choose from: {', '.join(scene_dirs)}"
            )
        if name in seen:
            parser.error(f"Scene {name!r} was specified more than once")
        seen.add(name)

        spp = TOTAL_SPP
        if index < len(args.scene_specs) and args.scene_specs[index].isdecimal():
            spp = int(args.scene_specs[index])
            index += 1
            if spp <= 0 or spp % spp_per_pass:
                parser.error(
                    f"{name!r} SPP must be a positive multiple of {spp_per_pass}"
                )
        if spp % spp_per_pass:
            parser.error(f"{name!r} SPP must be a multiple of {spp_per_pass}")
        selected.append((scene_dirs[name], spp, spp_per_pass))

    return selected


def main():
    for scene_dir, total_spp, spp_per_pass in parse_args():
        render_scene(scene_dir, total_spp, spp_per_pass)


if __name__ == "__main__":
    main()
