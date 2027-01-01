# Lux

An educational C++23 CPU renderer for research on emissive participating media. Lux supports surface transport and homogeneous and heterogeneous volumes in the [scene fixtures](scenes/README.md). See the [benchmark history](benchmarks/README.md). The renderer transports linear RGB radiance and writes independent R, G and B channels to a floating-point OpenEXR.

## Build and run

Use Git, CMake 3.24+, a C++23 compiler and Ninja. The parent Git index pins Embree 4, SDL3, OpenEXR, Imath, libdeflate, nlohmann/json, CLI11, Catch2, stb, miniply, tinyobjloader, pugixml and OpenVDB’s NanoVDB headers under [third_party](third_party/CMakeLists.txt). From the root of a checkout, initialize the submodules once. Configuration and compilation then work offline.

```sh
git submodule update --init --recursive
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 8
ctest --test-dir build --output-on-failure
build/lux scenes/cbox/scene.lux --interactive --schedule sample --spp 256 --output cornell.exr
```

For a debug build use a separate build directory and set `-DCMAKE_BUILD_TYPE=Debug`. To omit Catch2 and unit tests, set `-DBUILD_TESTING=OFF`. The initial build compiles the dependencies locally. Install ZLIB development headers for NanoVDB ZIP input. A standard build renders the checked-in `.nvdb` fixtures. For direct `.vdb` loading and conversion, install OpenVDB and configure with `-DLUX_WITH_OPENVDB=ON`. Set `OpenVDB_DIR` to the directory containing `OpenVDBConfig.cmake` if CMake needs help locating the installation.

Run `./setpath.sh` or `./setpath.sh build` to open a shell with the release build first on `PATH`. Use `./setpath.sh build-debug` for debug. Run `lux --help` to check the command and `exit` to return to the parent shell. To switch in the current Bash or Zsh session, use `source ./setpath.sh` or `source ./setpath.sh build-debug`.

To rename the application, edit the name in `project(Lux ...)` in [CMakeLists.txt](CMakeLists.txt) and rebuild. CMake generates [the applicationName constant](src/application.hpp.in) for the initial window title and progress updates. The executable is `lux`.

Run `build/lux --help` for all options. The default `tile` schedule completes all samples in each 16×16 tile. The `sample` schedule sweeps every pixel once per pass with a barrier between passes. Both assign the PCG stream by pixel and sample index. Each pixel accumulates in sample order using doubles. The SDL preview applies display gamma 2.2 and clips at white. Use `-i` or `--interactive` for the preview. Closing it during rendering leaves the render running. On completion the renderer saves the EXR immediately and holds the final image until you close the window or press Escape.

The output path is selected in this order, relative to the working directory unless absolute.

1. `-o file.exr` or `--output file.exr`
2. The scene's top-level `"output": "file.exr"` field
3. `render.exr`

Lux saves linear RGB EXRs with 16-bit half channels by default. Values beyond the finite half range saturate when written. Use `--float32` to store the full 32-bit film values. Rendering and film accumulation use the same precision in both modes.

| Integrator | Purpose |
|---|---|
| normal | Shading normals mapped from [-1,1] to [0,1] |
| depth | Distance along the camera ray, zero on misses |
| direct | Visible emission and one explicit light sample at the first non-delta camera hit |
| simplepath | BSDF-only random walk with no NEE or MIS. Point lights have zero probability of being hit |
| path | Default for surface scenes. BSDF and light sampling with power-heuristic MIS |
| simplevolpath | Forward-only sampling of free flights, phase functions and BSDFs |
| volpath | Default for scenes with media. Surface and volume next-event estimation with MIS |
| fnee | Track-length emission and forward next-event estimation |

Depth counts scattering events. Straight-through interfaces preserve depth and the previous scattering PDF. A light hit after the last scattering event still contributes. The scene sets maximum depth (fallback 8), overridden by `--depth`. Roulette starts after four events by default. Use `--rr-depth 66` to disable it for the 65-bounce Cornell test. The renderer still accepts `--size` for custom renders. Cornell box validations always use 1024 × 1024.

