# CPU benchmark history

Each entry is the median of three fresh process runs. Lower time and peak resident memory are better. The ratio divides PBRT wall time by native wall time. See the [S5 raw samples](S5.json) and [S6 raw samples](S6.json) for each process, the host platform and executable SHA-256 identifiers.

| Stage | Scene | Film | Depth | Native s | PBRT s | Ratio | Native MiB | PBRT MiB |
| --- | --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| S5 | Cornell Box | 1024 × 1024 | 65 | 0.586 | 2.381 | 4.06× | 51.98 | 83.33 |
| S5 | Veach MIS | 1280 × 720 | 3 | 0.413 | 1.723 | 4.17× | 48.00 | 77.11 |
| S6 | Cornell Box | 1024 × 1024 | 65 | 0.599 | 2.410 | 4.03× | 50.97 | 82.42 |
| S6 | Veach MIS | 1280 × 720 | 3 | 0.432 | 1.735 | 4.01× | 48.23 | 77.19 |
| S6 | Contemporary Bathroom | 1024 × 1024 | 17 | 1.804 | 5.856 | 3.25× | 187.44 | 477.14 |
| S6 | Country Kitchen | 1280 × 720 | 17 | 1.390 | 5.507 | 3.96× | 251.80 | 567.84 |
| S6 | San Miguel courtyard | 1600 × 1100 | 5 | 8.205 | 12.362 | 1.51× | 1014.28 | 2107.17 |

## Change since S5

S5 is both the first measured stage and the predecessor of S6. The native Release binary changed. The host platform (macOS 27.2 arm64), PBRT binary, thread count, samples, film sizes and depth limits for the two common scenes stayed the same.

| S6 relative to S5 | Wall time | Peak RSS |
| --- | ---: | ---: |
| Cornell Box | +2.16% | −1.95% |
| Veach MIS | +4.56% | +0.49% |

The small scenes cost an additional 13 ms and 19 ms respectively in these runs. The first Cornell run was slower in both stages. The three-run sample and subsecond timings limit attribution to a particular change. S6 establishes the first baseline for the production scenes. San Miguel has the largest absolute footprint and the smallest time advantage over PBRT.

## Lux interiors benchmark

Release CPU builds at 8 SPP with eight requested rendering threads. Each cell reports the median of three fresh processes. Mitsuba used `scalar_rgb`. This is a fixed-sample workload across the three supplied scene formats. See [raw samples and executable fingerprints](Lux-interiors.json).

| Scene | Film | Lux s | PBRT s | Mitsuba s | Lux MiB | PBRT MiB | Mitsuba MiB |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Cornell Box | 1024 × 1024 | 0.587 | 2.405 | 1.330 | 52.39 | 82.44 | 72.17 |
| Cornell Box Glass | 1024 × 1024 | 0.673 | 2.062 | 1.408 | 52.52 | 83.05 | 69.31 |
| Veach MIS | 1280 × 720 | 0.442 | 1.740 | 0.787 | 48.23 | 77.28 | 72.39 |
| Material Test Ball | 1280 × 720 | 0.811 | 1.889 | 1.239 | 113.16 | 141.69 | 117.52 |
| Contemporary Bathroom | 1024 × 1024 | 2.263 | 5.646 | 3.557 | 234.06 | 479.78 | 247.39 |
| Country Kitchen | 1280 × 720 | 1.397 | 5.469 | 2.862 | 251.92 | 561.70 | 303.84 |
| Japanese Classroom | 1280 × 720 | 1.602 | 5.225 | 3.667 | 89.95 | 234.45 | 237.22 |
| Modern Hall | 1024 × 1024 | 1.249 | 5.293 | 3.299 | 77.14 | 192.83 | 97.25 |

### Lux change from recorded baselines

Percentages compare Lux process wall time and peak RSS. The original Bath workload came from the PBRT-exported scene. Its current Lux version uses the Mitsuba geometry and materials, so its deltas include the workload change. Veach uses separable Smith masking in the current Lux scene. San Miguel remains in the historical record.

| Scene | Wall vs. S6 | RSS vs. S6 | Wall vs. S5 | RSS vs. S5 |
| --- | ---: | ---: | ---: | ---: |
| Cornell Box | -1.92% | +2.79% | +0.20% | +0.78% |
| Veach MIS | +2.29% | +0.00% | +6.96% | +0.49% |
| Contemporary Bathroom | +25.39% | +24.87% | — | — |
| Country Kitchen | +0.49% | +0.05% | — | — |

The current platform reports `macOS-27.3.1-arm64-arm-64bit-Mach-O`, compared with `macOS-27.2-arm64-arm-64bit-Mach-O` for S6. The operating system changed, so the percentages describe the recorded runs and do not isolate renderer code changes. The PBRT executable matches the recorded baseline fingerprint. Raw samples include the Lux binary, PBRT binary and Mitsuba launcher fingerprints, and hashes of each scene input. The first Hall, Classroom, Material Test Ball, Cornell Box Glass and Mitsuba results establish new baselines.

