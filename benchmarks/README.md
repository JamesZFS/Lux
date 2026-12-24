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

## Method and limitations

- CPU path tracing at 8 SPP with eight requested rendering threads. Each pair runs serially, alternating which executable runs first. No explicit warm-up or cache flush. Background system activity can affect timings.
- [Measurement code](../validation/process_metrics.py) times process launch through exit, including scene parsing, geometry and acceleration structure builds, transport, EXR output and shutdown. Offline scene conversion, Python analysis and display are excluded. Peak RSS comes from each child's wait4 result in bytes on macOS and KiB on Linux, converted to MiB. This includes shared resident pages and differs from a heap allocation count.
- Native uses RGB, PCG, Embree and tile scheduling. PBRT v4 uses spectral transport and its own sampler, light selection, acceleration and output pipeline. Both use the same camera and nominal sample budget. San Miguel uses the full film, box filtering and surface path tracing in both. The [development history](../HISTORY.md) describes remaining model differences.
- These results compare cost at fixed SPP. They do not measure time to equal image error. Keep high-SPP correctness checks separate from the benchmark.

## Repeat at each milestone

Build Release and install the [scene assets](../scenes/README.md) once. Run the following on an otherwise idle machine, replacing the stage names with the new and previous milestone.

```sh
cmake --build build --parallel 8
.venv/bin/python validation/benchmark.py V1 --previous S6 --production
```

The [runner](../validation/benchmark.py) refuses to overwrite a saved stage. Use a fresh label for a repeat. Preserve the JSON and append medians, percentage changes from the preceding stage and S5, and any build, host or settings changes here. Keep the two original scenes when adding new workloads. Omit `--production` for a quick two-scene check.
