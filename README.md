# Lux

An educational C++23 CPU renderer for research on emissive participating media. S6 supports surface transport in [production scenes](scenes/README.md). See the [benchmark history](benchmarks/README.md) and [development history](HISTORY.md). The renderer transports linear RGB radiance and writes independent R, G and B channels to a floating-point OpenEXR.

## Build and run

Use Git, CMake 3.24+, a C++23 compiler and Ninja. The parent Git index pins Embree 4, SDL3, OpenEXR, Imath, libdeflate, nlohmann/json, CLI11, Catch2, stb, miniply, tinyobjloader and pugixml under [third_party](third_party/CMakeLists.txt). From the root of a checkout, initialize the submodules once. Configuration and compilation then work offline.

```sh
git submodule update --init --recursive
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 8
ctest --test-dir build --output-on-failure
build/lux scenes/cbox/scene.lux --interactive --schedule sample --spp 256 --output cornell.exr
```

For a debug build use a separate build directory and set `-DCMAKE_BUILD_TYPE=Debug`. To omit Catch2 and unit tests, set `-DBUILD_TESTING=OFF`. The initial build compiles the dependencies locally.

Run `./setpath.sh` or `./setpath.sh build` to open a shell with the release build first on `PATH`. Use `./setpath.sh build-debug` for debug. Run `lux --help` to check the command and `exit` to return to the parent shell. To switch in the current Bash or Zsh session, use `source ./setpath.sh` or `source ./setpath.sh build-debug`.

To rename the application, edit the name in `project(Lux ...)` in [CMakeLists.txt](CMakeLists.txt) and rebuild. CMake generates [the applicationName constant](src/application.hpp.in) for the initial window title and progress updates. The executable is `lux`.

Run `build/lux --help` for all options. The default `tile` schedule completes all samples in each 16×16 tile. The `sample` schedule sweeps every pixel once per pass with a barrier between passes. Both assign the PCG stream by pixel and sample index. Each pixel accumulates in sample order using doubles. The SDL preview applies display gamma 2.2 and clips at white. Use `-i` or `--interactive` for the preview. Closing it during rendering leaves the render running. On completion the renderer saves the EXR immediately and holds the final image until you close the window or press Escape.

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
- [Scene](src/scene.cpp) owns the Embree backend and interpolates vertex attributes. Direct geometry IDs index meshes. Instance IDs select a shared mesh and a placement transform. The light list has one entry per emitting triangle or sphere plus point sources and the optional environment.
- [BSDFs](src/bsdf.hpp) use outward directions. A continuous sample returns the weight f times absolute cosine divided by its solid-angle density. Discrete mirror and Fresnel branches carry the probability correction in the weight and use zero as a delta PDF marker.
- [Integrator](src/integrator.cpp) accumulates radiance along one camera path. For a light chosen uniformly from N entries, a triangle of area A at distance r has solid-angle density r²/(N A cos θ_light). The light sample and the BSDF emitter hit use complementary power weights. A delta event has no competing continuous sample. Roulette uses the maximum throughput channel clamped to [0.05, 0.95]. All three surviving channels are divided by that same probability.
- [Driver](src/main.cpp) handles options, scheduling and progressive display. [Film](src/film.hpp) accumulates [linear RGB](src/rgb.hpp) samples and writes the unmodified channel means.
- Catch2 tests cover [math, cameras and samplers](tests/unit.cpp) and [color, BSDFs, film, geometry and lighting](tests/color.cpp). CTest discovers individual cases. Run a subset with `build/unittest "[camera]"` from the project root.

## Native scenes

Lux scene files use JSON syntax and the `.lux` extension. They take an integer `"spp"` field, which defaults to 64 and can be overridden with `--spp`. Relative image output paths resolve from the working directory.

See [Cornell Box scene](scenes/cbox/scene.lux). Positions and indices are flat xyz and triangle triples. Optional normals and UVs are arrays of per-vertex tuples. Meshes accept optional scale (three components), rotateY (degrees) and translate (three components), in that order. Emission is one-sided according to triangle winding. Materials support diffuse, mirror and dielectric, with per-channel reflectance in [0,1] and dielectric eta defaulting to 1.5. Dielectrics assume an air exterior and outward geometric normals.

