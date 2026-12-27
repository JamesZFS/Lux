"""Compare Lux, PBRT, Mitsuba and reference images in a local HDR report."""

import argparse
import base64
import json
import os
import re
import secrets
import shlex
import shutil
import subprocess
import tempfile
import webbrowser
import xml.etree.ElementTree as ET
from datetime import datetime
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import urlsplit

ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / "build"
SCENES = ROOT / "scenes"
MAX_SEED = 2**31 - 1
SOURCE_FILES = {
    "pbrt": "scene.pbrt",
    "mitsuba": "scene.xml",
    "reference": "reference.exr",
}
SOURCE_LABELS = {
    "lux": "Lux",
    "pbrt": "PBRT",
    "mitsuba": "Mitsuba",
    "reference": "Reference",
}

REPORT_HTML = (
    Path(__file__).with_name("report_template.html").read_text(encoding="utf-8")
)


def parse_args():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("-s", "--scenes", nargs="+", default=["cbox", "bathroom"])
    parser.add_argument(
        "--seed", type=int, help="Seed for live renders. Omit to generate one."
    )
    parser.add_argument("--spp", type=int, default=64)
    parser.add_argument("-o", "--output", type=Path, help="Report directory.")
    source_help = "Lux integrator, lux (scene default), pbrt, mitsuba, or reference."
    left = parser.add_mutually_exclusive_group()
    left.add_argument(
        "-l",
        "--left",
        metavar="SOURCE",
        help=f"Left image. {source_help} Default: lux.",
    )
    left.add_argument(
        "-i",
        "--integrator",
        dest="left",
        help="Alias for --left with a Lux integrator.",
    )
    parser.add_argument(
        "-r",
        "--right",
        metavar="SOURCE",
        help=f"Right image. {source_help} Default: reference.",
    )
    parser.add_argument(
        "--silence", action="store_true", help="Skip opening the browser."
    )
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument(
        "--no-pixels-js",
        action="store_true",
        help="Load original EXRs with EXRLoader and serve the report on localhost.",
    )
    mode.add_argument(
        "--serve-report",
        type=Path,
        metavar="DIR",
        help="Reopen an existing EXRLoader report without rendering.",
    )
    args = parser.parse_args()
    if args.serve_report is not None:
        if args.left is not None or args.right is not None:
            parser.error("--serve-report cannot select image sources")
        return args
    if args.spp < 1:
        parser.error("--spp must be positive")
    if args.seed is not None and not 0 <= args.seed <= MAX_SEED:
        parser.error(f"--seed must be between 0 and {MAX_SEED}")
    args.scenes = list(dict.fromkeys(args.scenes))
    args.left = args.left or "lux"
    args.right = args.right or "reference"
    required_files = sorted(
        {SOURCE_FILES.get(side, "scene.lux") for side in (args.left, args.right)}
    )
    for name in args.scenes:
        if (
            name in {".", ".."}
            or Path(name).name != name
            or not all((SCENES / name / scene).is_file() for scene in required_files)
        ):
            parser.error(
                f"Scene {name!r} must contain {' and '.join(required_files)} under scenes/"
            )
    return args


def run(command, log, cwd=ROOT):
    command = [str(arg) for arg in command]
    with log.open("ab") as stream:
        stream.write(f"\n$ {shlex.join(command)}\n".encode())
        stream.flush()
        result = subprocess.run(
            command, cwd=cwd, stdout=stream, stderr=subprocess.STDOUT, check=False
        )
    if result.returncode:
        with log.open("rb") as stream:
            stream.seek(max(0, stream.seek(0, 2) - 4096))
            tail = stream.read().decode(errors="replace").strip()
        raise RuntimeError(
            f"Command failed with status {result.returncode}. Log at {log}\n{tail}"
        )


def read_exr(path):
    import numpy as np
    import OpenEXR

    channels = OpenEXR.File(str(path)).channels()
    if "RGB" in channels:
        pixels = channels["RGB"].pixels
    elif "RGBA" in channels:
        pixels = channels["RGBA"].pixels[..., :3]
    else:
        pixels = np.stack([channels[name].pixels for name in ("R", "G", "B")], axis=-1)
    if pixels.ndim != 3 or pixels.shape[2] != 3 or not np.isfinite(pixels).all():
        raise ValueError(f"{path} must contain finite RGB pixels")
    return np.ascontiguousarray(pixels, dtype="<f4")


