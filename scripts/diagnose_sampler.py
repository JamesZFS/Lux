"""Reproduce the legacy and hashed PCG seeding, and compare matched fog renders."""

import argparse
import json
from pathlib import Path

import matplotlib.pyplot as plt
import numpy as np
import OpenEXR

WIDTH, HEIGHT, SPP, SEED, DIMENSIONS = 1280, 720, 64, 23, 12
A = np.uint64(6364136223846793005)


def mix(x):
    """SplitMix64 finalizer, matching IndependentSampler's unsigned operations."""
    x = (x ^ (x >> 30)) * np.uint64(0xBF58476D1CE4E5B9)
    x = (x ^ (x >> 27)) * np.uint64(0x94D049BB133111EB)
    return x ^ (x >> 31)


def initialize(key, hashed):
    if hashed:
        return mix(key + mix(np.uint64(SEED) + np.uint64(0x9E3779B97F4A7C15))), (
            mix(key) << 1
        ) | 1
    increment = (key << 1) | 1
    return (A + 1) * increment + A * np.uint64(SEED), increment


def means(hashed):
    """Mean of each of the first PCG dimensions, at each pixel."""
    result = np.empty((DIMENSIONS, HEIGHT, WIDTH))
    samples = np.arange(SPP, dtype=np.uint64)
    with np.errstate(over="ignore"):
        for y in range(0, HEIGHT, 16):
            stop = min(y + 16, HEIGHT)
            pixels = np.arange(y * WIDTH, stop * WIDTH, dtype=np.uint64)
            key = (pixels[:, None] << 32) | samples
            state, increment = initialize(key, hashed)
            for d in range(DIMENSIONS):
                x = (((state >> 18) ^ state) >> 27).astype(np.uint32)
                rot = (state >> 59).astype(np.uint32)
                bits = (x >> rot) | (x << ((-rot) & 31))
                u = (bits >> 8) * 2.0**-24
                result[d, y:stop] = u.mean(axis=1).reshape(stop - y, WIDTH)
                state = state * A + increment
    return result


def spatial_stats(image):
    return {
        "horizontal": float(
            np.corrcoef(image[:, :-1].ravel(), image[:, 1:].ravel())[0, 1]
        ),
        "vertical": float(
            np.corrcoef(image[:-1, :].ravel(), image[1:, :].ravel())[0, 1]
        ),
        "std": float(image.std()),
    }


def autocorrelation(image, radius=16):
    x = image - image.mean()
    # Zero pad so that nearby lags do not wrap across opposite image edges.
    power = np.abs(np.fft.fft2(x, s=tuple(2 * n for n in x.shape))) ** 2
    ac = np.fft.fftshift(np.fft.ifft2(power).real)
    h, w = image.shape
    return ac[h - radius : h + radius + 1, w - radius : w + radius + 1] / ac[h, w]


def read_exr(path):
    return OpenEXR.File(str(path)).channels()["RGB"].pixels.astype(np.float64)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--before", type=Path, required=True)
    parser.add_argument("--after", type=Path, required=True)
    parser.add_argument("--reference", type=Path, required=True)
    parser.add_argument("--original", type=Path, help="Optional original render")
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    # Smooth wall, away from emitters and the glossy panels.
    roi = np.s_[25:245, 96:416]
    ref = read_exr(args.reference)[roi].mean(axis=2)
    fig, axes = plt.subplots(3, 2, figsize=(10, 9), layout="constrained")
    result = {
        "settings": {
            "width": WIDTH,
            "height": HEIGHT,
            "spp": SPP,
            "seed": SEED,
            "wall_roi_xyxy": [96, 25, 416, 245],
        }
    }
    for column, (label, hashed, path) in enumerate(
        [("Legacy", False, args.before), ("Hashed", True, args.after)]
    ):
        fields = means(hashed)
        render = read_exr(path)
        assert render.shape == (HEIGHT, WIDTH, 3)
        wall = render[roi]
        residual = (wall.mean(axis=2) - ref) / np.maximum(ref, 1e-8)
        ac = autocorrelation(residual)
        off_center = ac.ravel().copy()
        off_center[len(off_center) // 2] = 0
        result[label] = {
            "sample_dimensions": [spatial_stats(f) for f in fields],
            "wall_relative_residual": spatial_stats(residual),
            "wall_relative_mean_error": float(residual.mean()),
            "wall_max_absolute_nonzero_lag_acf": float(np.max(np.abs(off_center))),
        }
        ax = axes[0, column]
        ax.imshow(fields[1][roi], cmap="gray", vmin=0.38, vmax=0.62)
        ax.set_title(f"{label}: mean of random dimension 1 (64 SPP)")
        ax = axes[1, column]
        ax.imshow(np.clip(2 * np.maximum(wall, 0) ** (1 / 2.2), 0, 1))
        ax.set_title(f"{label}: rendered wall, identical display transform")
        ax = axes[2, column]
        im = ax.imshow(
            ac,
            cmap="RdBu_r",
            vmin=-0.2,
            vmax=0.2,
            extent=(-16.5, 16.5, 16.5, -16.5),
        )
        ax.set_title(f"{label}: wall residual autocorrelation")
        ax.set_xlabel("Horizontal pixel lag")
        ax.set_ylabel("Vertical pixel lag")
        fig.colorbar(im, ax=ax, shrink=0.75)
        for ax in axes[:2, column]:
            ax.set_axis_off()
    fig.savefig(args.output / "comparison.png", dpi=180)
    plt.close(fig)

    if args.original:
        original = read_exr(args.original)[roi].mean(axis=2)
        residual = (original - ref) / np.maximum(ref, 1e-8)
        result["User original"] = {"wall_relative_residual": spatial_stats(residual)}

    # Explicit same-state and same-stream counterexamples (outside this film).
    keys = np.array([0, 1, WIDTH, 1 << 30, 1 << 31], dtype=np.uint64) << 32
    with np.errstate(over="ignore"):
        old_state, old_inc = initialize(keys, False)
        new_state, new_inc = initialize(keys, True)
    result["initial_states"] = [
        {
            "pixel": int(k >> 32),
            "old_state": f"{s:016x}",
            "old_increment": f"{i:016x}",
            "new_state": f"{t:016x}",
            "new_increment": f"{j:016x}",
        }
        for k, s, i, t, j in zip(keys, old_state, old_inc, new_state, new_inc)
    ]
    (args.output / "metrics.json").write_text(json.dumps(result, indent=2) + "\n")


if __name__ == "__main__":
    main()