Mitsuba and Lux use RGB transport, while PBRT uses spectral transport. The supplied scene versions can differ in scattering models, path limits, geometry or film encoding. Use these measurements to compare process cost at the same sample budget. An equal-error comparison would require a separate experiment.

## V1–V2 homogeneous volume milestone

Medians of three fresh processes at 8 SPP with eight requested threads. Mitsuba used `scalar_rgb`. [Raw runs, scene hashes and executable fingerprints](V1-V2.json).

| Scene | Film | Lux s | PBRT s | Mitsuba s | Lux MiB | PBRT MiB | Mitsuba MiB |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| cbox | 1024 × 1024 | 0.642 | 2.494 | 1.429 | 52.38 | 82.97 | 71.19 |
| veach-mis | 1280 × 720 | 0.454 | 1.841 | 0.848 | 48.08 | 76.31 | 73.58 |
| cbox-fog | 1024 × 1024 | 0.622 | 2.682 | 2.686 | 52.31 | 82.69 | 74.36 |
| cloud-balls | 1280 × 720 | 0.536 | 3.120 | 0.979 | 60.44 | 85.70 | 109.03 |
| bunny | 1280 × 720 | 0.474 | 2.202 | 1.373 | 107.31 | 138.27 | 199.36 |

| Lux scene | Wall vs. S6_2 | RSS vs. S6_2 | Wall vs. S5 | RSS vs. S5 |
| --- | ---: | ---: | ---: | ---: |
| cbox | +0.56% | -0.09% | +9.54% | +0.75% |
| veach-mis | +1.19% | +0.33% | +9.93% | +0.16% |

This run reports `macOS-27.3.1-arm64-arm-64bit-Mach-O`. S6_2 reports `macOS-27.3.1-arm64-arm-64bit-Mach-O` and S5 reports `macOS-27.2-arm64-arm-64bit-Mach-O`. Compared with S6_2, changed executable fingerprints: `lux`. Changed surface scene inputs: none. The three volume fixtures establish their first baseline. The volume estimators and sampling strategies differ across renderers, so the results measure fixed-sample process cost.

## Volumetric MIS benchmark

Medians of three fresh CPU processes at 8 SPP with eight requested rendering threads. [Raw runs, scene hashes and executable fingerprints](VolPath.json).

| Scene | Lux s | PBRT s | Mitsuba s | Lux MiB | PBRT MiB | Mitsuba MiB |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| cbox | 0.669 | 2.565 | 1.502 | 52.38 | 82.81 | 71.12 |
| veach-mis | 0.466 | 1.844 | 0.876 | 48.16 | 77.53 | 73.81 |
| hall | 1.305 | 5.341 | 3.404 | 77.05 | 192.03 | 96.48 |
| cbox-fog | 0.936 | 2.771 | 2.741 | 52.45 | 82.75 | 72.00 |
| cloud-balls | 1.440 | 3.155 | 0.977 | 60.08 | 85.92 | 108.59 |
| bunny | 1.075 | 2.951 | 1.466 | 59.42 | 96.45 | 84.11 |

| Lux scene | Wall vs. V1–V2 | RSS vs. V1–V2 | Wall vs. S5 | RSS vs. S5 |
| --- | ---: | ---: | ---: | ---: |
| cbox | +4.23% | +0.00% | +14.17% | +0.75% |
| veach-mis | +2.46% | +0.16% | +12.64% | +0.33% |
| cbox-fog | +50.52% | +0.27% | — | — |
| cloud-balls | +168.69% | -0.59% | — | — |
| bunny | +126.71% | -44.63% | — | — |

The current host reports `macOS-27.3.1-arm64-arm-64bit-Mach-O`. V1–V2 reports `macOS-27.3.1-arm64-arm-64bit-Mach-O` and S5 reports `macOS-27.2-arm64-arm-64bit-Mach-O`. Compared with V1–V2, the executable fingerprints changed for `lux`. Shared scene inputs changed for `cloud-balls`, `bunny`. Hall now uses `volpath` with an absorbing medium. The other volume scenes use `volpath` where the earlier Lux runs used `simplevolpath`. The results compare cost at a fixed sample count.

## Pre-V3 baseline

Medians of 3 fresh CPU processes at 8 SPP and 8 requested threads. Mitsuba used `scalar_rgb`. [Raw runs](Pre-V3.json) and [bar plot](Pre-V3-barplot.pdf).

| Scene | Lux s | PBRT s | Mitsuba s | Lux MiB | PBRT MiB | Mitsuba MiB |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| cbox | 0.618 | 2.473 | 1.352 | 52.31 | 84.34 | 71.50 |
| veach-mis | 0.426 | 1.740 | 0.780 | 48.22 | 77.14 | 72.95 |
| hall | 1.201 | 4.977 | 3.170 | 77.08 | 192.62 | 97.69 |
| cbox-fog | 0.883 | 2.543 | 2.467 | 52.44 | 82.91 | 72.23 |
| cloud-balls | 1.317 | 2.943 | 0.943 | 60.45 | 85.91 | 108.45 |
| bunny | 1.006 | 2.718 | 1.386 | 59.61 | 96.47 | 84.14 |

