# Scene fixtures

Cross-renderer fixture folders hold `scene.lux`, `scene.pbrt` and `scene.xml`. Lux inputs use JSON syntax. All three inputs specify 64 samples per pixel and use the same film size within a fixture. The reference script uses Mitsuba 3 in `metal_ad_rgb`. For requested scene validation, `scripts/validate.py` uses saved reference EXRs and writes reports under `results/validation/` by default. This directory is reserved for that script’s reports, which the user manages.

| Folder | Scene | Film |
| --- | --- | --- |
| `cbox` | Project Cornell Box | 1024 × 1024 |
| `cbox-glass` | Project Cornell Box with mirror and glass spheres | 1024 × 1024 |
| `veach-mis` | Veach MIS | 1280 × 720 |
| `veach-mis-fog` | Veach MIS in a purely absorbing medium | 1280 × 720 |
| `material-test-ball` | Material Test Ball | 1280 × 720 |
| `bathroom` | Contemporary Bathroom | 1024 × 1024 |
| `kitchen` | Country Kitchen | 1280 × 720 |
| `classroom` | Japanese Classroom | 1280 × 720 |
| `hall` | Modern Hall | 1024 × 1024 |
| `cbox-fog` | Cornell Box with homogeneous fog | 1024 × 1024 |
| `cloud-balls` | Nonoverlapping spherical clouds under a gradient sky | 1280 × 720 |
| `cloud-concentric` | Concentric spherical cloud, Lux only | 1280 × 720 |
| `bunny` | Stanford bunny with a glass boundary and jade medium | 1280 × 720 |
| `cbox-smoke` | Cornell Box with simulated gray smoke above a stone fire pit | 1024 × 1024 |
| `disney-clouds` | Disney cloud under a blue sky with directional sunlight | 1280 × 720 |