## Formatting

Use the LLVM-based [.clang-format](.clang-format) for project code. It sets four-space indentation, a 100-column limit and blank lines between definitions. Format Python validation code with Ruff. From the project root, run

```sh
clang-format -i src/*.cpp src/*.hpp tests/*.cpp tools/*.cpp
ruff format validation
```

## Reading the code

The driver selects a concrete [Integrator](src/integrators/integrator.hpp) once per render. Workers call its const virtual `radiance` method. Surface and volume transport loops are in [path.cpp](src/integrators/path.cpp) and [volpath.cpp](src/integrators/volpath.cpp), respectively. Use `--integrator simplepath` or `--integrator simplevolpath` to compare against forward sampling at the same depth.

- [Math](src/math.hpp), [sampler](src/sampler.hpp) and [camera](src/camera.hpp) implement affine transforms, local frames, sampling warps and perspective rays. Set a positive lens radius for depth of field.
- [Scene](src/scene.cpp) owns the Embree backend and interpolates vertex attributes. Direct geometry IDs index meshes. Instance IDs select a shared mesh and a placement transform. The light list has one entry per emitting triangle or sphere plus point sources and the optional environment.
- [BSDFs](src/bsdf.hpp) use outward directions. A continuous sample returns the weight f times absolute cosine divided by its solid-angle density. Discrete mirror and Fresnel branches carry the probability correction in the weight and use zero as a delta PDF marker.
- [Integrator](src/integrators/integrator.cpp) accumulates radiance along one camera path. For a light chosen uniformly from N entries, a triangle of area A at distance r has solid-angle density r²/(N A cos θ_light). The light sample and the BSDF emitter hit use complementary power weights. A delta event has no competing continuous sample. Roulette uses the maximum throughput channel clamped to [0.05, 0.95]. All three surviving channels are divided by that same probability.
- [Driver](src/main.cpp) handles options, scheduling and progressive display. [Film](src/film.hpp) accumulates [linear RGB](src/rgb.hpp) samples and writes the unmodified channel means.
- The [Catch2 suite](tests/) groups cases by subsystem. CTest discovers each case. From the project root, run `build/unittest "[scene]"` for scene, mesh, and light tests or `build/unittest "[camera]"` for camera tests.

The `[furnace]` and `[sphere-light]` tests exercise the production render loop at 64 SPP. The sphere test compares the lower half of the image with its reference and skips the ideal point light for `simplepath`.

The default `[reference-suite]` test renders Cornell Box and Bathroom at 1024 × 1024 and 64 SPP. The absolute mean signed RGB difference must be below `5e-4` for each scene. Fetch the reference EXRs with Git LFS before running the tests. Use `scripts/validate.py` for detailed comparisons across a broader selection of scenes.

## Native scenes

Lux scene files use JSON syntax and the `.lux` extension. They take an integer `"spp"` field, which defaults to 64 and can be overridden with `--spp`. Relative image output paths resolve from the working directory.

See [Cornell Box scene](scenes/cbox/scene.lux). Positions and indices are flat xyz and triangle triples. Optional normals and UVs are arrays of per-vertex tuples. Meshes accept optional scale (three components), rotateY (degrees) and translate (three components), in that order. Emission is one-sided according to triangle winding. Materials support diffuse, mirror and dielectric, with per-channel reflectance in [0,1] and dielectric eta defaulting to 1.5. Dielectrics assume an air exterior and outward geometric normals.

Put geometry and explicit lights in the top-level `scene` array. Every entry specifies its `type`.

| Type | Fields |
|---|---|
| `mesh` | `material`, inline `positions` and `indices` or a `file`, and optional `power` or `emission` |
| `sphere` | `material`, `center`, `radius`, and optional `power` or `emission` |
| `pointLight` | `position` and `power` |
| `distantLight` | `direction` toward the light and `intensity` |

