# IndependentSampler spatial correlation

## Diagnosis

The PCG-XSH-RR output transformation is not the problem. The original constructor
started from zero, chose the increment from the unshuffled packed path key, and
performed two LCG steps around the seed addition. With PCG multiplier
`a = 6364136223846793005`, pixel index `p`, sample index `s`, and global seed
`g`, all arithmetic modulo 2^64, the initial output state was

```
i(p,s) = 2 * ((p << 32) | s) + 1
q(p,s) = a * (i(p,s) + g) + i(p,s)
       = (a + 1) * i(p,s) + a * g
q(p+delta,s) - q(p,s) = (a + 1) * delta * 2^33
```

Since a+1 is divisible by 2 but not 4, every pixel at the same sample index
has the same low 34 bits in its initial state. Subsequent PCG states retain
identical low 33 bits at the same dimension, because both the initial
difference and increment difference are multiples of 2^33. PCG is not
designed to provide independent output when initialized in this structured
way across a large family of streams.

For seed 23, sample 0 (hexadecimal states):

| Pixel | Initial state, original | Initial state, hashed |
| ---: | --- | --- |
| 0 | 47aee43f2e03ec39 | ecf5c8e3caaae551 |
| 1 | e0d9e29b2e03ec39 | 4583d818ee1753d3 |
| 1280 | 1ea6b03f2e03ec39 | c35941e0ccbd1852 |
| 1073741824 | 47aee43f2e03ec39 | 862abac743f6ba39 |
| 2147483648 | 47aee43f2e03ec39 | eef193c3c1431851 |

Pixel 0 and pixel 2^30 had identical initial states (but different
increments), and pixel 0 and pixel 2^31 had identical states and increments
(and therefore identical entire sequences). Those exact state collisions
are **outside the 1280 x 720 film**; they are not the direct explanation
for the artifact. In the actual film, the problem is the shared bits and
measured spatial correlation, not an exact duplicate 64-bit state.

The fix in [sampler.hpp](../src/sampler.hpp) uses a SplitMix64 avalanche
finalizer on the entire packed key, plus a mixed, offset global seed for the
initial state. It also hashes the stream selector. For a fixed seed, the
state initialization is a bijection on 64-bit keys; multiplication by odd
constants, XOR-right-shifts and addition of a constant are invertible. The
odd increment keeps the PCG recurrence full-period. Distinct states are
guaranteed at initialization for a fixed seed, but distinct streams are not
guaranteed for all 2^64 possible keys (the increment has only 63 free bits).
This is a deterministic PRNG, not a proof of statistical independence.

## Matched renders and sample measurements

Release build, veach-mis-fog, 1280 x 720, 64 SPP, seed 23, 8 threads, default
tile schedule, float32 EXR, unchanged integrator and scene. The supplied
scene's existing Mitsuba reference is used for wall-relative residuals.
The original user image is additionally measured with its unspecified seed
and half-float encoding; its horizontal neighbor residual correlation is
0.09611, close to the controlled legacy render.

![Matched sample means, renders and residual autocorrelation](sampler-correlation.png)

| Measurement | Legacy | Hashed |
| --- | ---: | ---: |
| Mean sample dimension 1, horizontal neighbor Pearson r | 0.16204 | -0.00147 |
| Mean sample dimension 1, vertical neighbor Pearson r | 0.11425 | -0.00053 |
| Maximum absolute neighbor r across dimensions 0–11, both axes | 0.16204 | 0.00267 |
| Wall residual, horizontal neighbor r | 0.08997 | 0.00671 |
| Wall residual, vertical neighbor r | -0.02009 | -0.00088 |
| Wall residual maximum absolute nonzero-lag ACF (±16 pixels each axis) | 0.22833 | 0.01721 |
| Wall residual standard deviation | 0.54291 | 0.52566 |

The top row of the illustration shows just random numbers (no rendering
equation), averaged over 64 samples for each pixel. The middle row shows
the same 320 x 220 smooth-wall crop with a fixed exposure and gamma; the
bottom shows the normalized 2D autocorrelation of the reference-relative
RGB-mean residual on that crop, with zero lag clipped to the color scale.
Its colored off-center peaks disappear with the proposed seeding. The
ordinary Monte Carlo noise remains.

The raw numerical measurements are in [sampler-correlation.json](sampler-correlation.json).
The C++ sampler regression tests directly check neighbor correlations in
a 128 x 128 crop with a 1280 pixel stride, 64 samples and the first eight
dimensions, and check the formerly aliased high pixel bit. To regenerate
the plot from the preserved renders (using numpy, matplotlib, OpenEXR):

```sh
python scripts/diagnose_sampler.py \
  --before results/validation/sampler-correlation/before.exr \
  --after results/validation/sampler-correlation/after.exr \
  --original results/validation/sampler-correlation/user-original.exr \
  --reference scenes/veach-mis-fog/reference.exr \
  --output results/validation/sampler-correlation
```

The Python diagnostic reimplements both constructors and the unchanged
PCG output transform; the C++ regression exercises the actual sampler.
The EXRs are preserved under the local validation directory; the submitted
`scenes/veach-mis-fog/LuxRender.exr` is unchanged.

## Validation caveat

The full Release CTest suite passed 53/54 tests. The Bathroom section
of the Cornell/Bathroom reference test failed its unchanged signed RGB
mean criterion (0.001463 vs a tolerance of 0.0005). Cornell passed.
A separate 64-SPP bathroom render with each of seeds 23, 24, 25 and 26
yielded signed mean differences of 0.001463, 0.001164, 0.001236 and
0.000992, respectively. All four are positive and outside the previous
tolerance, so it is not justified to dismiss this as a single unlucky
seed. See [sampler-bathroom-metrics.json](sampler-bathroom-metrics.json).
A legacy control binary was relinked with the original sampler in render.cpp
and the otherwise unchanged final Release objects. Its Veach fog render
was byte-identical to the saved legacy render, validating this control.
At seed 23 it gives a Bathroom signed RGB mean difference of 0.000449,
which passes the existing threshold. Thus the sampler change exposes a real
reference-test regression. The cause of the positive discrepancy versus
the reference is not established by this investigation (correlation,
reference differences, estimator bias, and finite-sample error cannot be
separated by this test alone). Neither the reference nor the test tolerance
was changed.
