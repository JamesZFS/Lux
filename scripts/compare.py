"""Compare Lux integrators at equal render time or equal SPP in a local HDR report."""

import argparse
import math
import os
import re
import secrets
from datetime import datetime
from pathlib import Path

from validate import (
    MAX_SEED,
    SCENES,
    ReportHandler,
    build_lux,
    read_exr,
    run,
    write_report,
)
from validate import serve_report as serve_reports

ROOT = Path(__file__).resolve().parents[1] / "results" / "comparison"
INTEGRATORS = (
    "normal",
    "depth",
    "direct",
    "simplepath",
    "simplevolpath",
    "volpath",
    "fnee",
    "path",
)
RENDER_SUMMARY = re.compile(r" \d+x\d+ (?P<spp>\d+) spp (?P<seconds>\S+) s$")
RELATIVE_EPSILON = 0.01


class ComparisonHandler(ReportHandler):
    exr_route = re.compile(r"(.+)/_exr/([0-9]+)/([a-z]+)\.exr")

    def image_path(self, scene, side):
        if side == "reference":
            return scene["reference_exr"]
        return scene["renders"][side]["exr"]


def parse_args():
    parser = argparse.ArgumentParser(description=__doc__)
    scenes = parser.add_mutually_exclusive_group()
    scenes.add_argument("-s", "--scenes", nargs="+", help="Scenes to compare.")
    scenes.add_argument(
        "--all", action="store_true", help="Compare all scenes with references."
    )
    budget = parser.add_mutually_exclusive_group()
    budget.add_argument(
        "--time", type=float, help="Render budget per integrator in seconds."
    )
    budget.add_argument(
        "--spp", type=int, help="Samples per pixel per integrator. Default: 64."
    )
    parser.add_argument("-i", "--integrators", nargs="+", choices=INTEGRATORS)
    parser.add_argument(
        "--seed", type=int, help="Shared random seed. Omit to generate one."
    )
    parser.add_argument(
        "-o", "--output", type=Path, help="Report directory under results/comparison."
    )
    parser.add_argument(
        "--silence", action="store_true", help="Write the report without serving it."
    )
    parser.add_argument(
        "--serve-report",
        nargs="?",
        const=ROOT,
        type=Path,
        metavar="DIR",
        help="Serve existing reports. Optionally select a report directory.",
    )
    args = parser.parse_args()
    if args.serve_report is not None:
        if args.all or any(
            value is not None
            for value in (
                args.scenes,
                args.time,
                args.spp,
                args.integrators,
                args.seed,
                args.output,
            )
        ):
            parser.error("--serve-report cannot be combined with rendering options")
        return args
    if args.time is not None and not (math.isfinite(args.time) and args.time > 0):
        parser.error("--time must be finite and positive")
    if args.spp is not None and not 1 <= args.spp <= MAX_SEED:
        parser.error(f"--spp must be between 1 and {MAX_SEED}")
    if args.seed is not None and not 0 <= args.seed <= MAX_SEED:
        parser.error(f"--seed must be between 0 and {MAX_SEED}")

    def has_inputs(directory):
        return all(
            (directory / filename).is_file()
            for filename in ("scene.lux", "reference.exr")
        )

    if args.all:
        args.scenes = sorted(path.name for path in SCENES.iterdir() if has_inputs(path))
        if not args.scenes:
            parser.error("No scenes with both scene.lux and reference.exr")
    else:
        args.scenes = list(dict.fromkeys(args.scenes or ["cbox", "bathroom"]))
    for name in args.scenes:
        if (
            name in {".", ".."}
            or Path(name).name != name
            or not has_inputs(SCENES / name)
        ):
            parser.error(
                f"Scene {name!r} must contain scene.lux and reference.exr under scenes/"
            )
    args.integrators = list(
        dict.fromkeys(args.integrators or ["simplevolpath", "volpath"])
    )
    if args.time is None and args.spp is None:
        args.spp = 64
    return args


def serve_report(output):
    serve_reports(output, ROOT, ComparisonHandler, "Comparison")


def image_metrics(image, reference):
    import numpy as np

    if image.shape != reference.shape:
        raise ValueError(
            f"Image shape {image.shape} differs from reference {reference.shape}"
        )
    ref = reference.astype(np.float64)
    error = image - ref
    # Match tev's relative metrics on nonnegative radiance. Clamp the denominator
    # of RAE to the regularizer for any negative reference channel.
    per_pixel = {
        "me": error.mean(axis=2),
        "mrae": (np.abs(error) / (np.maximum(ref, 0) + RELATIVE_EPSILON)).mean(axis=2),
        "mrse": (error**2 / (ref**2 + RELATIVE_EPSILON)).mean(axis=2),
    }
    standard, robust = {}, {}
    for key, values in per_pixel.items():
        values = values.ravel()
        standard[key] = float(values.mean())
        keep = values.size - values.size // 1000
        # Rank signed errors by magnitude while retaining their sign in the mean.
        if keep < values.size:
            values = values[np.argpartition(np.abs(values), keep - 1)[:keep]]
        robust[key] = float(values.mean())
    return standard, robust


