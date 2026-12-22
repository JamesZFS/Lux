"""Reproduce the Veach MIS comparison at the source's native resolution."""

import argparse
import json
import subprocess
from pathlib import Path

import numpy as np
import OpenEXR
from PIL import Image, ImageDraw, ImageFont

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "scenes/veach-mis/scene-v4.pbrt"
OUTPUT = ROOT / "results/veach_mis"
METHODS = ("path", "simplepath", "pbrt")
SAMPLES = (64, 512)


def filename(method, spp):
    return OUTPUT / f"{method}-{spp}.exr"


def render_all(build):
    scene = OUTPUT / "scene.json"
    subprocess.run([build / "scene_convert", SOURCE, scene], check=True)
    for spp in SAMPLES:
        for method in METHODS:
            output = filename(method, spp)
            if method == "pbrt":
                command = [
                    "pbrt",
                    "--quiet",
                    "--spp",
                    str(spp),
                    "--outfile",
                    output,
                    SOURCE,
                ]
            else:
                command = [
                    build / "render",
                    scene,
                    "--integrator",
                    method,
                    "--spp",
                    str(spp),
                    "-o",
                    output,
                ]
            subprocess.run(command, check=True)


def read_rgb(method, spp):
    image = (
        OpenEXR.File(str(filename(method, spp)))
        .channels()["RGB"]
        .pixels.astype(np.float64)
    )
    if image.shape != (720, 1280, 3) or not np.isfinite(image).all():
        raise ValueError(f"Invalid frame for {method} at {spp} spp")
    return image


def compare(target, reference):
    error = target - reference
    # The upper third contains the directly visible, high-radiance spheres.
    # Measure the lower two thirds separately to expose noise on the plates.
    return {
        "mean_signed_rgb": error.mean(axis=(0, 1)).tolist(),
        "relative_mean_percent_rgb": (
            100 * error.mean(axis=(0, 1)) / reference.mean(axis=(0, 1))
        ).tolist(),
        "rmse": float(np.sqrt(np.mean(error**2))),
        "lower_two_thirds_rmse": float(np.sqrt(np.mean(error[240:] ** 2))),
    }


def summarize():
    report = {}
    panel = Image.new("RGB", (1920, 816), "#15191e")
    draw = ImageDraw.Draw(panel)
    font = ImageFont.load_default(size=22)
    for row, spp in enumerate(SAMPLES):
        frames = {method: read_rgb(method, spp) for method in METHODS}
        for column, (method, image) in enumerate(frames.items()):
            left, top = 640 * column, 408 * row
            draw.text(
                (left + 16, top + 9),
                f"{method}   /   {spp} spp",
                font=font,
                fill="white",
            )
            # Identical exposure and display transform across all six frames.
            display = Image.fromarray(
                (255 * np.clip(image, 0, 1) ** (1 / 2.2)).astype("uint8")
            )
            panel.paste(
                display.resize((640, 360), Image.Resampling.LANCZOS), (left, top + 40)
            )
        metrics = {}
        for target, reference in [
            ("path", "simplepath"),
            ("path", "pbrt"),
            ("simplepath", "pbrt"),
        ]:
            key = f"{target}-vs-{reference}"
            metrics[key] = compare(frames[target], frames[reference])
            signed = (frames[target] - frames[reference]).mean(axis=2)
            pn = np.stack([-signed, signed, np.zeros_like(signed)], axis=2)
            Image.fromarray(
                (255 * np.clip(pn * 32, 0, 1) ** (1 / 2.2)).astype("uint8")
            ).save(OUTPUT / f"{key}-{spp}.png")
        report[spp] = metrics
    panel.save(OUTPUT / "comparison.png")
    (OUTPUT / "metrics.json").write_text(json.dumps(report, indent=2) + "\n")
    print(OUTPUT / "comparison.png")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, default=ROOT / "build")
    parser.add_argument(
        "--reuse",
        action="store_true",
        help="Recompute metrics from the six existing EXRs",
    )
    parser.add_argument("--no-tev", action="store_true")
    args = parser.parse_args()
    OUTPUT.mkdir(parents=True, exist_ok=True)
    if not args.reuse:
        render_all(args.build)
    summarize()
    if not args.no_tev:
        for spp in SAMPLES:
            subprocess.Popen(
                [
                    "tev",
                    "-n",
                    "-m",
                    "E",
                    "-t",
                    "PN",
                    "-e",
                    "5",
                    filename("path", spp),
                    filename("pbrt", spp),
                    filename("simplepath", spp),
                ]
            )


if __name__ == "__main__":
    main()