The renderer and converter also read older files with top-level `meshes`, `spheres`, `points`, and `distantLights` arrays. Use one layout per file. `environment` remains a top-level setting in either layout.

For a one-sided uniform area light, `power` is total emitted flux Φ and Lux computes radiance as L = Φ / (πA). A mesh uses its total world-space triangle area and a sphere uses A = 4πr². Use either `power` or `emission` to specify an area light. For an isotropic point light, Lux computes intensity as I = Φ / (4π). Existing point lights using `intensity` retain their original intensity.

Use linear [R, G, B] triples for `reflectance`, `power`, `emission`, `environment` and `intensity`. A single number is shorthand for three equal values. Light values can exceed one. For example, the Cornell panel has `"emission": [17, 12, 4]`. Camera FOV spans the shorter image axis, with optional `flipX`, `radius` and axial `focus`. The pixel filter is box or a radius-one separable triangle.

Surface rays use Mitsuba's float32 origin displacement, `1500 * 2^-24 * (1 + max(abs(p)))`, along the geometric normal on the outgoing side, for both BSDF and light-connection rays. Volume scattering points are not displaced. The offset can skip very closely spaced surfaces; matching the reference renderer is not a guarantee of lower physical bias. The shadow-ray endpoint convention is unchanged.

A `conductor` material takes RGB `eta`, RGB `k` and an isotropic GGX `roughness` in (0, 1]. The value is the distribution parameter α. The BSDF samples visible normals and uses correlated Smith masking. Direct illumination samples the visible solid angle of each spherical emitter. See [the Veach scene](scenes/veach-mis/scene.lux).

A mesh can reference an external PLY or OBJ through `file` instead of inline positions and indices. Asset paths resolve relative to the JSON file. `matrix` is a column-major affine 4 × 4 transform. An `instances` array supplies placement matrices for a shared prototype. Masked or instanced emitters are unsupported.

Diffuse, `coateddiffuse` and `diffusetransmission` support an optional `texture` object with `file`, `uvScale`, `uvOffset`, `linear` and `scale`. The latter material also supports `transmittance` and `transmissionTexture`. A mesh can use an `alpha` texture for cutouts. The [texture implementation](src/texture.cpp) decodes color before filtering.

For a PBRT equal-area environment, set `"environment": {"file":"sky.exr","scale":15,"rotateZ":125}`. The [integrators](src/integrators/integrator.cpp) use the same luminance-weighted solid-angle density for direct illumination and BSDF escape weights. The input must be a square equal-area EXR with its data window starting at the origin.

### Homogeneous media

Define named `phases` and `media` objects in the scene. Phase types are `isotropic` and `hg`. The HG parameter `g` lies in `(-1, 1)`, and positive values favor forward scattering. A `homogeneous` medium takes `mu_t` and `albedo` as nonnegative scalars or RGB triples, with albedo bounded by one, and `phase` names its phase function. Lux computes `mu_s = mu_t * albedo`. `mu_t - mu_s` is absorption and `mu_n` is zero.

A mesh or sphere can name an `interior` medium on the side opposite its geometric normal and an `exterior` medium on the side the normal points toward. Omitting either field means vacuum on that side. Set `camera.medium` when the camera starts inside a volume. The `null` material passes the ray through an interface with unchanged direction and no scattering bounce. A dielectric changes the current medium on transmission. For absorbing glass, assign an interior homogeneous medium with `mu_t` equal to the absorption coefficient and `albedo` zero.

