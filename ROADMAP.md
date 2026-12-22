# Implementation roadmap

**Current milestone — S5 complete, S6 partially implemented.** The renderer can trace RGB surface paths and compare them with PBRT v4. Participating media are the next major transport feature. The research goal is to sample emissive volumes efficiently, both along a ray and from a scattering vertex.

## Design principles

- Keep the C++23 CPU implementation readable enough to follow an estimator from its equation to the sampling code. Document the integration measure, PDF and weight wherever they change.
- Use steady-state, unpolarized linear RGB transport. Both directions at a scattering vertex point away from it. Write absorption, scattering and extinction as μₐ, μₛ and μₜ, with μₜ = μₐ + μₛ.
- Use polymorphic integrators, BSDFs, media and phase functions. Keep cameras and random samplers as classes. Select distance sampling through render settings and route transmittance estimates to functions with a shared signature.
- Implement rendering mathematics locally. Use established libraries for infrastructure such as ray intersections, file formats and argument parsing. Pin dependencies as Git submodules under [third_party](third_party/).
- Establish correctness against a simple reference before optimizing. Preserve reproducible sampling across schedules and thread counts.

## S1–S5 · Surface renderer complete

| Stage | Implemented capabilities | Entry points |
| --- | --- | --- |
| S1 · Foundations | Vector math, transforms, frames, RGB, PCG sampling and Catch2 tests | [Math](src/math.hpp), [sampler](src/sampler.hpp), [tests](tests/) |
| S2 · Image formation | Perspective and thin-lens cameras, film, reconstruction filters and floating-point OpenEXR output | [Camera](src/camera.hpp), [film](src/film.hpp) |
| S3 · Scene and visibility | Native JSON scenes, Embree triangles and spheres, geometric and shading normals, normal and depth integrators | [Scene](src/scene.cpp), [integrators](src/integrator.cpp) |
| S4 · Surface scattering and direct light | Diffuse, mirror, dielectric and GGX conductor BSDFs, area lights, point lights, constant environment and direct lighting | [BSDFs](src/bsdf.hpp), [direct lighting](src/integrator.cpp) |
| S5 · Path tracing | BSDF-only `simplepath`, `path` with next-event estimation (NEE), multiple importance sampling (MIS) and Russian roulette | [Integrator interface](src/integrator.hpp), [path loops](src/integrator.cpp) |

The [render driver](src/main.cpp) supports tile and sample schedules, an interactive preview that holds the final image, and output selection through the CLI or scene JSON. See the [README](README.md) for build and usage instructions.

## S6 · Production scenes and conversion

Support enough surface detail to use **San Miguel** and **Kitchen** as realistic environments for volume experiments. Track the features required by each fixture so that missing assets or material approximations are visible.

- [x] Implement the bidirectional C++ [PBRT v4 ↔ JSON converter](tools/scene_convert.cpp) for Cornell Box and Veach MIS. See [supported features](README.md#pbrt-v4--json).
- [ ] Inventory both target scenes. Record their geometry, material, lighting and file dependencies and identify unsupported directives.
- [ ] Add external mesh loading, transforms, instancing, texture lookup and the required material parameters.
- [ ] Add environment maps with importance sampling and matching solid-angle PDFs for MIS.
- [ ] Extend PBRT conversion to cover the fixtures. Report unsupported features explicitly.
- [ ] Add an offline C++ Mitsuba XML → JSON converter using the same native scene representation.

**Completion check.** Render both production scenes, compare camera framing, visibility, materials and illumination with references, and document remaining approximations. Retain the small fixtures for regression checks.

## V1–V5 · Participating media

The following breakdown is proposed. Decide the detailed validation scenes and tolerances as each stage begins.

| Stage | Implementation | What to establish before moving on |
| --- | --- | --- |
| V1 · Homogeneous transport | Introduce `Medium`, homogeneous coefficients, medium boundaries, analytic transmittance and exponential free flights. Define how RGB channel selection affects event and escape weights. | Recover the surface renderer in vacuum. Check attenuation and escape probabilities against analytic values. |
| V2 · Volumetric path tracing | Add isotropic and Henyey–Greenstein phase functions, multiple scattering, NEE and transmittance along shadow rays. Keep a simple random walk as a reference. | Verify phase sampling and direction conventions. Compare direct and indirect transport with the reference where both have support. |
| V3 · Heterogeneous free flights | Add procedural and grid media, conservative extinction majorants and delta tracking. Keep null collisions separate from physical scattering events. | Check the constant-density limit and diagnose invalid majorants. Verify that changing a valid majorant preserves the mean. |
| V4 · Transmittance estimators | Introduce a common transmittance function with analytic, binary tracking and ratio tracking implementations. Use it for heterogeneous shadow rays. | Compare expected transmittance, variance and density evaluations across optical depths and majorants. |
| V5 · Emissive media | Define RGB emission per unit length independently of extinction. Implement a reference line integral estimator and explicit sampling of emissive volume points from scattering vertices. | Check directly visible and scattered emission separately. Include emission where extinction vanishes. Account for overlapping sampling strategies without double counting. |

## Research · Efficient emissive volume sampling

Once V5 provides reproducible baselines, investigate two related questions.

1. **Along a ray**, how should distance samples account for both spatially concentrated emission and attenuation toward the camera or previous vertex?
2. **From a scattering vertex**, how should a sampler choose an emitting region given its radiance, distance, angular scattering response and intervening medium?

Compare new estimators against the V5 baselines at equal sample counts and equal time. Vary emission sparsity, optical depth and the correlation between emission and extinction. Report signed error across seeds, variance, render time, preprocessing cost and memory. Include density and emission lookup counts to explain performance differences.

### Optional advanced studies

These are independent study topics, with no dependency on completing them before emissive sampling research.

- R1 · Equiangular and joint distance–direction sampling
- R2 · Weighted and decomposition tracking
- R3 · Residual and next-flight estimators
- R4 · Series and jackknife transmittance estimators
- R5 · Null-scattering MIS

GPU execution and spectral transport remain longer-term possibilities outside the current RGB CPU roadmap.

## Validation practice

Use Catch2 for fundamental classes and sampling primitives. Keep a Python script for each integrator experiment that generates the target and reference images and opens them in tev. The [validation instructions](README.md#reproduce-the-integrator-checks) cover commands and outputs.

| Fixture | Reproducible checks |
| --- | --- |
| Cornell Box, always 1024 × 1024 | [Direct vs. PBRT](validation/direct.py), [path vs. simplepath](validation/plain.py) with more than 256 SPP for the baseline, [path vs. PBRT](validation/pbrt.py), [schedule and thread reproducibility](validation/schedule.py) |
| Veach MIS, 1280 × 720 | [Path, simplepath and PBRT](validation/veach_mis.py) at 64 and 512 SPP |

Inspect signed differences using `tev -n -m E -t PN -e 5 render.exr reference.exr`. Look for persistent regions of one sign across independent seeds. Check channel and regional means alongside the images. A single noise pattern cannot establish unbiasedness.

**Open validation question.** The 512 SPP Veach comparison showed about a 1% difference in mean red between `path` and PBRT. Repeat across seeds and isolate RGB versus spectral transport before attributing the difference to sampling. Cornell Box already has a channel-matched PBRT comparison for this purpose.
