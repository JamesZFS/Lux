"""Use the supplied PBRT v4 Cornell box with its original RGB inputs."""

import re
from pathlib import Path

CORNELL_SIZE = 1024
ROOT = Path(__file__).resolve().parents[1]
SCENE = ROOT / "scenes/cbox.json"
SOURCE = ROOT / "scenes/cornell-box.pbrt"


def export(path, depth, spp, channel=None):
    s = SOURCE.read_text()
    for key, value in [
        ("xresolution", CORNELL_SIZE),
        ("yresolution", CORNELL_SIZE),
        ("maxdepth", depth),
        ("pixelsamples", spp),
    ]:
        s = re.sub(f'"integer {key}"' + r"\s*\[.*?\]", f'"integer {key}" [{value}]', s)
    if channel is not None:
        # A separate flat spectrum per primary reproduces RGB's component-wise
        # products without PBRT's spectrum reconstruction for colored materials.
        def material(m):
            v = m[1].split()[channel]
            return f'"spectrum reflectance" [360 {v} 830 {v}]'

        def emission(m):
            v = m[1].split()[channel]
            return f'"spectrum L" [360 1 830 1] "float scale" {v}'

        s = re.sub(r'"rgb reflectance"\s*\[([^\]]+)\]', material, s)
        s = re.sub(r'"rgb L"\s*\[([^\]]+)\]', emission, s)
    path.write_text(s)
