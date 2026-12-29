"""Plot wall time and peak resident memory from a Lux benchmark JSON file."""

import argparse
import json
import math
from pathlib import Path
from textwrap import fill

from matplotlib.figure import Figure
from matplotlib.ticker import MaxNLocator

SCENE_NAMES = {
    "cbox": "Cornell Box",
    "cbox-glass": "Cornell Box Glass",
    "cbox-two-lights": "Cornell Box with Two Lights",
    "veach-mis": "Veach MIS",
    "material-test-ball": "Material Test Ball",
    "bathroom": "Contemporary Bathroom",
    "kitchen": "Country Kitchen",
    "classroom": "Japanese Classroom",
    "hall": "Modern Hall",
    "cbox-fog": "Cornell Box with Fog",
    "bunny": "Jade Bunny",
    "cloud-balls": "Ocean of Cloud Balls",
    "cbox-smoke": "Cornell Box with Smoke",
    "disney-clouds": "Disney Cloud",
}
RENDERERS = {
    "lux": ("Lux", "#00798c"),
    "pbrt": ("PBRT", "#a25622"),
    "mitsuba": ("Mitsuba", "#6355aa"),
}
PANELS = (
    ("seconds", "Wall time", "Seconds", ".2f"),
    ("peak_mib", "Peak resident memory", "MiB", ".0f"),
)
BACKGROUND = "#f8f9fc"
TEXT = "#18233a"
SECONDARY_TEXT = "#43516b"


def read_medians(results):
    """Read the present renderer series, including historical native results."""
    if not results:
        raise ValueError("The benchmark contains no scenes")

    medians = {}
    for scene, record in results.items():
        row = dict(record["median"])
        native = row.pop("renderer", None)
        if "lux" not in row and native is not None:
            row["lux"] = native
        if not row:
            raise ValueError(f"{scene} contains no renderer medians")

        medians[scene] = {}
        for renderer, values in row.items():
            if renderer not in RENDERERS:
                raise ValueError(f"Unknown renderer {renderer!r} in {scene}")
            metrics = {key: float(values[key]) for key, *_ in PANELS}
            if any(not math.isfinite(value) or value < 0 for value in metrics.values()):
                raise ValueError(
                    f"{scene} contains invalid {renderer} benchmark metrics"
                )
            medians[scene][renderer] = metrics
    return medians


def describe_run(data, renderers):
    parts = []
    if "spp" in data:
        parts.append(f"{data['spp']} SPP")
    if "threads" in data:
        threads = data["threads"]
        parts.append(f"{threads} rendering thread" + ("" if threads == 1 else "s"))
    repeat = data.get("repeat")
    if repeat is None:
        counts = {
            len(samples)
            for record in data["results"].values()
            for samples in record.get("runs", {}).values()
        }
        if len(counts) == 1:
            repeat = counts.pop()
    if repeat:
        parts.append(f"Median of {repeat} run" + ("" if repeat == 1 else "s"))
    if "mitsuba" in renderers and "mitsuba_variant" in data:
        parts.append(f"Mitsuba {data['mitsuba_variant']}")
    return "  ·  ".join(parts)


def draw_panel(ax, medians, renderers, metric, title, unit, value_format):
    ax.set_facecolor(BACKGROUND)
    ax.set_title(title, loc="left", pad=13, fontsize=15, weight="bold", color=TEXT)
    ax.set_xlabel(unit, labelpad=9, fontsize=11, color=SECONDARY_TEXT)
    ax.set_ylim(len(medians) - 0.48, -0.52)
    ax.xaxis.set_major_locator(MaxNLocator(nbins=7, min_n_ticks=3))
    ax.set_axisbelow(True)
    ax.grid(axis="x", color="#d9dfea", linewidth=0.75)
    for spine in ax.spines.values():
        spine.set_visible(False)
    ax.tick_params(axis="both", length=0, labelsize=10, colors=SECONDARY_TEXT)

    largest = 0
    spacing = 0.73 / len(renderers)
    for index, engine in enumerate(renderers):
        offset = (index - (len(renderers) - 1) / 2) * spacing
        label, color = RENDERERS[engine]
        samples = [
            (row + offset, values[engine][metric])
            for row, values in enumerate(medians.values())
            if engine in values
        ]
        rows, values = zip(*samples)
        largest = max(largest, max(values))
        bars = ax.barh(rows, values, height=spacing * 0.84, color=color, label=label)
        ax.bar_label(
            bars,
            labels=[format(value, value_format) for value in values],
            padding=4,
            fontsize=8.5,
            color="#202c43",
        )
    ax.set_xlim(0, largest * 1.16 or 1)