def write_pair(
    folder, name, index, left_path, right_path, report_root, *, write_pixels
):
    import numpy as np

    left = read_exr(left_path)
    right = read_exr(right_path)
    if left.shape != right.shape:
        raise ValueError(
            f"{name} has different film dimensions: {left.shape} and {right.shape}"
        )
    mean_rgb = left.mean(axis=(0, 1), dtype=np.float64) - right.mean(
        axis=(0, 1), dtype=np.float64
    )
    height, width, _ = left.shape
    if write_pixels:
        # Classic scripts allow a report opened from disk to load data without fetch/CORS.
        with (folder / "pixels.js").open("wb") as stream:
            stream.write(f'window.validationPixels({index}, "'.encode())
            stream.write(base64.b64encode(memoryview(left).cast("B")))
            stream.write(b'","')
            stream.write(base64.b64encode(memoryview(right).cast("B")))
            stream.write(b'");\n')
    return {
        "name": name,
        "width": width,
        "height": height,
        "lux_exr": Path(os.path.relpath(left_path, report_root)).as_posix(),
        "reference_exr": Path(os.path.relpath(right_path, report_root)).as_posix(),
        "pixels": f"{name}/pixels.js" if write_pixels else None,
        "mean_rgb": mean_rgb.tolist(),
        "mean_difference": float(mean_rgb.mean()),
        "mean_luminance_difference": float(mean_rgb @ [0.2126, 0.7152, 0.0722]),
    }


def serve_report(output, *, open_browser):
    try:
        records = json.loads((output / "metrics.json").read_text(encoding="utf-8"))[
            "scenes"
        ]
    except (KeyError, TypeError) as error:
        raise ValueError(f"Invalid report metadata in {output}") from error
    if not records or any(scene.get("pixels") for scene in records):
        raise ValueError("--serve-report requires a report created with --no-pixels-js")

    # The references can live outside the report directory. Serve only the named files.
    files = {"/": (output / "index.html", "text/html; charset=utf-8")}
    for index, scene in enumerate(records):
        for side in ("lux", "reference"):
            route = f"/exr/{index}/{side}.exr"
            files[route] = (output / scene[f"{side}_exr"], "application/octet-stream")

    class ReportHandler(BaseHTTPRequestHandler):
        def do_GET(self):
            entry = files.get(urlsplit(self.path).path)
            if entry is None:
                self.send_error(404)
                return
            path, content_type = entry
            try:
                stream = path.open("rb")
            except OSError:
                self.send_error(404)
                return
            with stream:
                self.send_response(200)
                self.send_header("Content-Type", content_type)
                self.send_header(
                    "Content-Length", str(os.fstat(stream.fileno()).st_size)
                )
                self.end_headers()
                shutil.copyfileobj(stream, self.wfile)

    with ThreadingHTTPServer(("127.0.0.1", 0), ReportHandler) as server:
        url = f"http://127.0.0.1:{server.server_port}/"
        print(f"Report available at {url} (Ctrl+C to stop)", flush=True)
        if open_browser:
            webbrowser.open(url)
        try:
            server.serve_forever()
        except KeyboardInterrupt:
            pass


def build_lux(log):
    if not (BUILD / "CMakeCache.txt").exists():
        run(["cmake", "-S", ROOT, "-B", BUILD, "-DCMAKE_BUILD_TYPE=Release"], log)
    run(
        [
            "cmake",
            "--build",
            BUILD,
            "--config",
            "Release",
            "--target",
            "lux",
            "--parallel",
        ],
        log,
    )
    for executable in (BUILD / "lux", BUILD / "Release" / "lux"):
        if executable.is_file():
            return executable
    raise RuntimeError(f"Cannot find the Lux executable under {BUILD}")


def render(source, executable, scene, output, spp, seed, log):
    if source == "pbrt":
        import OpenEXR

        run(
            [
                executable,
                "--spp",
                spp,
                "--seed",
                seed,
                "--outfile",
                output,
                scene / "scene.pbrt",
            ],
            log,
            scene,
        )
        header = OpenEXR.File(str(output), header_only=True).header()
        actual_spp = header.get("samplesPerPixel")
        if actual_spp is not None and actual_spp != spp:
            raise ValueError(
                f"PBRT rendered {actual_spp} SPP for {scene.name}, expected {spp}"
            )
    elif source == "mitsuba":
        tree = ET.parse(scene / "scene.xml")
        sampler = tree.find("sensor/sampler")
        if sampler is None:
            raise ValueError(
                f"{scene / 'scene.xml'} must define a sensor sampler to override SPP"
            )
        for name, value in (("sample_count", spp), ("seed", seed)):
            parameter = sampler.find(f'integer[@name="{name}"]')
            if parameter is None:
                parameter = ET.SubElement(sampler, "integer", name=name)
            parameter.set("value", str(value))
        # Resolve scene assets from the original directory and leave its XML intact.
        with tempfile.TemporaryDirectory(prefix="lux-validate-mitsuba-") as temporary:
            scene_file = Path(temporary) / "scene.xml"
            tree.write(scene_file, encoding="utf-8", xml_declaration=True)
            log_offset = log.stat().st_size
            run([executable, "-a", scene, "-o", output, scene_file], log, scene)
        with log.open("rb") as stream:
            stream.seek(log_offset)
            count = re.search(
                rb"Starting render job \(\d+x\d+, (\d+) samples?\b", stream.read()
            )
        if count and (actual_spp := int(count[1])) != spp:
            raise ValueError(
                f"Mitsuba rendered {actual_spp} SPP for {scene.name}, expected {spp}"
            )
    else:
        override = ("--integrator", source) if source != "lux" else ()
        run(
            [
                executable,
                scene / "scene.lux",
                "--spp",
                spp,
                "--seed",
                seed,
                "-o",
                output,
                *override,
            ],
            log,
            scene,
        )


