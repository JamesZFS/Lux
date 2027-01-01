"""Compare Lux, PBRT, Mitsuba and reference images in a local HDR report."""

import argparse
import io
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
from functools import partial
from html import escape
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from string import Template
from urllib.parse import parse_qs, quote, urlsplit

ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / "build"
SCENES = ROOT / "scenes"
VALIDATION_ROOT = ROOT / "results" / "validation"
EXR_ROUTE = re.compile(r"(.+)/_exr/([0-9]+)/(lux|reference)\.exr")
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
DIRECTORY_HTML = Template(
    Path(__file__).with_name("report_directory.html").read_text(encoding="utf-8")
)


def parse_args():
    parser = argparse.ArgumentParser(description=__doc__)
    scenes = parser.add_mutually_exclusive_group()
    scenes.add_argument(
        "-s", "--scenes", nargs="+", help="Scenes to validate. Default: cbox bathroom."
    )
    scenes.add_argument(
        "--all",
        dest="all_scenes",
        action="store_true",
        help="Select every scene with the inputs required by --left and --right.",
    )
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
        "--silence",
        action="store_true",
        help="Skip starting the report server and opening the browser.",
    )
    parser.add_argument(
        "--serve-report",
        nargs="?",
        const=VALIDATION_ROOT,
        type=Path,
        metavar="DIR",
        help="Serve all reports without rendering. Optionally open a report by directory.",
    )
    args = parser.parse_args()
    if args.serve_report is not None:
        if args.all_scenes:
            parser.error("--all cannot be used with --serve-report")
        if args.left is not None or args.right is not None:
            parser.error("--serve-report cannot select image sources")
        return args
    if args.spp < 1:
        parser.error("--spp must be positive")
    if args.seed is not None and not 0 <= args.seed <= MAX_SEED:
        parser.error(f"--seed must be between 0 and {MAX_SEED}")
    args.left = args.left or "lux"
    args.right = args.right or "reference"
    required_files = sorted(
        {SOURCE_FILES.get(side, "scene.lux") for side in (args.left, args.right)}
    )

    def has_inputs(directory):
        return all((directory / filename).is_file() for filename in required_files)

    if args.all_scenes:
        args.scenes = sorted(
            directory.name for directory in SCENES.iterdir() if has_inputs(directory)
        )
        if not args.scenes:
            parser.error(
                f"No scenes contain {' and '.join(required_files)} under scenes/"
            )
        return args

    args.scenes = list(dict.fromkeys(args.scenes or ["cbox", "bathroom"]))
    for name in args.scenes:
        if (
            name in {".", ".."}
            or Path(name).name != name
            or not has_inputs(SCENES / name)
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


def compare_images(name, left_path, right_path, report_root):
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
    return {
        "name": name,
        "width": width,
        "height": height,
        "lux_exr": Path(os.path.relpath(left_path, report_root)).as_posix(),
        "reference_exr": Path(os.path.relpath(right_path, report_root)).as_posix(),
        "mean_rgb": mean_rgb.tolist(),
        "mean_difference": float(mean_rgb.mean()),
        "mean_luminance_difference": float(mean_rgb @ [0.2126, 0.7152, 0.0722]),
    }


class ReportHandler(SimpleHTTPRequestHandler):
    exr_route = EXR_ROUTE

    def send_head(self):
        request = urlsplit(self.path)
        path = Path(self.translate_path(request.path))
        root = Path(self.directory)
        if not path.resolve().is_relative_to(root):
            self.send_error(404)
            return None
        if path == root:
            return self.list_directory(str(root))
        match = self.exr_route.fullmatch(path.relative_to(root).as_posix())
        if match:
            directory, index, side = match.groups()
            return self.send_exr(root / directory, index, side, request.query)
        return super().send_head()

    def list_directory(self, path):
        directory = Path(path)
        relative = directory.relative_to(self.directory)
        query = parse_qs(urlsplit(self.path).query)
        sort_by_name = query.get("sort") == ["name"]
        sort_query = "?sort=name" if sort_by_name else ""
        try:
            with os.scandir(directory) as entries:
                listing = []
                for entry in entries:
                    try:
                        modified = entry.stat(follow_symlinks=False).st_mtime_ns
                        listing.append((entry.name, entry.is_dir(), modified))
                    except FileNotFoundError:
                        continue
        except OSError:
            self.send_error(404, "Could not read directory")
            return None

        listing.sort(key=lambda item: (item[0].casefold(), item[0]))
        if not sort_by_name:
            listing.sort(key=lambda item: item[2], reverse=True)

        rows = []
        if relative.parts:
            rows.append(f'<tr><td><a href="../{sort_query}">../</a></td><td></td></tr>')
        for name, is_dir, modified in listing:
            suffix = "/" if is_dir else ""
            href = quote(name, safe="", errors="surrogatepass") + suffix + sort_query
            timestamp = datetime.fromtimestamp(modified / 1_000_000_000).astimezone()
            rows.append(
                f'<tr><td><a href="{href}">{escape(name)}{suffix}</a></td>'
                f'<td><time datetime="{timestamp.isoformat()}">'
                f"{timestamp:%Y-%m-%d %H:%M}</time></td></tr>"
            )
        page = DIRECTORY_HTML.substitute(
            directory=escape(
                "/" + relative.as_posix() + "/" if relative.parts else "/"
            ),
            date_current="" if sort_by_name else 'aria-current="true"',
            name_current='aria-current="true"' if sort_by_name else "",
            rows="\n".join(rows),
        ).encode("utf-8", errors="replace")
        self.send_response(200)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Content-Length", str(len(page)))
        self.end_headers()
        return io.BytesIO(page)

    def image_path(self, scene, side):
        return scene[f"{side}_exr"]

    def send_exr(self, report, index, side, query):
        # Allow references outside the server root only through a report's metadata.
        try:
            metrics = report / "metrics.json"
            if not metrics.resolve().is_relative_to(report.resolve()):
                raise ValueError("Invalid metrics path")
            scene = json.loads(metrics.read_text(encoding="utf-8"))["scenes"][
                int(index)
            ]
            image = (report / self.image_path(scene, side)).resolve()
            if image.suffix.lower() != ".exr" or not (
                image.is_relative_to(Path(self.directory))
                or image.is_relative_to(SCENES)
            ):
                raise ValueError("Invalid EXR path")
            stream = image.open("rb")
        except (OSError, ValueError, IndexError, KeyError, TypeError):
            self.send_error(404, "Report EXR not found")
            return None

        if query == "rgb":
            stream.close()
            try:
                rgb = read_exr(image)
            except (ImportError, OSError, RuntimeError, ValueError, KeyError) as error:
                self.log_error("Cannot decode %s: %s", image, error)
                self.send_error(500, "Could not decode report EXR")
                return None
            stream = io.BytesIO(memoryview(rgb).cast("B"))
            length = rgb.nbytes
        else:
            length = os.fstat(stream.fileno()).st_size
        self.send_response(200)
        self.send_header("Content-Type", "application/octet-stream")
        self.send_header("Content-Length", str(length))
        self.end_headers()
        return stream


def serve_report(
    output, root=VALIDATION_ROOT, handler_class=ReportHandler, label="Validation"
):
    root.mkdir(parents=True, exist_ok=True)
    root = root.resolve()
    if not output.is_absolute() and not output.is_dir():
        output = root / output
    output = output.resolve()
    if not output.is_relative_to(root):
        raise ValueError(f"Reports must be under {root} to be served")
    relative = output.relative_to(root)
    if output != root and not (output / "index.html").is_file():
        raise ValueError(f"No report index.html in {output}")

    handler = partial(handler_class, directory=str(root))
    with ThreadingHTTPServer(("127.0.0.1", 0), handler) as server:
        base = f"http://127.0.0.1:{server.server_port}/"
        url = base if output == root else f"{base}{quote(relative.as_posix())}/"
        print(f"{label} reports at {base} (Ctrl+C to stop)", flush=True)
        if output != root:
            print(f"Report available at {url}", flush=True)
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
    output = (args.output or VALIDATION_ROOT / now.strftime("%H_%M-%d-%m-%Y")).resolve()
    root = VALIDATION_ROOT.resolve()
    if output == root:
        raise ValueError(f"Choose a report subdirectory of {root}")
    if not args.silence and not output.is_relative_to(root):
        raise ValueError(f"Use a report subdirectory of {root}, or add --silence")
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
    for name in args.scenes:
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
        records.append(compare_images(name, *images, output))

    progress(steps - 1, "Writing HTML report")
    metadata = {
        "created": now.isoformat(),
        "spp": args.spp,
        "seed": seed,
        "labels": labels,
        "sources": sources,
        "scenes": records,
    }
    report = write_report(output, metadata)
    progress(steps, str(report))
    if not args.silence:
        serve_report(output)


def write_report(output, metadata, html=REPORT_HTML):
    report = output / "index.html"
    # Escape the script end tag when embedding JSON into a document.
    payload = json.dumps(metadata).replace("<", "\\u003c")
    report.write_text(
        html.replace("__REPORT_METADATA__", payload),
        encoding="utf-8",
    )
    (output / "metrics.json").write_text(
        json.dumps(metadata, indent=2) + "\n", encoding="utf-8"
    )
    return report


def main():
    args = parse_args()
    try:
        if args.serve_report is not None:
            if not args.silence:
                serve_report(args.serve_report)
        else:
            validate(args)
    except (OSError, ValueError, RuntimeError, ET.ParseError) as error:
        raise SystemExit(f"Validation failed: {error}") from None


if __name__ == "__main__":
    main()