def plot_benchmark(data, output):
    medians = read_medians(data["results"])
    renderers = [
        engine for engine in RENDERERS if any(engine in row for row in medians.values())
    ]
    names = [
        fill(
            SCENE_NAMES.get(scene, scene.replace("-", " ").replace("_", " ").title()),
            width=32,
            break_on_hyphens=False,
        )
        for scene in medians
    ]
    scene_count = len(names)
    tallest_label = max(name.count("\n") + 1 for name in names)
    row_height = max(0.55, 0.16 * tallest_label + 0.12)
    header_height, footer_height = 1.56, 0.83
    page_height = header_height + max(3.1, row_height * scene_count) + footer_height
    fig = Figure(figsize=(14, page_height), facecolor=BACKGROUND)
    left, right = fig.subplots(1, 2, sharey=True, gridspec_kw={"wspace": 0.23})
    # Keep header and footer spacing fixed while the chart grows with the scene count.
    fig.subplots_adjust(
        left=0.235,
        right=0.96,
        top=1 - header_height / page_height,
        bottom=footer_height / page_height,
    )
    title = " · ".join(RENDERERS[engine][0] for engine in renderers)
    fig.text(
        0.065, 1 - 0.53 / page_height, title, fontsize=29, weight="bold", color=TEXT
    )
    fig.text(
        0.067,
        1 - 0.85 / page_height,
        f"CPU rendering benchmark across {scene_count} "
        + ("scene" if scene_count == 1 else "scenes"),
        fontsize=14,
        color=SECONDARY_TEXT,
    )
    fig.text(
        0.067,
        1 - 1.08 / page_height,
        describe_run(data, renderers),
        fontsize=11,
        color=SECONDARY_TEXT,
    )

    for ax, panel in zip((left, right), PANELS):
        draw_panel(ax, medians, renderers, *panel)
    left.set_yticks(range(scene_count), names, fontsize=10.5)
    left.tick_params(axis="y", pad=11)
    fig.legend(
        *left.get_legend_handles_labels(),
        loc="upper right",
        bbox_to_anchor=(0.963, 1 - 0.31 / page_height),
        ncol=len(renderers),
        frameon=False,
        labelcolor=TEXT,
        fontsize=10.5,
        handlelength=1.3,
    )
    fig.text(
        0.067,
        0.24 / page_height,
        "Lower is better. Wall time includes scene loading and EXR output. "
        "Fixed SPP compares process cost at the same sample budget.",
        fontsize=9.7,
        color=SECONDARY_TEXT,
    )
    fig.savefig(output, dpi=180)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("input", type=Path, help="Benchmark JSON from benchmark.py.")
    parser.add_argument(
        "-o",
        "--output",
        type=Path,
        help="PDF or PNG path. Defaults to <input-stem>-barplot.pdf.",
    )
    args = parser.parse_args()
    output = args.output or args.input.with_name(f"{args.input.stem}-barplot.pdf")
    if output.suffix.lower() not in {".pdf", ".png"}:
        parser.error("Choose a .pdf or .png output file")
    try:
        data = json.loads(args.input.read_text(encoding="utf-8"))
        plot_benchmark(data, output)
    except (OSError, KeyError, TypeError, ValueError) as error:
        parser.exit(1, f"plot_benchmark: {error}\n")
    print(output)


if __name__ == "__main__":
    main()
