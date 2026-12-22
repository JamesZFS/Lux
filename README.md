# VolumeRendering

An educational C++23 CPU renderer for research on emissive participating media. The current S5 milestone implements surface transport. The renderer transports linear RGB radiance and writes independent R, G and B channels to a floating-point OpenEXR.

## Build and run

Use Git, CMake 3.24+, a C++23 compiler and Ninja. The parent Git index pins Embree 4, SDL3, OpenEXR, Imath, libdeflate, nlohmann/json, CLI11 and Catch2 under [third_party](third_party/CMakeLists.txt). From the root of a checkout, initialize the submodules once. Configuration and compilation then work offline.

```sh
git submodule update --init --recursive
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 8
ctest --test-dir build --output-on-failure
build/render scenes/cbox.json --interactive --schedule sample --spp 256 --output cornell.exr
```

For a debug build use a separate build directory and set `-DCMAKE_BUILD_TYPE=Debug`. To omit Catch2 and unit tests, set `-DBUILD_TESTING=OFF`. The initial build compiles the dependencies locally.

Run `./setpath.sh` or `./setpath.sh build` to open a shell with the release build first on `PATH`. Use `./setpath.sh build-debug` for debug. Run `render --help` to check the command and `exit` to return to the parent shell. To switch in the current Bash or Zsh session, use `source ./setpath.sh` or `source ./setpath.sh build-debug`.

To rename the application, edit the name in `project(VolumeRendering ...)` in [CMakeLists.txt](CMakeLists.txt) and rebuild. CMake generates [the applicationName constant](src/application.hpp.in) for the initial window title and progress updates. The executable remains `render`.

Run `build/render --help` for all options. The default `tile` schedule completes all samples in each 16×16 tile. The `sample` schedule sweeps every pixel once per pass with a barrier between passes. Both assign the PCG stream by pixel and sample index. Each pixel accumulates in sample order using doubles. The SDL preview applies display gamma 2.2 and clips at white. Use `-i` or `--interactive` for the preview. Closing it during rendering leaves the render running. On completion the renderer saves the EXR immediately and holds the final image until you close the window or press Escape.

The output path is selected in this order, relative to the working directory unless absolute.

1. `-o file.exr` or `--output file.exr`
2. The scene's top-level `"output": "file.exr"` field
3. `render.exr`

| Integrator | Purpose |
|---|---|
| normal | Shading normals mapped from [-1,1] to [0,1] |
| depth | Distance along the camera ray, zero on misses |
| direct | Visible emission and one explicit light sample at the first non-delta camera hit |
| simplepath | BSDF-only random walk with no NEE or MIS. Point lights have zero probability of being hit |
| path | Default path tracer with next event estimation, power-heuristic MIS and Russian roulette |

Depth counts scattering events. A light hit after the last scattering event still contributes. The scene sets maximum depth (fallback 8), overridden by `--depth`. Roulette starts after four events by default. Use `--rr-depth 66` to disable it for the 65-bounce Cornell test. The renderer still accepts `--size` for custom renders. Cornell box validations always use 1024 × 1024.

## Formatting

Use the LLVM-based [.clang-format](.clang-format) for project code. It sets four-space indentation, a 100-column limit and blank lines between definitions. Format Python validation code with Ruff. From the project root, run

```sh
clang-format -i src/*.cpp src/*.hpp tests/*.cpp tools/*.cpp
ruff format validation
```

## Reading the code

The driver selects a concrete [Integrator](src/integrator.hpp) once per render. Workers call its const virtual `radiance` method. Compare the two path loops in [integrator.cpp](src/integrator.cpp) to see how explicit light sampling changes the estimator. Both call `PathState::advance` for scattering and roulette. Use `--integrator simplepath` for the baseline. The deprecated `plain` alias has been removed.

- [Math](src/math.hpp), [sampler](src/sampler.hpp) and [camera](src/camera.hpp) implement affine transforms, local frames, sampling warps and perspective rays. Set a positive lens radius for depth of field.
- [Scene](src/scene.cpp) owns the Embree backend and interpolates vertex attributes. Geometry IDs index meshes. The light list has one entry per emitting triangle or sphere plus point sources and the optional environment.
- [BSDFs](src/bsdf.hpp) use outward directions. A continuous sample returns the weight f times absolute cosine divided by its solid-angle density. Discrete mirror and Fresnel branches carry the probability correction in the weight and use zero as a delta PDF marker.
- [Integrator](src/integrator.cpp) accumulates radiance along one camera path. For a light chosen uniformly from N entries, a triangle of area A at distance r has solid-angle density r²/(N A cos θ_light). The light sample and the BSDF emitter hit use complementary power weights. A delta event has no competing continuous sample. Roulette uses the maximum throughput channel clamped to [0.05, 0.95]. All three surviving channels are divided by that same probability.
- [Driver](src/main.cpp) handles options, scheduling and progressive display. [Film](src/film.hpp) accumulates [linear RGB](src/rgb.hpp) samples and writes the unmodified channel means.
- Catch2 tests cover [math, cameras and samplers](tests/unit.cpp) and [color, BSDFs, film, geometry and lighting](tests/color.cpp). CTest discovers individual cases. Run a subset with `build/unittest "[camera]"` from the project root.

## Native scenes