def render(executable, scene, integrator, budget, seed, output, log):
    log.write_text("", encoding="utf-8")
    run(
        [
            executable,
            scene / "scene.lux",
            "--integrator",
            integrator,
            *budget,
            "--seed",
            seed,
            "--float32",
            "-o",
            output,
        ],
        log,
        scene,
    )
    for line in reversed(
        log.read_text(encoding="utf-8", errors="replace").splitlines()
    ):
        if line.startswith(f"{output} ") and (match := RENDER_SUMMARY.search(line)):
            spp = int(match["spp"])
            seconds = float(match["seconds"])
            if spp > 0 and math.isfinite(seconds) and seconds >= 0:
                return spp, seconds
    raise RuntimeError(f"Missing Lux render statistics in {log}")


def compare(args):
    try:
        import numpy  # noqa: F401
        import OpenEXR  # noqa: F401
    except ImportError as error:
        raise RuntimeError(
            "Install the report dependencies with pip install numpy OpenEXR."
        ) from error

    seed = args.seed if args.seed is not None else secrets.randbelow(MAX_SEED + 1)
    now = datetime.now().astimezone()
    output = args.output or ROOT / now.strftime("%H_%M_%S-%d-%m-%Y")
    if output.parent == Path("."):
        output = ROOT / output
    output = output.resolve()
    root = ROOT.resolve()
    if output == root or not output.is_relative_to(root):
        raise ValueError(f"Choose a report subdirectory of {root}")
    output.mkdir(parents=True, exist_ok=True)

    budget = ("--time", args.time) if args.time is not None else ("--spp", args.spp)
    log = output / "log.txt"
    log.write_text(
        f"Budget: {budget[0]} {budget[1]}\nSeed: {seed}\nScenes: {', '.join(args.scenes)}\n"
        f"Integrators: {', '.join(args.integrators)}\n",
        encoding="utf-8",
    )
    steps = 2 + len(args.scenes) * len(args.integrators)

    def progress(done, message):
        filled = round(24 * done / steps)
        print(
            f"[{'#' * filled}{'-' * (24 - filled)}] {done}/{steps} {message}",
            flush=True,
        )

    progress(0, "Building Lux")
    executable = build_lux(log)
    completed = 1
    records = []
    for name in args.scenes:
        scene = SCENES / name
        folder = output / name
        folder.mkdir(exist_ok=True)
        reference_path = scene / "reference.exr"
        reference = read_exr(reference_path)
        height, width, _ = reference.shape
        renders = {}
        for integrator in args.integrators:
            path = folder / f"{integrator}.exr"
            render_log = folder / f"{integrator}.log"
            progress(completed, f"{name} · {integrator}")
            spp, seconds = render(
                executable, scene, integrator, budget, seed, path, render_log
            )
            if args.spp is not None and spp != args.spp:
                raise RuntimeError(
                    f"{name} · {integrator} rendered {spp} SPP, expected {args.spp}"
                )
            image = read_exr(path)
            if image.shape != reference.shape:
                raise ValueError(
                    f"{path} has shape {image.shape}, expected {reference.shape}"
                )
            standard, robust = image_metrics(image, reference)
            renders[integrator] = {
                "exr": path.relative_to(output).as_posix(),
                "log": render_log.relative_to(output).as_posix(),
                "spp": spp,
                "seconds": seconds,
                "metrics": standard,
                "robust_metrics": robust,
            }
            completed += 1
        records.append(
            {
                "name": name,
                "width": width,
                "height": height,
                "reference_exr": Path(
                    os.path.relpath(reference_path, output)
                ).as_posix(),
                "renders": renders,
            }
        )

    progress(completed, "Writing HTML report")
    metadata = {
        "created": now.isoformat(),
        "spp": args.spp,
        "time": args.time,
        "seed": seed,
        "integrators": args.integrators,
        "scenes": records,
    }
    template = (
        Path(__file__).with_name("comparison_template.html").read_text(encoding="utf-8")
    )
    report = write_report(output, metadata, template)
    progress(steps, str(report))
    if not args.silence:
        serve_report(output)


def main():
    args = parse_args()
    try:
        if args.serve_report is None:
            compare(args)
        elif not args.silence:
            serve_report(args.serve_report)
    except (OSError, ValueError, RuntimeError) as error:
        raise SystemExit(f"Comparison failed: {error}") from None


if __name__ == "__main__":
    main()
