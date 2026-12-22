"""Check schedule and thread-count independence at full Cornell box resolution."""

import subprocess

import numpy as np
from compare import rgb
from reference import CORNELL_SIZE, ROOT, SCENE

if __name__ == "__main__":
    folder = ROOT / "results/schedule"
    folder.mkdir(parents=True, exist_ok=True)
    for mode, threads in [("tile", 1), ("sample", 4)]:
        subprocess.run(
            [
                ROOT / "build/render",
                SCENE,
                "--schedule",
                mode,
                "--threads",
                str(threads),
                "--size",
                str(CORNELL_SIZE),
                "--spp",
                "48",
                "--output",
                folder / f"{mode}.exr",
            ],
            check=True,
        )
    np.testing.assert_array_equal(rgb(folder / "tile.exr"), rgb(folder / "sample.exr"))
    print("Identical pixels")
