# Development history

## S5 · Surface transport baseline

- The original monochromatic implementation lost color bleeding. Switching to independent linear RGB transport restored it. With channel-matched PBRT references the previous Cornell run measured less than 0.009% maximum relative channel-mean difference. The original spectral comparison differed by up to 4.06%. Keep both references.
- The previous Veach run showed about 1% mean red disagreement with PBRT at 512 SPP. The two native estimators agreed within 0.055% in channel means. Spectral conversion and finite sampling remain possible explanations. This is open.
- No historical measurements exist before S5. The S5 benchmark uses the Release executable saved before S6 changes.

## S6 · Production assets

- The upstream PBRT v4 repository has no Kitchen directory at the pinned revision. Use Jay-Artist's Country Kitchen from Bitterli's collection. The other fixtures are Mareck's Contemporary Bathroom and Guillermo M. Leal Llaguno's San Miguel courtyard.
- Automatic viewer launches interrupted batch experiments. All validation scripts now run headless by default. Pass --tev for interactive inspection.

### Issues found and changes made

| Symptom or risk | Diagnosis and change | Evidence |
| --- | --- | --- |
| Repeated San Miguel furniture and leaves could multiply mesh storage | Store one Embree child scene for each instanced mesh. Use placement IDs for hit lookup and inverse-transpose normals. | 69,040 placements render with a median peak RSS of 1,014 MiB. A unit test checks a sheared placement, hit distance and UVs. |
| Cutouts could cast shadows in transparent regions | Use the same binary alpha filter for closest-hit and occlusion queries. Keep mesh addresses stable for Embree callbacks. | The instance test checks rays through both sides of a two-texel mask. Partial opacity is still approximated. |
| The first production comparisons were systematically bright | Diffuse transmission used 0.5 for missing reflectance instead of PBRT's 0.25. Corrected the default, decoded opacity maps as sRGB and replaced fixed coat attenuation with angle-dependent transmission. | Combined changes reduced the maximum channel-mean discrepancy from 4.58% to 3.64% for Bathroom, 3.77% to 2.53% for Kitchen and 10.11% to 9.59% for San Miguel. The experiment did not isolate the three changes individually. |
| San Miguel's visible sky differed even along unobstructed rays | The sky EXR uses ACES2065-1 primaries. Convert declared chromaticities through XYZ into linear film RGB before evaluating radiance or building the luminance distribution. Clamp negative out-of-gamut channels. | With this change alone, San Miguel's red, green and blue mean differences fell from +8.57%, +7.13%, +9.59% to +6.23%, +4.66%, +3.04%. Added an ACES white-point test and a separate rotated equal-area sampling and PDF test. |
| The two interior export formats use different mesh layouts | PBRT uses PLY and Mitsuba uses OBJ with separately indexed positions, normals and UVs. Split OBJ vertices at attribute seams and transpose XML matrices into the native column layout. | Both Bathroom inputs rendered with the window on the left and the vanity on the right. The XML run is a framing check without a Mitsuba reference render. |

### S6 validation and remaining differences

The [production script](validation/production.py) compares full linear RGB frames at 8 SPP. Signed percentages are 100 times the difference of channel means divided by the corresponding PBRT mean. A positive value means the native result is brighter. RMSE is in linear radiance units, without exposure fitting.

| Scene | Red | Green | Blue | RGB RMSE |
| --- | ---: | ---: | ---: | ---: |
| Contemporary Bathroom | +3.64% | +2.80% | +2.62% | 1.9423 |
| Country Kitchen | +2.53% | +1.68% | +1.09% | 0.8186 |
| San Miguel | +6.23% | +4.66% | +3.04% | 0.1658 |

Camera framing and major geometry agree visually. The signed images show coherent differences on the bathroom cabinetry and tub, kitchen window and foliage in the courtyard. These comparisons establish scene coverage. The remaining differences need separate investigation before using these scenes as unbiased references.

- The native renderer uses independent RGB transport, a single-interface GGX approximation to coated diffuse and approximate silver constants. Smooth metal uses a minimum roughness of 0.001. Rough dielectric and textured roughness are simplified.
- Surface maps use repeating bilinear lookup without mipmaps. Masks use a 0.5 cutoff, displacement is omitted and the environment uses piecewise-constant equal-area texels. The visible sky may also differ through spectral reconstruction.
- To separate sampling error from model differences, repeat with multiple seeds and compare simpler variants with matched material, filter and illumination settings. Avoid compensating by fitting an exposure.
- Release and Debug each passed 32 Catch2 tests. At 8 SPP the S5 and S6 binaries gave identical RGB arrays on both Cornell Box and Veach MIS. The [stage benchmarks](benchmarks/README.md) record the small wall-time increases on these two scenes and the first production baselines.

## Lux scene fixtures

- Cornell Box contains diffuse walls whose normals face away from some interior paths. Mitsuba's diffuse BSDF rejected those hits. The generated XML wraps diffuse materials in Mitsuba's two-sided adapter so the reference carries the same diffuse support as Lux.
- In Modern Hall, several emissive quads supply normals opposite their vertex winding. PBRT orients sampled emitter normals toward the supplied normals. The Lux converter now reverses a triangle when all three of its supplied normals oppose the geometric normal. This keeps explicit light samples and emitter hits consistent with Lux's winding-based emission.
- Classroom's original Mitsuba and PBRT exports use different lighting setups. Veach MIS also uses Beckmann rough conductors with specular tint in the original Mitsuba export and GGX conductors in the PBRT and Lux versions. These are currently rendering fixtures. Match the light and material models before treating their signed differences as estimator bias.

## Veach MIS BSDF audit

Lux and PBRT default to height-correlated Smith masking. Mitsuba's rough conductor uses the separable product of the two Smith G1 terms. The difference persisted on the widest lobe after matching GGX and removing Mitsuba's original specular multiplier. Lux now supports both forms and uses separable masking in this fixture. The VNDF sampling density is shared because it depends on G1 for the outgoing direction. The default conductor remains correlated.

Checked 64 direction pairs and four roughness values directly against Mitsuba's scalar RGB BSDF, comparing cosine-weighted RGB evaluation and solid-angle PDFs. Worst relative differences were 4.94e-7 and 4.05e-7 respectively. A separate half-vector quadrature compared Lux evaluation and sampler means over 16 cases. The largest absolute red directional-reflectance difference was 0.0011. That check uses finite quadrature and sampling.

Compared three independent 256-SPP runs per renderer with matched depth and measured signed relative linear luminance. The baseline uses correlated Lux masking and the same depth-matched Mitsuba runs as the separable comparison.

| Region | Correlated | Separable | Separable standard error |
| --- | ---: | ---: | ---: |
| Full frame | +0.1324% | +0.0693% | 0.0287 percentage points |
| Rows 240 through 719, excluding directly visible spheres | +0.1307% | +0.0059% | 0.0482 percentage points |
| Roughest plate | +2.5540% | −0.0334% | 0.0440 percentage points |
| Alpha 0.10 plate | +0.0377% | −0.0550% | 0.0126 percentage points |

The full-frame mean is sensitive to the edges of the high-radiance spheres. The residual on the alpha 0.10 plate is measurable in these runs even with the matched pointwise BSDF. The remaining image differences do not establish an estimator bias on their own. The saved 64-SPP pair is separate from the seed averages. PBRT still uses its original correlated model.