| Scene | Lux wall vs. VolPath | Lux RSS vs. VolPath | Lux wall vs. S5 | Lux RSS vs. S5 |
| --- | ---: | ---: | ---: | ---: |
| cbox | -7.57% | -0.12% | +5.53% | +0.63% |
| veach-mis | -8.42% | +0.13% | +3.16% | +0.46% |
| hall | -7.95% | +0.04% | — | — |
| cbox-fog | -5.68% | -0.03% | — | — |
| cloud-balls | -8.53% | +0.62% | — | — |
| bunny | -6.47% | +0.32% | — | — |

Host `macOS-27.3.1-arm64-arm-64bit-Mach-O`. Executable fingerprints changed since VolPath for lux. Shared scene inputs changed for none. Timing measures fixed-sample process cost.

## V3 heterogeneous volumes

Medians of 3 fresh CPU processes at 8 SPP and 8 requested threads. Mitsuba used `scalar_rgb`. [Raw runs](V3.json) and [bar plot](V3-barplot.pdf).

| Scene | Lux s | PBRT s | Mitsuba s | Lux MiB | PBRT MiB | Mitsuba MiB |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| cbox | 0.702 | 2.595 | 1.514 | 52.41 | 83.27 | 72.48 |
| veach-mis | 0.488 | 1.846 | 0.847 | 49.75 | 76.19 | 73.81 |
| hall | 1.262 | 5.263 | 3.331 | 78.64 | 192.67 | 93.59 |
| cbox-fog | 0.929 | 2.625 | 2.643 | 53.89 | 83.80 | 71.69 |
| cloud-balls | 1.376 | 3.091 | 0.933 | 61.78 | 85.27 | 108.47 |
| bunny | 1.057 | 2.911 | 1.438 | 60.73 | 97.12 | 81.59 |
| cbox-smoke | 2.200 | 5.116 | 7.789 | 57.16 | 87.50 | 74.61 |
| disney-clouds | 9.255 | 8.347 | 37.656 | 75.14 | 101.45 | 174.03 |

| Scene | Lux wall vs. Pre-V3 | Lux RSS vs. Pre-V3 | Lux wall vs. S5 | Lux RSS vs. S5 |
| --- | ---: | ---: | ---: | ---: |
| cbox | +13.53% | +0.18% | +19.81% | +0.81% |
| veach-mis | +14.52% | +3.18% | +18.14% | +3.65% |
| hall | +5.09% | +2.03% | — | — |
| cbox-fog | +5.25% | +2.77% | — | — |
| cloud-balls | +4.45% | +2.20% | — | — |
| bunny | +5.11% | +1.89% | — | — |

Host `macOS-27.3.1-arm64-arm-64bit-Mach-O`. Executable fingerprints changed since Pre-V3 for lux. Shared scene inputs changed for none. Timing measures fixed-sample process cost.

Direct `.vdb` support was enabled in the Lux build. Both new scenes load the shared NanoVDB grid in Lux and PBRT. Mitsuba loads the corresponding dense VOL grid.

## Method and limitations

- CPU path tracing at 8 SPP with eight requested rendering threads. Each run is serial. The current benchmark rotates renderer order across the three repeats. No explicit warm-up or cache flush. Background system activity can affect timings.
- [Measurement code](../scripts/benchmark.py) times process launch through exit, including scene parsing, geometry and acceleration structure builds, transport, EXR output and shutdown. Offline scene conversion, Python analysis and display are excluded. Peak RSS comes from each child's wait4 result in bytes on macOS and KiB on Linux, converted to MiB. This includes shared resident pages and differs from a heap allocation count.
- Native uses RGB, PCG, Embree and tile scheduling. PBRT v4 uses spectral transport and its own sampler, light selection, acceleration and output pipeline. Both use the same camera and nominal sample budget. San Miguel uses the full film, box filtering and surface path tracing in both. 
- These results compare cost at fixed SPP. They do not measure time to equal image error. Keep high-SPP correctness checks separate from the benchmark.

## Run a benchmark on request

The user manages this benchmark archive and the run logs in `results/`. Run benchmarks and update records or plots only when requested.

Build Release and install the [scene assets](../scenes/README.md). Run from the project root on an otherwise idle machine.

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 8
python3 scripts/benchmark.py V1
```

The [runner](../scripts/benchmark.py) uses Mitsuba’s `scalar_rgb` for CPU benchmarking and defaults to eight threads, 8 SPP and three repeats. Use `--scene cbox --scene veach-mis` for the two common historical workloads or `--spp 64` for a separate full-budget record. Choose a fresh label because the runner preserves existing JSON records. Output images go to a temporary directory, and per-process logs go to `results/benchmark/<label>/`.

## Plot a benchmark

Install Matplotlib in the Python environment used for plotting. Run the [plot script](../scripts/plot_benchmark.py) on a saved benchmark JSON file to produce a single-page grouped wall-time and peak-memory chart. Every scene appears in JSON order, and the page grows to fit larger scene sets.

```sh
python3 scripts/plot_benchmark.py benchmarks/Lux-interiors.json -o build/Lux-interiors-barplot.pdf
```

Omit `-o` to write `<input-stem>-barplot.pdf` beside the input. Use a `.png` output path for a raster image.