def validate(args):
    try:
        import numpy  # noqa: F401
        import OpenEXR  # noqa: F401
    except ImportError as error:
        raise RuntimeError(
            "Install the report dependencies with pip install numpy OpenEXR."
        ) from error

    seed = args.seed if args.seed is not None else secrets.randbelow(MAX_SEED + 1)
    now = datetime.now().astimezone()
    output = (
        args.output or ROOT / "results" / "validation" / now.strftime("%H_%M-%d-%m-%Y")
    ).resolve()
    output.mkdir(parents=True, exist_ok=True)
    log = output / "log.txt"
    sources = (args.left, args.right)
    labels = [SOURCE_LABELS.get(source, source) for source in sources]
    live_renders = sum(source != "reference" for source in sources)
    use_lux = any(source not in SOURCE_FILES for source in sources)
    executables = {}
    for renderer in ("pbrt", "mitsuba"):
        if renderer in sources:
            executable = shutil.which(renderer)
            if executable is None:
                raise RuntimeError(f"Cannot find {renderer} on PATH")
            executables[renderer] = Path(executable).resolve()
    log.write_text(
        f"SPP for live renders: {args.spp}\nSeed: {seed}\nScenes: {', '.join(args.scenes)}\n"
        f"Comparison: {labels[0]} vs {labels[1]}\n"
    )
    steps = 1 + use_lux + len(args.scenes) * live_renders

    def progress(done, message):
        filled = round(24 * done / steps)
        print(
            f"[{'#' * filled}{'-' * (24 - filled)}] {done}/{steps} {message}",
            flush=True,
        )

    completed = 0
    if use_lux:
        progress(completed, "Building Lux")
        executables["lux"] = build_lux(log)
        completed += 1

    records = []
    for index, name in enumerate(args.scenes):
        folder = output / name
        folder.mkdir(exist_ok=True)
        scene = SCENES / name
        images = []
        for side, source, label in zip(("left", "right"), sources, labels):
            if source == "reference":
                images.append(scene / "reference.exr")
                continue
            path = folder / f"{side}.exr"
            progress(completed, f"{name} · {label}")
            executable = executables[source if source in ("pbrt", "mitsuba") else "lux"]
            render(source, executable, scene, path, args.spp, seed, log)
            completed += 1
            images.append(path)
        records.append(
            write_pair(
                folder, name, index, *images, output, write_pixels=not args.no_pixels_js
            )
        )

    progress(steps - 1, "Writing HTML report")
    metadata = {
        "created": now.isoformat(),
        "spp": args.spp,
        "seed": seed,
        "labels": labels,
        "sources": sources,
        "scenes": records,
    }
    report = output / "index.html"
    # Escape the script end tag when embedding JSON into a document.
    payload = json.dumps(metadata).replace("<", "\\u003c")
    report.write_text(
        REPORT_HTML.replace("__VALIDATION_METADATA__", payload),
        encoding="utf-8",
    )
    (output / "metrics.json").write_text(
        json.dumps(metadata, indent=2) + "\n", encoding="utf-8"
    )
    progress(steps, str(report))
    if args.no_pixels_js:
        serve_report(output, open_browser=not args.silence)
    elif not args.silence:
        webbrowser.open(report.as_uri())


def main():
    args = parse_args()
    try:
        if args.serve_report is not None:
            serve_report(args.serve_report.resolve(), open_browser=not args.silence)
        else:
            validate(args)
    except (OSError, ValueError, RuntimeError, ET.ParseError) as error:
        raise SystemExit(f"Validation failed: {error}") from None


if __name__ == "__main__":
    main()