A scene may define a constant `environment` and an array `points` of objects with `position` and `intensity`. Use linear [R, G, B] triples for `reflectance`, `emission`, `environment` and `intensity`. A single number is shorthand for three equal values. Light values can exceed one. For example, the Cornell panel has `"emission": [17, 12, 4]`. Camera FOV spans the shorter image axis, with optional `flipX`, `radius` and axial `focus`. The pixel filter is box or a radius-one separable triangle.

A `conductor` material takes RGB `eta`, RGB `k` and an isotropic GGX `roughness` in (0, 1]. The value is the distribution parameter α. The BSDF samples visible normals and uses correlated Smith masking. Each entry in `spheres` has a `center`, `radius`, `material` and optional `emission`. Direct illumination samples the visible solid angle of each spherical emitter. See [the Veach scene](scenes/veach-mis/scene.lux).

A mesh can reference an external PLY or OBJ through `file` instead of inline positions and indices. Asset paths resolve relative to the JSON file. `matrix` is a column-major affine 4 × 4 transform. An `instances` array supplies placement matrices for a shared prototype. Masked or instanced emitters are unsupported.

Diffuse, `coateddiffuse` and `diffusetransmission` support an optional `texture` object with `file`, `uvScale`, `uvOffset`, `linear` and `scale`. The latter material also supports `transmittance` and `transmissionTexture`. A mesh can use an `alpha` texture for cutouts. The [texture implementation](src/texture.cpp) decodes color before filtering.

For a PBRT equal-area environment, set `"environment": {"file":"sky.exr","scale":15,"rotateZ":125}`. The [integrators](src/integrator.cpp) use the same luminance-weighted solid-angle density for direct illumination and BSDF escape weights. The input must be a square equal-area EXR with its data window starting at the origin.

## Scene conversion

The [C++ converter](tools/scene_convert.cpp) selects the direction from the filename extensions.

```sh
build/scene_convert scenes/veach-mis/scene.pbrt build/veach.lux
build/scene_convert build/veach.lux build/veach.pbrt
build/scene_convert scenes/cbox/scene.lux build/cbox.pbrt
```

Cornell Box and Veach MIS support both conversion directions. Export covers perspective cameras, box and triangle filters, untextured diffuse and isotropic conductor materials, inline meshes, translated spheres and diffuse area lights. PBRT sampler and sample count are retained as metadata. Native renders use PCG and the scene sample count unless overridden on the CLI.

PBRT import also covers the [three production fixtures](scenes/README.md), including includes, PLY meshes, affine placements, named objects, image textures, additional BSDFs and rotated equal-area infinite lighting. The [Mitsuba importer](tools/mitsuba.cpp) converts a subset of Mitsuba 3 XML to JSON. See [known approximations](HISTORY.md) before comparing references.

## Scene fixtures

The [scene inventory](scenes/README.md) lists the paired Lux, Mitsuba 3 and PBRT inputs and their 64-SPP OpenEXR outputs. Mitsuba `scalar_rgb` is the reference for validation.

```sh
.venv/bin/python scripts/validate.py -s cbox bathroom --spp 64 --seed 123 --silence
```

The script rebuilds Lux, renders the requested scenes, and compares each render with the existing `scenes/<name>/reference.exr` without launching a reference renderer. It writes an offline HTML report with the Lux EXRs, links to the reference EXRs, a render log, and linear RGB metrics under `results/validation/`. Omit `--seed` to generate and record a seed, and omit `--silence` to open the report automatically. The script needs NumPy and OpenEXR in its Python environment.

The report preserves the float image data. It requests extended-range output on browsers with WebGPU HDR support and uses an SDR canvas when WebGPU is unavailable. Drag the divider to compare images, press **E** for signed differences, and use **=** or **−** to adjust global exposure.
