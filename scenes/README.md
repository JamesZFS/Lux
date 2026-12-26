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

With a Release build in `build/`, run from a scene directory such as `scenes/cbox/`.

```sh
../../build/lux scene.lux
pbrt scene.pbrt
mitsuba -m scalar_rgb -o MitsubaRender.exr scene.xml
```

The Lux and PBRT scenes name `LuxRender.exr` and `PbrtRender.exr` directly. Mitsuba's XML sets the film format to OpenEXR, and its CLI selects the output filename with `-o`. OpenEXR outputs are generated locally and ignored by Git.

## Import differences

- Veach MIS uses GGX in all three renderers with alpha values 0.01, 0.05, 0.10 and 0.25. The Mitsuba scene removes the upstream specular multiplier of 0.3. We compared the square and square-root mappings and swept nearby alpha values before retaining the shared settings. Lux uses separable Smith masking on these four plates to match Mitsuba. PBRT keeps correlated masking. Mitsuba's maximum depth is four edges, matching Lux's three scattering events, and its EXR uses float32 components.

- The Material Test Ball archive contains legacy Mitsuba XML. Its Mitsuba 3 version uses a rough plastic approximation for the older absorbing coating, an independent sampler and HDR film. Lux uses the PBRT material setup and a bitmap approximation to the floor checkerboard.
- The Lux imports of Japanese Classroom and Material Test Ball use reoriented OpenEXR copies of the PBRT equal-area environment maps. Classroom uses the same skydome in Mitsuba after reprojection to latitude–longitude and matches Lux's directional light. The PBRT classroom uses current-v4 attribute scope syntax for the original transform blocks.
- Modern Hall, Contemporary Bathroom and Japanese Classroom use matched Lux inputs generated from the Mitsuba XML, including the original OBJ assets, textures and material coefficients. Lux tessellates Hall's disk emitters and applies Beer–Lambert attenuation through its absorbing glass. Bathroom uses thin dielectric bulbs and stochastic partial opacity. Their PBRT files retain the independent upstream export.
- Country Kitchen uses the Mitsuba geometry and materials as a shared reference. The translucent blind uses one fabric surface from the front faces of `Mesh110.obj`. Both renderers use Lambertian reflection and transmission on this surface. The two faces of the original fabric shell were close enough that Mitsuba's ray offset skipped one face while Lux intersected both.
- Lux inherits the converter's existing approximations for some coatings, rough glass, metal spectra, displacement and texture filtering. The rendered fixtures preserve those differences for later validation.

## Regenerate the matched interiors

Use the Python interpreter that provides the Mitsuba 3 bindings.

```sh
python scripts/sync_mitsuba_interiors.py scenes/hall scenes/bathroom scenes/classroom scenes/kitchen
```

The script generates Lux scene descriptions from the reference XML. For plastic it tabulates the directional transmission of the dielectric coat through pointwise Mitsuba BSDF queries. Lux evaluates and samples the BSDF in C++. The script does not read rendered images or adjust scene exposure.

Classroom's refreshed Lux and Mitsuba EXRs were rendered at 128 SPP with seed 11 during the material alignment check. The scene inputs keep their default of 64 SPP. The synchronization uses the existing Lux skydome for the paired Mitsuba latitude–longitude map and preserves the directional light.