See [cbox.json](scenes/cbox.json). Positions and indices are flat xyz and triangle triples. Optional normals and UVs are arrays of per-vertex tuples. Meshes accept optional scale (three components), rotateY (degrees) and translate (three components), in that order. Emission is one-sided according to triangle winding. Materials support diffuse, mirror and dielectric, with per-channel reflectance in [0,1] and dielectric eta defaulting to 1.5. Dielectrics assume an air exterior and outward geometric normals.

A scene may define a constant `environment` and an array `points` of objects with `position` and `intensity`. Use linear [R, G, B] triples for `reflectance`, `emission`, `environment` and `intensity`. A single number is shorthand for three equal values. Light values can exceed one. For example, the Cornell panel has `"emission": [17, 12, 4]`. Camera FOV spans the shorter image axis, with optional `flipX`, `radius` and axial `focus`. The pixel filter is box or a radius-one separable triangle.

A `conductor` material takes RGB `eta`, RGB `k` and an isotropic GGX `roughness` in (0, 1]. The value is the distribution parameter α. The BSDF samples visible normals and uses correlated Smith masking. Each entry in `spheres` has a `center`, `radius`, `material` and optional `emission`. Direct illumination samples the visible solid angle of each spherical emitter. See [the Veach scene](scenes/veach-mis/scene.json).

## PBRT v4 ↔ JSON

The [C++ converter](tools/scene_convert.cpp) selects the direction from the filename extensions.

```sh
build/scene_convert scenes/veach-mis/scene-v4.pbrt build/veach.json
build/scene_convert build/veach.json build/veach.pbrt
build/scene_convert scenes/cbox.json build/cbox.pbrt
```

This first subset covers the two fixtures. It supports perspective cameras with orthogonal world-to-camera matrices, RGB film, box or triangle filtering, named diffuse and isotropic conductor materials, inline indexed triangle meshes, translated spheres and diffuse area lights. PBRT sampler and sample count are retained as metadata for export. The renderer uses PCG and its own `--spp` setting. PBRT import changes the output extension to `.exr`. External meshes, includes, instancing, general transforms, textures, point and environment lights, mirrors and dielectrics are outside the converter's current scope.

## Reproduce the integrator checks

Install PBRT v4 and tev on PATH. From the project root:

```sh
python3 -m venv .venv
.venv/bin/python -m pip install -r validation/requirements.txt
.venv/bin/python validation/direct.py
.venv/bin/python validation/plain.py
.venv/bin/python validation/pbrt.py
.venv/bin/python validation/schedule.py
.venv/bin/python validation/direct.py --matched-rgb
.venv/bin/python validation/pbrt.py --matched-rgb
```

All Cornell validation scripts use the shared resolution in [reference.py](validation/reference.py) and check that images contain 1024 × 1024 RGB pixels. Each integrator comparison renders both inputs and opens tev with `-n -m E -t PN -e 5`. Use the second image as the reference if tev has not selected it automatically. Pass `--no-tev` for batch runs. Outputs under `results/<case>/` include both EXRs, metrics.json and a preview with target, reference and mean signed channel difference from left to right. The file `channels.png` shows the red, green and blue signed errors separately. Green means target brighter and red means darker. Run with different `--seed` values to check persistence of patterns. Each run replaces that case's previous outputs.

The fixture uses the revised [Cornell box](scenes/cornell-box.pbrt) camera transform, 19.5° FOV, triangle filter, eight meshes and 65-bounce limit. The direct comparison limits PBRT to one bounce. The default PBRT comparisons preserve the original RGB materials and light. PBRT v4 reconstructs spectra from these inputs, whereas this renderer multiplies RGB components independently. The difference is visible around colored walls and especially in the blue channel.

To isolate the sampling algorithms, `--matched-rgb` performs three separate PBRT runs. Each uses one primary’s reflectances as flat spectra and that channel’s emission as the area light scale. The [validation code](validation/compare.py) recovers each flat spectrum's amplitude from its linear Y and combines the three independent measurements into RGB. The resulting reference retains color bleeding in all channels. Both comparison modes report per-channel errors without fitting exposure.

For a shorter full-resolution run, use `--spp 512 --reference-spp 512` with `plain.py` or `--spp 128 --reference-spp 64` with the PBRT comparisons. The simple path baseline requires more than 256 samples per pixel.

These single-seed checks can detect discrepancies but cannot prove unbiasedness. Variance changes across the image, especially at the panel edges and in shadows. Inspect for coherent regions of one sign, and compare the block means and global error against noise across seeds. The reported standard error assumes independent pixel errors. The schedule check compares all pixels exactly with one versus four threads.

## Veach MIS

The [original PBRT scene](scenes/veach-mis/scene-v4.pbrt) comes from [Benedikt Bitterli’s Rendering Resources](https://benedikt-bitterli.me/resources/), with the [CC0 notice](scenes/veach-mis/LICENSE.txt) from the distribution. The validation imports the scene and renders path, simplepath and PBRT at 1280 × 720, at both 64 and 512 spp.

```sh
.venv/bin/python validation/veach_mis.py
```

Use `--no-tev` for batch runs or `--reuse` to analyze the existing six EXRs. See `results/veach_mis/` for the comparison sheet, pairwise signed maps and linear RGB metrics. The lower two thirds exclude the directly visible light sources. PBRT is a finite-sample spectral comparison. The error includes differences in color representation, noise and sampling sequences.

## Next stages

The [implementation roadmap](ROADMAP.md) tracks S6 production scene support, V1–V5 participating media, emissive volume sampling research and optional advanced studies.
