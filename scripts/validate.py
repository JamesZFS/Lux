"""Render Lux scenes and compare them with references in a local HDR report."""

import argparse
import base64
import json
import os
import secrets
import shlex
import shutil
import subprocess
import webbrowser
from datetime import datetime
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import urlsplit

ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / "build"
SCENES = ROOT / "scenes"
MAX_SEED = 2**31 - 1

REPORT_HTML = r"""<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Lux render validation</title>
<style>
:root { color-scheme: dark; font: 14px system-ui, sans-serif; color: #eef3fb; background: #080b10; }
body { margin: 0; overflow: hidden; }
#viewport, canvas { position: fixed; inset: 0; width: 100%; height: 100%; }
#viewport { overflow: hidden; touch-action: none; cursor: grab; }
#viewport.dragging { cursor: grabbing; }
#toolbar, #info { position: fixed; left: 12px; right: 12px; display: flex; flex-wrap: wrap;
  gap: 8px 14px; align-items: center; padding: 8px 12px; background: #111a26ed;
  border: 1px solid #3c4c62; border-radius: 8px; }
#toolbar { top: 12px; }
#info { bottom: 12px; justify-content: space-between; font-variant-numeric: tabular-nums; }
button, a { color: #d3e6ff; }
button { font: inherit; background: #22324a; border: 1px solid #526783;
  border-radius: 5px; padding: 5px 9px; cursor: pointer; }
button:disabled { opacity: .4; cursor: default; }
button:focus-visible, a:focus-visible { outline: 2px solid #92c3ff; }
#title { font-weight: 650; }
#divider { position: absolute; inset-block: 0; left: 50%; width: 2px; padding: 0; border: 0;
  background: #fff; box-shadow: 0 0 4px #000; opacity: .9; pointer-events: none; }
#handle { position: absolute; top: 50%; left: 50%; transform: translate(-50%, -50%);
  pointer-events: auto; cursor: ew-resize; }
#handle::before, #handle::after { position: absolute; top: 50%; transform: translateY(-50%);
  pointer-events: none; padding: 3px 6px; background: #111a26ed; border-radius: 3px; white-space: nowrap; }
#handle::before { content: "Lux"; right: calc(100% + 6px); }
#handle::after { content: "Reference"; left: calc(100% + 6px); }
</style>
</head>
<body>
<main id="viewport" aria-label="Render comparison">
  <canvas id="canvas"></canvas>
  <div id="divider"><button id="handle" aria-label="Drag comparison divider">‹ ›</button></div>
</main>
<nav id="toolbar" aria-label="Scene and display controls">
  <button id="previous" aria-label="Previous scene">←</button>
  <span id="title" aria-live="polite"></span>
  <button id="next" aria-label="Next scene">→</button>
  <button id="mode" aria-pressed="false">Difference (E)</button>
  <button id="down" aria-label="Decrease exposure">−</button>
  <output id="exposure" aria-live="polite"></output>
  <button id="up" aria-label="Increase exposure">+</button>
  <button id="reset">Reset (R)</button>
  <span>Scroll to zoom · Drag to pan</span>
</nav>
<footer id="info">
  <span id="metrics"></span>
  <span id="status" role="status"></span>
  <span><a id="lux">Lux EXR</a> · <a id="reference">Reference EXR</a></span>
</footer>
<script type="importmap">
{
    "imports": {
        "three": "https://cdn.jsdelivr.net/npm/three@0.183.2/build/three.module.js",
        "three/addons/": "https://cdn.jsdelivr.net/npm/three@0.183.2/examples/jsm/"
    }
}
</script>
<script type="application/json" id="metadata">__VALIDATION_METADATA__</script>
<script>
"use strict";
const $ = id => document.getElementById(id);
const { scenes, spp, seed } = JSON.parse($("metadata").textContent);
const viewport = $("viewport");
let canvas = $("canvas"), index = -1, exposure = 0, difference = false, split = .5;
let zoom = 1, panX = 0, panY = 0, drag = null, frame = 0, viewer = null;
const pending = new Map();
let exrLoader;

const shader = `
struct State {
    size: vec2u,
    origin: vec2f,
    scale: f32,
    divider: f32,
    exposure: f32,
    difference: u32,
}
@group(0) @binding(0) var<uniform> state: State;
@group(0) @binding(1) var<storage, read> lux: array<f32>;
@group(0) @binding(2) var<storage, read> reference: array<f32>;
@vertex fn vertex(@builtin(vertex_index) i: u32) -> @builtin(position) vec4f {
    let v = array(vec2f(-1, -1), vec2f(3, -1), vec2f(-1, 3));
    return vec4f(v[i], 0, 1);
}
@fragment fn fragment(@builtin(position) p: vec4f) -> @location(0) vec4f {
    let uv = (p.xy - state.origin) / state.scale;
    if (any(uv < vec2f(0)) || any(uv >= vec2f(state.size))) {
        return vec4f(.03, .04, .06, 1);
    }
    let i = (u32(uv.y) * state.size.x + u32(uv.x)) * 3u;
    let a = vec3f(lux[i], lux[i+1u], lux[i+2u]);
    let b = vec3f(reference[i], reference[i+1u], reference[i+2u]);
    var rgb = select(b, a, p.x < state.divider);
    if (state.difference == 1u) {
        let d = dot(a - b, vec3f(.2126, .7152, .0722));
        rgb = vec3f(max(-d, 0), max(d, 0), 0);
    }
    let c = max(rgb * exp2(state.exposure), vec3f(0));
    let encoded = select(1.055 * pow(c, vec3f(1.0 / 2.4)) - .055, 12.92 * c, c < vec3f(.0031308));
    return vec4f(encoded, 1);
}
`;

const gpu = (async () => {
    try {
        const adapter = await navigator.gpu?.requestAdapter();
        if (!adapter) return null;
        const device = await adapter.requestDevice();
        const module = device.createShaderModule({ code: shader });
        const pipeline = await device.createRenderPipelineAsync({
            layout: "auto",
            vertex: { module, entryPoint: "vertex" },
            fragment: { module, entryPoint: "fragment", targets: [{ format: "rgba16float" }] },
        });
        return {device, pipeline};
    } catch (error) {
        console.warn("WebGPU unavailable", error);
        return null;
    }
})();

function gpuViewer(images, {device, pipeline}) {
    if (images.some(image => image.byteLength > device.limits.maxStorageBufferBindingSize))
        return null;
    const context = canvas.getContext("webgpu");
    if (!context) return null;
    context.configure({
        device, format: "rgba16float", colorSpace: "srgb", alphaMode: "opaque",
        toneMapping: {mode: "extended"},
    });
    const data = images.map(image => {
        const buffer = device.createBuffer({
            size: image.byteLength, usage: GPUBufferUsage.STORAGE | GPUBufferUsage.COPY_DST,
        });
        device.queue.writeBuffer(buffer, 0, image);
        return buffer;
    });
    const uniform = device.createBuffer({
        size: 32, usage: GPUBufferUsage.UNIFORM | GPUBufferUsage.COPY_DST,
    });
    const bindGroup = device.createBindGroup({
        layout: pipeline.getBindGroupLayout(0),
        entries: [uniform, ...data].map((buffer, binding) => ({binding, resource: {buffer}})),
    });
    const state = new DataView(new ArrayBuffer(32));
    return {
        label: "WebGPU · extended range",
        dispose() { for (const buffer of [uniform, ...data]) buffer.destroy(); },
        draw({width, height, x, y, scale, divider}) {
            state.setUint32(0, width, true);
            state.setUint32(4, height, true);
            [x, y, scale, divider, exposure].forEach((value, i) => state.setFloat32(8 + 4*i, value, true));
            state.setUint32(28, Number(difference), true);
            device.queue.writeBuffer(uniform, 0, state);
            const encoder = device.createCommandEncoder();
            const pass = encoder.beginRenderPass({
                colorAttachments: [{view: context.getCurrentTexture().createView(),
                    loadOp: "clear", clearValue: [0, 0, 0, 1], storeOp: "store"}],
            });
            pass.setPipeline(pipeline);
            pass.setBindGroup(0, bindGroup);
            pass.draw(3);
            pass.end();
            device.queue.submit([encoder.finish()]);
        },
    };
}

function sdrViewer([lux, reference], {width, height}) {
    const context = canvas.getContext("2d", {alpha: false});
    const layers = [0, 1].map(() => {
        const layer = document.createElement("canvas");
        layer.width = width;
        layer.height = height;
        return layer.getContext("2d", {alpha: false});
    });
    let lastExposure, lastDifference;
    function write(layer, image) {
        const pixels = layer.createImageData(width, height);
        const gain = 2 ** exposure;
        function encode(value) {
            const c = Math.max(0, Math.min(1, value * gain));
            return 255 * (c < .0031308 ? 12.92 * c : 1.055 * c ** (1 / 2.4) - .055);
        }
        for (let i = 0, j = 0; i < image.length; i += 3, j += 4) {
            if (difference) {
                const d = .2126 * (lux[i] - reference[i]) + .7152 * (lux[i+1] - reference[i+1])
                    + .0722 * (lux[i+2] - reference[i+2]);
                pixels.data[j] = encode(-d);
                pixels.data[j+1] = encode(d);
            } else {
                for (let k = 0; k < 3; k++) pixels.data[j+k] = encode(image[i+k]);
            }
            pixels.data[j+3] = 255;
        }
        layer.putImageData(pixels, 0, 0);
    }
    return {
        label: "Standard range",
        dispose() {},
        draw({x, y, scale, divider}) {
            if (lastExposure !== exposure || lastDifference !== difference) {
                write(layers[0], lux);
                if (!difference) write(layers[1], reference);
                lastExposure = exposure;
                lastDifference = difference;
            }
            context.fillStyle = "#080b10";
            context.fillRect(0, 0, canvas.width, canvas.height);
            const drawLayer = layer => context.drawImage(layer.canvas, x, y, width*scale, height*scale);
            if (difference) {
                drawLayer(layers[0]);
            } else {
                drawLayer(layers[1]);
                context.save();
                context.beginPath();
                context.rect(0, 0, Math.round(divider), canvas.height);
                context.clip();
                drawLayer(layers[0]);
                context.restore();
            }
        },
    };
}

function transform() {
    const {width, height} = scenes[index];
    const w = viewport.clientWidth, h = viewport.clientHeight;
    const scale = Math.min(w / width, h / height) * zoom;
    return {width, height, scale, x: (w-width*scale)/2+panX, y: (h-height*scale)/2+panY};
}

function paint() {
    if (frame) return;
    frame = requestAnimationFrame(() => {
        frame = 0;
        if (!viewer) return;
        const ratio = Math.min(window.devicePixelRatio || 1, 2);
        const w = Math.max(1, Math.round(viewport.clientWidth * ratio));
        const h = Math.max(1, Math.round(viewport.clientHeight * ratio));
        if (canvas.width !== w) canvas.width = w;
        if (canvas.height !== h) canvas.height = h;
        const t = transform();
        viewer.draw({...t, x: t.x*ratio, y: t.y*ratio, scale: t.scale*ratio, divider: split*w});
    });
}

window.validationPixels = (sceneIndex, lux, reference) => pending.get(sceneIndex)?.resolve([lux, reference]);

function loadPixels(sceneIndex) {
    if (pending.has(sceneIndex)) return pending.get(sceneIndex).promise;
    const script = document.createElement("script");
    const entry = {};
    entry.promise = new Promise((resolve, reject) => {
        entry.resolve = resolve;
        script.onerror = () => reject(new Error("Could not load comparison data"));
        script.onload = () => reject(new Error("Comparison data is missing"));
    }).finally(() => {
        pending.delete(sceneIndex);
        script.remove();
    });
    pending.set(sceneIndex, entry);
    script.src = scenes[sceneIndex].pixels;
    document.body.append(script);
    return entry.promise;
}

function readPixels(payload, {width, height}) {
    const bytes = Uint8Array.fromBase64 ? Uint8Array.fromBase64(payload)
        : Uint8Array.from(atob(payload), ch => ch.charCodeAt(0));
    if (bytes.byteLength !== width * height * 12) throw new Error("Unexpected image payload size");
    return new Float32Array(bytes.buffer);
}

function imageUrls(scene, sceneIndex) {
    return scene.pixels
        ? [scene.lux_exr, scene.reference_exr]
        : [`exr/${sceneIndex}/lux.exr`, `exr/${sceneIndex}/reference.exr`];
}

async function loadExrs(scene, urls) {
    if (location.protocol === "file:")
        throw new Error("Open this report with validate.py --serve-report <report directory>");

    exrLoader ??= Promise.all([import("three"), import("three/addons/loaders/EXRLoader.js")])
        .then(([{FloatType}, {EXRLoader}]) => new EXRLoader().setDataType(FloatType))
        .catch(error => {
            exrLoader = undefined;
            throw new Error("Could not load EXRLoader. Check your internet connection.", {cause: error});
        });
    const loader = await exrLoader;
    return Promise.all(urls.map(async url => {
        const response = await fetch(url);
        if (!response.ok) throw new Error(`Could not load ${url} (HTTP ${response.status})`);
        const {data, width, height} = loader.parse(await response.arrayBuffer());
        if (width !== scene.width || height !== scene.height || data.length !== width * height * 4)
            throw new Error(`Unexpected EXR dimensions or channels in ${url}`);

        // EXRLoader returns bottom-up RGBA. The comparison canvas uses top-down RGB.
        const rgb = new Float32Array(width * height * 3);
        for (let y = 0; y < height; y++) {
            let from = (height - 1 - y) * width * 4;
            let to = y * width * 3;
            for (let x = 0; x < width; x++, from += 4, to += 3) {
                rgb[to] = data[from];
                rgb[to + 1] = data[from + 1];
                rgb[to + 2] = data[from + 2];
            }
        }
        return rgb;
    }));
}

function refresh() {
    $("divider").hidden = difference;
    $("divider").style.left = `${100*split}%`;
    $("mode").setAttribute("aria-pressed", String(difference));
    $("mode").textContent = difference ? "Compare (E)" : "Difference (E)";
    $("exposure").textContent = `${exposure >= 0 ? "+" : ""}${exposure.toFixed(1)} stops`;
    paint();
}

function fit() {
    zoom = 1;
    panX = panY = 0;
}

async function show(next) {
    if (next < 0 || next >= scenes.length || next === index) return;
    index = next;
    const scene = scenes[index];
    const display = document.createElement("canvas");
    display.setAttribute("aria-label", `Lux and Reference comparison for ${scene.name}`);
    canvas.replaceWith(display);
    canvas = display;
    viewer?.dispose();
    viewer = null;
    fit();
    $("title").textContent = `${scene.name} (${index+1}/${scenes.length})`;
    $("previous").disabled = index === 0;
    $("next").disabled = index === scenes.length-1;
    $("metrics").textContent = `Mean signed Δ ${scene.mean_difference.toExponential(3)} · RGB (${
        scene.mean_rgb.map(value => value.toExponential(3)).join(", ")}) · ${spp} SPP · Seed ${seed}`;
    const urls = imageUrls(scene, next);
    [$("lux").href, $("reference").href] = urls;
    $("status").textContent = "Loading linear RGB…";
    refresh();
    try {
        const images = scene.pixels
            ? (await loadPixels(next)).map(payload => readPixels(payload, scene))
            : await loadExrs(scene, urls);
        const renderer = await gpu;
        if (canvas !== display) return;
        if (renderer) {
            try {
                viewer = gpuViewer(images, renderer);
            } catch (error) {
                console.warn("HDR canvas unavailable", error);
                const replacement = canvas.cloneNode();
                canvas.replaceWith(replacement);
                canvas = replacement;
            }
        }
        viewer ??= sdrViewer(images, scene);
        $("status").textContent = viewer.label;
        paint();
    } catch (error) {
        if (index === next) $("status").textContent = error.message;
        console.error(error);
    }
}

viewport.addEventListener("wheel", event => {
    event.preventDefault();
    if (index < 0) return;
    const before = transform();
    const x = event.clientX, y = event.clientY;
    const pixels = event.deltaY * (event.deltaMode === 1 ? 16 : event.deltaMode === 2 ? viewport.clientHeight : 1);
    const old = zoom;
    zoom = Math.max(.1, Math.min(64, zoom * Math.exp(-pixels * .002)));
    const after = transform();
    // Keep the same image-space point under the pointer throughout the zoom.
    panX += x - (after.x + (x-before.x)*zoom/old);
    panY += y - (after.y + (y-before.y)*zoom/old);
    paint();
}, {passive: false});

viewport.addEventListener("pointerdown", event => {
    if (event.button !== 0 || drag) return;
    viewport.setPointerCapture(event.pointerId);
    drag = {id: event.pointerId, x: event.clientX, y: event.clientY,
        divider: event.target === $("handle")};
    viewport.classList.toggle("dragging", !drag.divider);
});
viewport.addEventListener("pointermove", event => {
    if (drag?.id !== event.pointerId) return;
    if (drag.divider) {
        split = Math.max(.02, Math.min(.98, event.clientX / viewport.clientWidth));
        refresh();
    } else {
        panX += event.clientX-drag.x;
        panY += event.clientY-drag.y;
        paint();
    }
    drag.x = event.clientX;
    drag.y = event.clientY;
});
viewport.addEventListener("lostpointercapture", event => {
    if (drag?.id !== event.pointerId) return;
    drag = null;
    viewport.classList.remove("dragging");
});
window.addEventListener("resize", paint);
function adjust(amount) {
    exposure = Math.max(-32, Math.min(32, exposure + amount));
    refresh();
}
function toggle() { difference = !difference; refresh(); }
function reset() { fit(); exposure = 0; refresh(); }
$("previous").onclick = () => show(index-1);
$("next").onclick = () => show(index+1);
$("mode").onclick = toggle;
$("reset").onclick = reset;
$("down").onclick = () => adjust(-.5);
$("up").onclick = () => adjust(.5);
document.addEventListener("keydown", event => {
    if (event.altKey || event.ctrlKey || event.metaKey || event.target.isContentEditable) return;
    switch (event.key.toLowerCase()) {
        case "arrowleft": show(index-1); break;
        case "arrowright": show(index+1); break;
        case "e": if (!event.repeat) toggle(); break;
        case " ":
            if (!event.repeat) {
                difference = false;
                split = split === 0 ? 1 : 0;
                refresh();
            }
            break;
        case "r": reset(); break;
        case "=":
        case "+": adjust(.5); break;
        case "-": adjust(-.5); break;
        default: return;
    }
    event.preventDefault();
});
show(0);
</script>
</body>
</html>
"""


