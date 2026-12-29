"""Measure standalone CPU renderer wall time and peak RSS on Lux fixtures."""

import argparse
import hashlib
import json
import os
import platform
import shutil
import statistics
import sys
import tempfile
import time
import xml.etree.ElementTree as ET
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SCENES = (
    "cbox",
    "cbox-glass",
    "veach-mis",
    "material-test-ball",
    "bathroom",
    "kitchen",
    "classroom",
    "hall",
)
VOLUME_SCENES = ("cbox-fog", "cloud-balls", "bunny", "cbox-smoke", "disney-clouds")
RENDERERS = ("lux", "pbrt", "mitsuba")


def measure(command, log):
    command = [str(arg) for arg in command]
    with log.open("wb") as stream:
        actions = [(os.POSIX_SPAWN_DUP2, stream.fileno(), fd) for fd in (1, 2)]
        start = time.perf_counter()
        pid = os.posix_spawn(command[0], command, os.environ, file_actions=actions)
        _, status, usage = os.wait4(pid, 0)
        elapsed = time.perf_counter() - start
    if status:
        raise RuntimeError(
            f"{command[0]} failed: {log.read_text(errors='replace')[-2400:]}"
        )
    scale = 1024**2 if sys.platform == "darwin" else 1024
    return {"seconds": elapsed, "peak_mib": usage.ru_maxrss / scale}


def prepare_mitsuba(source, destination, spp):
    # Mitsuba has no SPP override for literal sample_count XML properties.
    # Keep the original file intact and resolve its assets from the original directory.
    scene = ET.parse(source)
    samplers = scene.findall(".//sensor/sampler")
    if len(samplers) != 1:
        raise ValueError(f"{source} must have one sensor with a sampler")
    count = samplers[0].find('integer[@name="sample_count"]')
    if count is None:
        count = ET.SubElement(samplers[0], "integer", name="sample_count")
    count.set("value", str(spp))
    scene.write(destination, encoding="utf-8", xml_declaration=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("label")
    parser.add_argument("--lux", type=Path, default=ROOT / "build/lux")
    parser.add_argument("--spp", type=int, default=8)
    parser.add_argument("--threads", type=int, default=8)
    parser.add_argument("--repeat", type=int, default=3)
    parser.add_argument("--scene", choices=SCENES + VOLUME_SCENES, action="append")
    args = parser.parse_args()
    if not args.label.replace("-", "").replace("_", "").isalnum():
        parser.error("Use a label made of letters, digits, hyphens or underscores")
    if min(args.repeat, args.threads, args.spp) < 1:
        parser.error("Expected positive counts")
    destination = ROOT / "benchmarks" / f"{args.label}.json"
    if destination.exists():
        parser.error("Choose a fresh label to preserve previous results")
    programs = {"lux": args.lux.resolve()}
    for name in RENDERERS[1:]:
        path = shutil.which(name)
        if path is None:
            parser.error(f"{name} must be available on PATH")
        programs[name] = Path(path).resolve()
    for path in programs.values():
        if not path.is_file():
            parser.error(f"No executable at {path}")
    metadata = {
        "stage": args.label,
        "host": platform.platform(),
        "spp": args.spp,
        "threads": args.threads,
        "repeat": args.repeat,
        "mitsuba_variant": "scalar_rgb",
        "hashes": {
            name: hashlib.sha256(path.read_bytes()).hexdigest()
            for name, path in programs.items()
        },
        "results": {},
    }
    log_root = ROOT / "results" / "benchmark" / args.label
    log_root.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="lux-benchmark-") as work:
        work = Path(work)
        for case in args.scene or SCENES:
            scene = ROOT / "scenes" / case
            sources = [scene / f"scene.{suffix}" for suffix in ("lux", "pbrt", "xml")]
            native = json.loads(sources[0].read_text())
            reference = work / f"{case}.xml"
            prepare_mitsuba(sources[2], reference, args.spp)
            image = work / "output.exr"
            commands = {
                "lux": [
                    programs["lux"],
                    sources[0],
                    "--threads",
                    args.threads,
                    "--spp",
                    args.spp,
                    "-o",
                    image,
                ],
                "pbrt": [
                    programs["pbrt"],
                    "--quiet",
                    "--nthreads",
                    args.threads,
                    "--spp",
                    args.spp,
                    "--outfile",
                    image,
                    sources[1],
                ],
                "mitsuba": [
                    programs["mitsuba"],
                    "-m",
                    "scalar_rgb",
                    "-t",
                    args.threads,
                    "-a",
                    scene,
                    "-o",
                    image,
                    reference,
                ],
            }
            samples = {key: [] for key in commands}
            for run in range(args.repeat):
                shift = run % len(RENDERERS)
                for name in RENDERERS[shift:] + RENDERERS[:shift]:
                    image.unlink(missing_ok=True)
                    log = log_root / f"{case}-{name}-{run + 1}.log"
                    sample = measure(commands[name], log)
                    with image.open("rb") as stream:
                        if stream.read(4) != bytes.fromhex("762f3101"):
                            raise ValueError(f"{case} {name} did not write an OpenEXR")
                    if (
                        name == "mitsuba"
                        and f"{args.spp} samples,"
                        not in log.read_text(errors="replace")
                    ):
                        raise ValueError(
                            f"Mitsuba did not report {args.spp} SPP in {log}"
                        )
                    samples[name].append(sample)
                    print(case, name, run + 1, sample, flush=True)
            metadata["results"][case] = {
                "resolution": native["resolution"],
                "lux_depth": native["depth"],
                "scene_hashes": {
                    source.suffix[1:]: hashlib.sha256(source.read_bytes()).hexdigest()
                    for source in sources
                },
                "runs": samples,
                "median": {
                    name: {
                        key: statistics.median(sample[key] for sample in series)
                        for key in series[0]
                    }
                    for name, series in samples.items()
                },
            }
    with destination.open("x") as stream:
        json.dump(metadata, stream, indent=2)
        stream.write("\n")


if __name__ == "__main__":
    main()