For homogeneous free flights, both volume integrators use an equal RGB mixture, weighting a collision by `T * mu_s` divided by its proposal density and an escape by `T` divided by its proposal probability. `volpath` samples a light at each non-delta surface or volume scattering vertex. Its shadow rays multiply the transmittance for each medium segment and Fresnel transmission for each thin dielectric. MIS compares the two directional PDFs at the last scattering vertex. See the [volume fixtures](scenes/README.md#homogeneous-volume-fixtures) for regeneration and reference rendering.

### VDB density grids

A `vdb` medium reads a named float grid with nonnegative density and zero background. The grid's transform places the density in world space. A null or dielectric mesh sets the region where the ray carries this medium. Use `grid` to select a grid name other than `density`.

```json
{
  "transmittanceEstimator": "ratioTracking",
  "media": {
    "smoke": {
      "type": "vdb",
      "file": "volumes/smoke.nvdb",
      "mu_t": 15,
      "albedo": 0.74
    }
  }
}
```

Lux multiplies the supplied `mu_t` and `mu_s` by the trilinearly interpolated density. Each eight-voxel-wide cell bounds the interpolation using all its corner voxels, including the upper faces. Free-flight sampling uses weighted delta tracking. At each candidate, the common real-event probability is the RGB mean of local extinction divided by the cell majorant. Each channel multiplies the throughput by its scattering or null coefficient divided by the majorant and by the sampled branch probability. Only real scattering consumes a path bounce. `majorantScale` defaults to 1 and can be increased to compare variance at different valid majorants.

Heterogeneous shadow segments default to `ratioTracking`. Set `transmittanceEstimator` to `trackLength` to estimate transmittance as a binary survival event per RGB channel. Homogeneous shadow segments use analytic Beer–Lambert transmittance. `volume_convert` writes the NanoVDB density grid for Lux and PBRT and can also export a Mitsuba `.vol` file for a positive axis-aligned grid. NanoVDB output uses the segmented file signature supported by older PBRT-v4 readers.

```sh
build/volume_convert cloud.vdb cloud.nvdb cloud.vol
```

### VDB temperature and emission

Add a `temperature` object to a VDB medium. Its `grid` defaults to `temperature`, its
`offset` to 0, and its `scale` and `radianceScale` to 1. Lux trilinearly interpolates
the temperature grid in its own coordinate system and computes
`kelvin = (temperature - offset) * scale`. Above 100 K, it evaluates a
Wien-peak-normalized blackbody spectrum in linear RGB. The source per unit distance
is `mu_e * blackbodyRGB(kelvin) * radianceScale`. By default, local `mu_e` equals
`mu_a = mu_t - mu_s`, matching PBRT. An optional scalar or RGB `mu_e` in the
`temperature` object overrides the coefficient before density modulation, including
for media with zero extinction.

```json
"temperature": {
  "grid": "flame_noise",
  "scale": 2250,
  "radianceScale": 62
}
```

- `simplevolpath` accumulates emission at each potential collision using the
  incoming tracking weight.
- `volpath` samples a 3D grid whose cell weights approximate integrated source
  strength and connects the sampled position to each non-delta surface or volume vertex. It pairs this with a distance sample along the BSDF
  or phase-function direction. The position proposal's PDF in solid angle and
  distance is `p_volume * distance²`. Both proposals use the same transmittance
  estimator and check that the endpoint belongs to the sampled medium.
- `fnee` follows Simon et al.'s track-length estimator and forward next-event
  direction proposal. It discards the sampled position's distance, draws a free
  flight in that direction, and integrates emission over the surviving segment
  with stratified samples. An independent survival sample splits emission between
  the line and collision estimates, giving the transmittance-weighted combination
  in Eq. 14 in expectation. Directional MIS uses the analytically integrated cell
  PDF, `sum(p_volume * (r_exit³ - r_enter³) / 3)`. Surface and environment
  lights use the ordinary NEE proposals.

See [the fire fixtures](scenes/README.md#emissive-volume-fixtures) for Blender bake
and PBRT reference commands.

## Scene conversion

The [C++ converter](tools/scene_convert.cpp) selects the direction from the filename extensions.

```sh
build/scene_convert scenes/veach-mis/scene.pbrt build/veach.lux
build/scene_convert build/veach.lux build/veach.pbrt
build/scene_convert scenes/cbox/scene.lux build/cbox.pbrt
build/scene_convert scenes/cbox/scene.lux build/cbox.xml
build/scene_convert build/cbox.xml build/from-mitsuba.lux
```

Cornell Box and Veach MIS support both conversion directions. Export covers perspective cameras, box and triangle filters, untextured diffuse and isotropic conductor materials, inline meshes with transforms baked into their vertices and normals, translated spheres and diffuse area lights. PBRT sampler and sample count are retained as metadata. Native renders use PCG and the scene sample count unless overridden on the CLI.

PBRT import also covers the [three production fixtures](scenes/README.md), including includes, PLY meshes, affine placements, named objects, image textures, additional BSDFs and rotated equal-area infinite lighting. 

The [Mitsuba converter](tools/mitsuba.cpp) handles perspective and thin-lens cameras, mesh and sphere shapes, common BSDFs, area, point and directional lights, and constant environments. Inline Lux meshes become OBJ files in a sibling `<output-stem>.meshes/` directory. Keep that directory with the XML. Existing OBJ, PLY and bitmap assets are referenced relative to the output file.

Mitsuba conversion covers a subset of both formats. The converter supports homogeneous media with isotropic and HG phases, camera media, and interior/exterior bindings. Environment-map reprojection and Lux instances are unsupported. Export of area-light `power` requires inline geometry or a sphere. Coated materials and binary alpha masks have approximate Mitsuba equivalents, and GGX masking can differ.

Generated Lux scenes use two-space indentation. Value arrays occupy one line at any nesting depth or length, and arrays containing objects are indented. To format existing scenes in place, run:

```sh
python3 tools/format_lux.py scenes/*/scene.lux
```

## Scene fixtures

Benchmarks and scene validation reports are run on request. The user manages `benchmarks/` and `results/`, including benchmark records, plots and validation reports.

The [scene inventory](scenes/README.md) lists the paired Lux, Mitsuba 3 and PBRT inputs and their 64-SPP OpenEXR outputs. Generate Mitsuba references with `scripts/render_references.py` in `metal_ad_rgb`. Volume references use Mitsuba’s `volpath` integrator. CPU benchmarks use `scalar_rgb`. Other Mitsuba render commands use Mitsuba’s configured default.

```sh
.venv/bin/python scripts/validate.py -s cbox bathroom --spp 64 --seed 123 --silence
```

The default comparison uses the scene’s Lux integrator on the left and `scenes/<name>/reference.exr` on the right. Select either side with `--left` or `--right`. Each accepts a Lux integrator name, `lux` for the scene default, `pbrt`, `mitsuba`, or `reference`. Live renders use the requested SPP. By default, `scripts/validate.py` creates a dated report directory under `results/validation/` with an HTML comparison, any live-rendered EXRs, `log.txt`, and signed linear RGB metrics in `metrics.json`. The comparison links to existing reference EXRs in their scene folders. Reserve `results/validation/` for reports from this script and keep standalone diagnostics elsewhere. Omit `--seed` to generate and record a seed. The script needs NumPy and OpenEXR in its Python environment.

```sh
.venv/bin/python scripts/validate.py -s cbox --left path --right mitsuba --spp 64 --silence
```

Use `--all` to validate every scene with the files required by the selected image sources.

Omit `--silence` to start the localhost server and open the new report. Use `--serve-report` to bring up the directory listing for `results/validation/` without rendering. The listing shows the most recently modified entries first and can also sort by name. Pass a report's relative directory to open it directly. Either command serves every report under the same root, including nested reports. The terminal prints the URL, and **Ctrl+C** stops the server. With `--silence`, validation writes the report and exits without starting a server or opening a browser. Use a subdirectory of `results/validation/` for a custom `validate.py` report you want to serve.

```sh
.venv/bin/python scripts/validate.py --serve-report
.venv/bin/python scripts/validate.py --serve-report cbox-fog-mis-64spp
```

The server decodes EXRs into linear float RGB on demand and keeps the original EXRs available through the report links. The viewer works offline. It requests extended-range output on browsers with WebGPU HDR support and uses an SDR canvas when WebGPU is unavailable. Drag the divider to compare images, press **E** for signed differences, and use **=** or **−** to adjust global exposure.