def parse_args():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("-s", "--scenes", nargs="+", default=["cbox", "bathroom"])
    parser.add_argument(
        "--seed", type=int, help="Shared random seed. Omit to generate one."
    )
    parser.add_argument("--spp", type=int, default=64)
    parser.add_argument("-o", "--output", type=Path, help="Report directory.")
    parser.add_argument(
        "-i",
        "--integrator",
        help='Lux\' integrator to use. By default "path".',
        default="path",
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
        return args
    if args.spp < 1:
        parser.error("--spp must be positive")
    if args.seed is not None and not 0 <= args.seed <= MAX_SEED:
        parser.error(f"--seed must be between 0 and {MAX_SEED}")
    args.scenes = list(dict.fromkeys(args.scenes))
    for name in args.scenes:
        if (
            name in {".", ".."}
            or Path(name).name != name
            or not all(
                (SCENES / name / scene).is_file()
                for scene in ("scene.lux", "reference.exr")
            )
        ):
            parser.error(
                f"Scene {name!r} must contain scene.lux and reference.exr under scenes/"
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


def write_pair(folder, name, index, reference_path, report_root, *, write_pixels):
    import numpy as np

    lux = read_exr(folder / "lux.exr")
    reference = read_exr(reference_path)
    if lux.shape != reference.shape:
        raise ValueError(
            f"{name} has different film dimensions: {lux.shape} and {reference.shape}"
        )
    mean_rgb = lux.mean(axis=(0, 1), dtype=np.float64) - reference.mean(
        axis=(0, 1), dtype=np.float64
    )
    height, width, _ = lux.shape
    if write_pixels:
        # Classic scripts allow a report opened from disk to load data without fetch/CORS.
        with (folder / "pixels.js").open("wb") as stream:
            stream.write(f'window.validationPixels({index}, "'.encode())
            stream.write(base64.b64encode(memoryview(lux).cast("B")))
            stream.write(b'","')
            stream.write(base64.b64encode(memoryview(reference).cast("B")))
            stream.write(b'");\n')
    return {
        "name": name,
        "width": width,
        "height": height,
        "lux_exr": f"{name}/lux.exr",
        "reference_exr": Path(os.path.relpath(reference_path, report_root)).as_posix(),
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
    log.write_text(f"SPP: {args.spp}\nSeed: {seed}\nScenes: {', '.join(args.scenes)}\n")
    steps = len(args.scenes) + 2

    def progress(done, message):
        filled = round(24 * done / steps)
        print(
            f"[{'#' * filled}{'-' * (24 - filled)}] {done}/{steps} {message}",
            flush=True,
        )

    progress(0, "Building Lux")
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
    lux_exe = BUILD / "lux"
    if not lux_exe.is_file():
        lux_exe = BUILD / "Release" / "lux"
    if not lux_exe.is_file():
        raise RuntimeError(f"Cannot find the Lux executable under {BUILD}")

    records = []
    for index, name in enumerate(args.scenes):
        folder = output / name
        folder.mkdir(exist_ok=True)
        scene = SCENES / name
        progress(1 + index, f"{name} · Lux")
        run(
            [
                lux_exe,
                scene / "scene.lux",
                "--spp",
                args.spp,
                "--seed",
                seed,
                "-o",
                folder / "lux.exr",
                "--integrator",
                args.integrator,
            ],
            log,
            scene,
        )
        reference = scene / "reference.exr"
        records.append(
            write_pair(
                folder,
                name,
                index,
                reference,
                output,
                write_pixels=not args.no_pixels_js,
            )
        )

    progress(steps - 1, "Writing HTML report")
    metadata = {
        "created": now.isoformat(),
        "spp": args.spp,
        "seed": seed,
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
    except (OSError, ValueError, RuntimeError) as error:
        raise SystemExit(f"Validation failed: {error}") from None


if __name__ == "__main__":
    main()