The Cornell Box XML files were converted from the project's Lux geometry. The glass scene's PBRT file was exported by the C++ converter. The third-party surface fixtures use the [PBRT and Mitsuba exports from Benedikt Bitterli](https://benedikt-bitterli.me/resources/), with source and license notices in the scene directories. The two exports share the local `models/` and `textures/` directories. Distinct assets with the same filename have separate names.

## Render a fixture

With a Release build in `build/`, run from a scene directory such as `scenes/cbox/`.

```sh
../../build/lux scene.lux
pbrt scene.pbrt
mitsuba -o MitsubaRender.exr scene.xml
```

The Lux and PBRT scenes name `LuxRender.exr` and `PbrtRender.exr` directly. Mitsuba's XML sets the film format to OpenEXR, and its CLI selects the output filename with `-o`. OpenEXR outputs are generated locally and ignored by Git.

## Import differences

- Veach MIS uses GGX in all three renderers with alpha values 0.01, 0.05, 0.10 and 0.25. The Mitsuba scene removes the upstream specular multiplier of 0.3. We compared the square and square-root mappings and swept nearby alpha values before retaining the shared settings. Lux uses separable Smith masking on these four plates to match Mitsuba. PBRT keeps correlated masking. Mitsuba's maximum depth is four edges, matching Lux's three scattering events, and its EXR uses float32 components.

- The Material Test Ball archive contains legacy Mitsuba XML. Its Mitsuba 3 version uses a rough plastic approximation for the older absorbing coating, an independent sampler and HDR film. Lux uses the PBRT material setup and a bitmap approximation to the floor checkerboard.
- The Lux imports of Japanese Classroom and Material Test Ball use reoriented OpenEXR copies of the PBRT equal-area environment maps. Classroom uses the same skydome in Mitsuba after reprojection to latitude–longitude and matches Lux's directional light. The PBRT classroom uses current-v4 attribute scope syntax for the original transform blocks.
- Modern Hall, Contemporary Bathroom and Japanese Classroom use matched Lux inputs generated from the Mitsuba XML, including the original OBJ assets, textures and material coefficients. Lux tessellates Hall's disk emitters and imports its absorbing glass as a homogeneous interior medium with zero albedo. Bathroom uses thin dielectric bulbs and stochastic partial opacity. Lux uses Mitsuba’s scale-aware surface-origin offset globally, which improves reference agreement in Bathroom without retuning its scene materials or exposure. Their PBRT files retain the independent upstream export.
- Country Kitchen uses the Mitsuba geometry and materials as a shared reference. The translucent blind uses one fabric surface from the front faces of `Mesh110.obj`. Both renderers use Lambertian reflection and transmission on this surface. The two faces of the original fabric shell were close enough that Mitsuba's ray offset skipped one face while Lux intersected both.
- Lux inherits the converter's existing approximations for some coatings, rough glass, metal spectra, displacement and texture filtering. The rendered fixtures preserve those differences for later validation.

## Regenerate the matched interiors

Use the Python interpreter that provides the Mitsuba 3 bindings. The Python API needs an active variant for BSDF queries. Set `MITSUBA_VARIANT` to your chosen RGB variant before running the helper.

```sh
python -m scripts.sync_mitsuba_interior_scenes scenes/hall scenes/bathroom scenes/classroom scenes/kitchen
```

The script generates Lux scene descriptions from the reference XML. For plastic it tabulates the directional transmission of the dielectric coat through pointwise Mitsuba BSDF queries. Lux evaluates and samples the BSDF in C++. The script does not read rendered images or adjust scene exposure.

Classroom's refreshed Lux and Mitsuba EXRs were rendered at 128 SPP with seed 11 during the material alignment check. The scene inputs keep their default of 64 SPP. The synchronization uses the existing Lux skydome for the paired Mitsuba latitude–longitude map and preserves the directional light.

## Homogeneous volume fixtures

The [Cloud Balls generator](cloud-balls/generate.py) writes the Lux, Mitsuba and PBRT scenes along with equal-area and latitude–longitude versions of the same sky. It requires NumPy and OpenEXR. Bunny uses a curved checkerboard backdrop, a warm area softbox, and a neutral environment fill in all three renderers. The checked-in Bunny mesh is closed for medium tracking. Its [license](bunny/LICENSE.txt) identifies the original Stanford scan.

```sh
python scenes/cloud-balls/generate.py --seed 13 --density 0.10 --size-mean 0.56 --size-std 0.19 --mu-t-mean 3.0 --mu-t-std 0.9 --albedo-mean 0.87 0.92 0.95 --albedo-std 0.07
python scripts/render_references.py cbox-fog 2048
python scripts/render_references.py --spp-per-pass 1024 cloud-balls 1024 bunny 1024
```

All three fixtures use gray extinction, so each medium has the same `mu_t` in all RGB channels. Cloud Balls and Bunny use RGB albedo to produce color. The cloud placement rejects sphere overlaps. Cornell Box Fog uses inward-facing wall normals, so its medium occupies the walls’ `exterior` side by convention. The front opening uses a null boundary, and the camera starts in vacuum. Bunny crosses into jade on dielectric transmission.

Compare the references with Lux at 1,024 SPP using the headless validation report. The native volume scenes select `volpath` automatically. Pass `--integrator simplevolpath` to compare the forward-only baseline.

```sh
python scripts/validate.py --scenes cbox-fog cloud-balls bunny --spp 1024 --seed 23 --silence --no-pixels-js
```

The comparison below uses mean signed linear luminance difference divided by the Mitsuba mean luminance. All Lux comparisons used seed 23. The values describe whole-image means, and local Monte Carlo noise remains visible.

| Fixture | Lux SPP | Mitsuba SPP | Lux − Mitsuba mean luminance |
| --- | ---: | ---: | ---: |
| `cbox-fog` | 1,024 | 2,048 | +0.078% |
| `cloud-balls` | 512 | 1,024 | +0.021% |
| `bunny` | 512 | 1,024 | +0.060% |

### Volumetric MIS validation

The 512-SPP `volpath` comparisons used seed 23 and the existing Mitsuba references. Mean luminance differences are relative to the reference's whole-image mean.

| Fixture | Signed luminance difference |
| --- | ---: |
| `cbox-fog` | +0.053% |
| `cloud-balls` | +0.020% |
| `bunny` | +0.056% |
| `hall` | −0.069% |

A second 512-SPP Cornell Fog comparison with seed 29 gave luminance RMSE of 0.0183 for `volpath` and 0.0422 for `simplevolpath` against the same reference. Hall had a small negative mean in all sixteen image blocks, and Bunny had the largest spread in block means. Use the signed image comparison to inspect local differences.

```sh
python scripts/validate.py --scenes cbox-fog cloud-balls bunny hall --spp 512 --seed 23 --silence --no-pixels-js
python scripts/validate.py --scenes cbox-fog --spp 512 --seed 29 --left simplevolpath --silence --no-pixels-js
```

### Veach MIS with absorption

`veach-mis-fog` adds a null boundary around the existing geometry and lights, with the camera outside the boundary. The homogeneous medium uses `mu_t = mu_a = 0.12` and `mu_s = 0`. Its Mitsuba XML and reference renders use `volpath`.

```sh
python scripts/render_references.py --spp-per-pass 256 veach-mis-fog 4096
python scripts/validate.py -s veach-mis-fog -l volpath -r reference --spp 64 --seed 23 --silence
```

Historical experiment with escape-weighted MIS. The table shows the relative reduction in linear luminance RMSE against the 4,096-SPP Mitsuba `volpath` reference. Current Lux builds use directional MIS. The plate masks come from first-hit Lux renders and exclude a two-pixel margin at the edges.

| Region | Seed 23 | Seed 29 |
| --- | ---: | ---: |
| Whole image | +0.07% | +0.02% |
| Smooth | +0.52% | +0.05% |
| Glossy | +1.07% | +1.05% |
| Rough | +4.34% | +4.50% |
| Super Rough | −1.02% | +8.47% |


## Heterogeneous volume fixtures

Cornell Box Smoke places Mantaflow smoke above Sebastian Platen’s [Stone Fire Pit](https://polyhaven.com/a/stone_fire_pit) from Poly Haven (CC0). All three renderers use the same mesh and diffuse texture, with a non-emissive material and a flush ceiling light. The [Blender source](cbox-smoke/cbox-smoke.blend) and [bake script](cbox-smoke/bake_smoke.py) use Z-up coordinates. Blender writes the smoke cache in domain-local coordinates, and the conversion places it above the fire pit.

```sh
blender -b -t 6 --python scenes/cbox-smoke/bake_smoke.py -- scenes/cbox-smoke/scene.lux /tmp/lux-smoke
build/volume_convert /tmp/lux-smoke/smoke.vdb /tmp/smoke.nvdb /tmp/smoke.vol --translate -.6760577 -.5990385 .0385577
```

Disney Cloud uses `wdas_cloud_eighth.vdb` from the official [Disney Cloud Data Set](https://disneyanimation.com/resources/clouds/). The scene contains a null boundary, the density field, an environment map and a distant light. The eighth-resolution asset and its density-format conversions are distributed under [the dataset license](disney-clouds/LICENSE.txt). Both fixtures keep gray extinction and use 64 SPP by default. Lux and PBRT share the `.nvdb` density, while Mitsuba reads its trilinear `.vol` equivalent.

```sh
python scripts/render_references.py --spp-per-pass 256 cbox-smoke 16384
python scripts/render_references.py --spp-per-pass 128 disney-clouds 512
python scripts/validate.py -s cbox-smoke disney-clouds -l volpath -r reference --spp 128 --seed 23 --silence --no-pixels-js
```

| Fixture | Mitsuba reference SPP | Lux − Mitsuba mean luminance | Relative mean difference | Luminance RMSE |
| --- | ---: | ---: | ---: | ---: |
| `cbox-smoke` | 16,384 | +0.0000374 | +0.0194% | 0.021813 |
| `disney-clouds` | 512 | +0.0000165 | +0.0097% | 0.130360 |

Mitsuba uses the finite density grid as a gray camera medium. This avoids the wall bands reproduced with the original null-box interface. Mitsuba `volpath` uses volume emitter sampling in the current scene. The recorded 16,384-SPP smoke reference used phase sampling for lighting inside the smoke. Lux uses volume next-event estimation and ratio tracking.

## Concentric cloud fixture

[scene.lux](cloud-concentric/scene.lux) uses two homogeneous HG media separated by a null sphere at 60% of the outer radius. The cloud fills 80% of the frame height and uses the Cloud Balls sky. The core extinction is 5% of the shell extinction. [heterogeneous.lux](cloud-concentric/heterogeneous.lux) keeps the outer boundary and stores the core and shell densities of 0.05 and 1 in a single NanoVDB grid. The voxel spacing is one hundredth of the outer radius. The integration test compares regional RGB means from the two Lux renders.

## Emissive volume fixtures

[Cornell Box Flame](cbox-flame/scene.lux) puts a floor-level fire and a gray smoke
plume inside the stone pit and uses a dimmer ceiling panel. [Fire](fire/scene.lux)
is a close view of a band of flames under their own illumination. The resolutions
are 1024 × 1024 and 1280 × 720, respectively.

The Blender files and [bake script](../scripts/bake_fire.py) use Mantaflow's gas
simulation with a high-resolution noise pass. The scenes map the detailed
`flame_noise` field to Kelvin and use the separate `density_noise` field for
absorption and scattering. Save simulation caches outside the checkout. For
example, to regenerate the Cornell fixture's grid, run from the project root

```sh
blender -b -t 10 --python scripts/bake_fire.py -- cbox-flame /tmp/lux-cbox-flame
build/volume_convert /tmp/lux-cbox-flame/detail.vdb scenes/cbox-flame/volumes/fire.nvdb \
  --density-grid density_noise --temperature-grid flame_noise --translate -0.675 -0.59 -0.025
```

For `fire`, use the corresponding fixture name and a translation of
`-1.65 -0.775 -0.025`. Both scene pairs use the same NanoVDB grids. PBRT's RGB film
integrates the raw blackbody spectrum without the CIE Y integral normalization
used by Lux. The PBRT scenes therefore set `Lescale = radianceScale / 106.856895`.
This keeps the temperature and spectral shape identical while aligning the RGB
radiance units.

```sh
(cd scenes/cbox-flame && pbrt --seed 41 --spp 1024 --outfile reference.exr scene.pbrt)
(cd scenes/fire && pbrt --seed 41 --spp 1024 --outfile reference.exr scene.pbrt)
python scripts/validate.py -s cbox-flame fire -l fnee -r reference --spp 64 --seed 19 --no-pixels-js
```


To render the same scenes with the patched Mitsuba checkout, build Mitsuba and
run its CLI on [Cornell Box Flame](cbox-flame/scene.xml) or [Fire](fire/scene.xml).
The XML files use forward-only `volpath`, Mitsuba's Metal RGB variant, and the
same density and temperature fields in Mitsuba's grid format. The 1,024-SPP
default can be overridden with `-D spp=64`. Keep the PBRT references and write
the Mitsuba renders separately.

```sh
"$MITSUBA_BIN" -m metal_ad_rgb -o scenes/cbox-flame/MitsubaRender.exr scenes/cbox-flame/scene.xml
"$MITSUBA_BIN" -m metal_ad_rgb -o scenes/fire/MitsubaRender.exr scenes/fire/scene.xml
```
