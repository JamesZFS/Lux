"""Generate two independent estimates, measure signed error, then inspect in tev."""

import argparse
import json
import subprocess

import numpy as np
import OpenEXR
from PIL import Image
from reference import CORNELL_SIZE, ROOT, SCENE, export


def rgb(path):
    a = OpenEXR.File(str(path)).channels()["RGB"].pixels.astype(np.float64)
    if a.shape != (CORNELL_SIZE, CORNELL_SIZE, 3):
        raise ValueError(f"Unexpected Cornell box image shape {a.shape} in {path}")
    if not np.isfinite(a).all():
        raise ValueError(f"Non-finite samples in {path}")
    return a


def run(case):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--size", type=int, choices=[CORNELL_SIZE], default=CORNELL_SIZE
    )
    parser.add_argument("--spp", type=int, default=1024)
    parser.add_argument(
        "--reference-spp", type=int, default=4096 if case == "plain" else 1024
    )
    parser.add_argument("--seed", type=int, default=1)
    parser.add_argument("--render", default=ROOT / "build/render")
    parser.add_argument("--no-tev", action="store_true")
    if case != "plain":
        parser.add_argument(
            "--matched-rgb",
            action="store_true",
            help="Trace each primary independently with PBRT",
        )
    args = parser.parse_args()
    matched = getattr(args, "matched_rgb", False)
    if case == "plain" and args.reference_spp <= 256:
        parser.error("Plain path reference needs more than 256 spp")
    folder = ROOT / "results" / (case + "-matched" if matched else case)
    folder.mkdir(parents=True, exist_ok=True)
    method = "direct" if case == "direct" else "path"
    target = folder / f"{method}.exr"
    depth = 1 if case == "direct" else json.loads(SCENE.read_text())["depth"]

    def render(filename, integrator, spp, seed):
        subprocess.run(
            [
                args.render,
                SCENE,
                "--integrator",
                integrator,
                "--output",
                filename,
                "--seed",
                str(seed),
                "--size",
                str(args.size),
                "--depth",
                str(depth),
                "--spp",
                str(spp),
            ],
            check=True,
        )

    render(target, method, args.spp, args.seed)
    if case == "plain":
        reference = folder / "plain.exr"
        render(reference, "simplepath", args.reference_spp, args.seed + 90)
    else:

        def pbrt(label, channel=None):
            scene = folder / f"{label}.pbrt"
            raw = folder / f"{label}.exr"
            export(scene, depth, args.reference_spp, channel)
            subprocess.run(
                [
                    "pbrt",
                    "--quiet",
                    "--seed",
                    str(args.seed + 90),
                    "--outfile",
                    raw,
                    scene,
                ],
                check=True,
            )
            return raw

        if matched:
            channels = []
            for i, name in enumerate("RGB"):
                # Recover the constant spectral amplitude for this primary alone.
                raw = pbrt(f"channel-{name}", i)
                channels.append(rgb(raw) @ [0.2126, 0.7152, 0.0722])
            reference = folder / "matched.exr"
            OpenEXR.File({}, {"RGB": np.stack(channels, axis=-1).astype("f")}).write(
                str(reference)
            )
        else:
            reference = pbrt("pbrt-rgb")

    a, b = rgb(target), rgb(reference)
    d = a - b
    stats = {"options": vars(args)}
    for i, name in enumerate("RGB"):
        diff = d[..., i]
        blocks = [
            v.mean()
            for row in np.array_split(diff, 4)
            for v in np.array_split(row, 4, axis=1)
        ]
        stats[name] = {
            "target": float(a[..., i].mean()),
            "reference": float(b[..., i].mean()),
            "mean_signed": float(diff.mean()),
            "relative_percent": float(100 * diff.mean() / b[..., i].mean()),
            "rmse": float(np.sqrt((diff**2).mean())),
            "approximate_se": float(diff.std(ddof=1) / np.sqrt(diff.size)),
            "positive": int((diff > 0).sum()),
            "negative": int((diff < 0).sum()),
            "block_means": np.reshape(blocks, (4, 4)).tolist(),
        }
    report = json.dumps(stats, indent=2, default=str)
    (folder / "metrics.json").write_text(report + "\n")
    print(report, flush=True)

    def signed(delta):
        return np.stack([-delta, delta, np.zeros_like(delta)], axis=-1) * 32

    def save(name, panels):
        preview = np.clip(np.hstack(panels), 0, 1) ** (1 / 2.2)
        Image.fromarray((255 * preview).astype("uint8")).save(folder / name)

    save("comparison.png", [a, b, signed(d.mean(axis=2))])
    save("channels.png", [signed(d[..., i]) for i in range(3)])
    if not args.no_tev:
        subprocess.run(
            ["tev", "-n", "-m", "E", "-t", "PN", "-e", "5", target, reference],
            check=True,
        )
