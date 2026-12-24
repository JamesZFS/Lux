# Scene fixtures

Each scene folder holds `scene.lux`, `scene.pbrt` and `scene.xml`. Lux inputs use JSON syntax. All three inputs specify 64 samples per pixel and use the same film size within a fixture. Mitsuba 3 in `scalar_rgb` is the reference for future validation.

| Folder | Scene | Film |
| --- | --- | --- |
| `cbox` | Project Cornell Box | 1024 × 1024 |
| `cbox-glass` | Project Cornell Box with mirror and glass spheres | 1024 × 1024 |
| `veach-mis` | Veach MIS | 1280 × 720 |
| `material-test-ball` | Material Test Ball | 1280 × 720 |
| `bathroom` | Contemporary Bathroom | 1024 × 1024 |
| `kitchen` | Country Kitchen | 1280 × 720 |
| `classroom` | Japanese Classroom | 1280 × 720 |
| `hall` | Modern Hall | 1024 × 1024 |

The Cornell Box XML files were converted from the project's Lux geometry. The glass scene's PBRT file was exported by the C++ converter. The other fixtures use the [PBRT and Mitsuba exports from Benedikt Bitterli](https://benedikt-bitterli.me/resources/), with source and license notices in the scene directories. The two exports share the local `models/` and `textures/` directories. Distinct assets with the same filename have separate names.

## Render a fixture

With a Release build in `build-lux/`, run from a scene directory such as `scenes/cbox/`.

```sh
../../build-lux/lux scene.lux
pbrt scene.pbrt
mitsuba -m scalar_rgb -o MitsubaRender.exr scene.xml
```

The Lux and PBRT scenes name `LuxRender.exr` and `PbrtRender.exr` directly. Mitsuba's XML sets the film format to OpenEXR, and its CLI selects the output filename with `-o`. OpenEXR outputs are generated locally and ignored by Git.

## Import differences

- Veach MIS uses GGX in all three renderers with alpha values 0.01, 0.05, 0.10 and 0.25. The Mitsuba scene removes the upstream specular multiplier of 0.3. We compared the square and square-root mappings and swept nearby alpha values before retaining the shared settings. Lux uses separable Smith masking on these four plates to match Mitsuba. PBRT keeps correlated masking. Mitsuba's maximum depth is four edges, matching Lux's three scattering events, and its EXR uses float32 components.

- The Material Test Ball archive contains legacy Mitsuba XML. Its Mitsuba 3 version uses a rough plastic approximation for the older absorbing coating, an independent sampler and HDR film. Lux uses the PBRT material setup and a bitmap approximation to the floor checkerboard.
- The Lux imports of Japanese Classroom and Material Test Ball use reoriented OpenEXR copies of the PBRT equal-area environment maps. Classroom also imports the distant light. The PBRT classroom uses current-v4 attribute scope syntax for the original transform blocks.
- Lux triangulates Modern Hall's disk emitters and uses surface-only glass in place of its absorbing interior medium. The source PBRT and Mitsuba scenes retain their media settings.
- Lux inherits the converter's existing approximations for some coatings, rough glass, metal spectra, displacement and texture filtering. The rendered fixtures preserve those differences for later validation.
