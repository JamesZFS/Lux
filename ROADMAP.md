# Implementation roadmap

**Current milestone — V1–V2 implements homogeneous volume transport with next-event estimation and MIS.** Lux traces RGB paths through homogeneous media and verifies them against Mitsuba on the volume fixtures and Modern Hall. The research goal is to sample emissive volumes efficiently, both along a ray and from a scattering vertex.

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
| S3 · Scene and visibility | Native JSON scenes, Embree triangles and spheres, geometric and shading normals, normal and depth integrators | [Scene](src/scene.cpp), [integrators](src/integrators/integrator.cpp) |
| S4 · Surface scattering and direct light | Diffuse, mirror, dielectric and GGX conductor BSDFs, area lights, point lights, constant environment and direct lighting | [BSDFs](src/bsdf.hpp), [direct lighting](src/integrators/integrator.cpp) |
| S5 · Path tracing | BSDF-only `simplepath`, `path` with next-event estimation (NEE), multiple importance sampling (MIS) and Russian roulette | [Integrator interface](src/integrators/integrator.hpp), [path loops](src/integrators/path.cpp) |

The [render driver](src/main.cpp) supports tile and sample schedules, an interactive preview that holds the final image, and output selection through the CLI or scene JSON. See the [README](README.md) for build and usage instructions.

## S6 · Production scenes and conversion

The [scene inventory](scenes/README.md) documents Contemporary Bathroom, Country Kitchen and San Miguel courtyard. All three render with the surface path tracer. 

- [x] Support bidirectional [PBRT v4 ↔ JSON conversion](tools/scene_convert.cpp) for Cornell Box and Veach MIS.
- [x] Add external PLY and OBJ meshes, affine transforms, shared Embree instances, UV textures and alpha masks.
- [x] Add coated diffuse and diffuse transmission BSDFs, plus equal-area environment maps with matching MIS densities.
- [x] Import the three PBRT v4 fixtures and report material and filtering approximations.
- [x] Import the Mitsuba 3 XML version of Contemporary Bathroom using the [C++ importer](tools/mitsuba.cpp).
- [x] Compare production renderings with PBRT and record [S5 and S6 wall time and peak RSS](benchmarks/README.md).

## V1–V5 · Participating media

The table lists planned transport features and suggested ways to check them.

| Stage | Implementation | Suggested checks |
| --- | --- | --- |
| V1 · Homogeneous transport | Introduce `Medium`, homogeneous coefficients, medium boundaries, analytic transmittance and exponential free flights. Define how RGB channel selection affects event and escape weights. | Recover the surface renderer in vacuum. Check attenuation and escape probabilities against analytic values. |
| V2 · Volumetric path tracing | Add isotropic and Henyey–Greenstein phase functions, a forward-only `simplevolpath` reference, and `volpath` with NEE and MIS at volume and surface vertices. | Verify phase sampling and direction conventions. Compare Cornell Box Fog, Cloud Balls and Bunny against Mitsuba. |
| V3 · Heterogeneous grid media | Add NanoVDB density lookup, OpenVDB import, cell majorants and weighted delta tracking. Use ratio tracking by default and provide binary track-length transmittance. | Test an analytic linear density ramp across cells and compare Cornell Box Smoke and Disney Cloud against Mitsuba. |
| V4 · Procedural media and transmittance experiments | Add procedural density fields and establish conservative majorants. Extend the transmittance comparisons. | Compare expected transmittance, variance and density evaluations across optical depths and majorants. |
| V5 · Emissive media | Define RGB emission per unit length independently of extinction. Implement a reference line integral estimator and explicit sampling of emissive volume points from scattering vertices. | Check directly visible and scattered emission separately. Include emission where extinction vanishes. Account for overlapping sampling strategies without double counting. |

V3 is implemented and validated on the [heterogeneous volume fixtures](scenes/README.md#heterogeneous-volume-fixtures). The next stage starts with procedural density fields.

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

Run renderer benchmarks and scene validation reports only when requested. The user manages the records in `benchmarks/` and `results/`. Reserve `results/validation/` for reports generated by `scripts/validate.py` and keep independent experiments elsewhere.

Use Catch2 for fundamental classes and sampling primitives. Generate Mitsuba 3 reference images in `metal_ad_rgb` with `scripts/render_references.py`. Use `scalar_rgb` for CPU benchmarks. Leave the variant unspecified in other Mitsuba render commands. Default to 64 SPP and keep Cornell Box fixtures at 1024 × 1024. The [scene inventory](scenes/README.md) lists the paired inputs, outputs and material differences. The validation suite will be rebuilt separately.

Inspect signed differences when evaluating estimators. Look for persistent regions of one sign across independent seeds and check channel and regional means alongside the images. Keep viewer launches opt-in. 
