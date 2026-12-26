#pragma once

#include "sampler.hpp"

namespace lux {

struct PhaseSample {
    Vec3 wi;
    float pdf;
    float weight; // Phase value divided by the solid-angle PDF.
};

// Both directions point away from the scattering point, as with BSDFs.
class PhaseFunction {
  public:
    virtual ~PhaseFunction() = default;
    virtual float evaluate(Vec3 wo, Vec3 wi) const = 0;
    virtual PhaseSample sample(Vec3 wo, Sampler &rng) const = 0;

    float pdf(Vec3 wo, Vec3 wi) const { return evaluate(wo, wi); }
};

class IsotropicPhase final : public PhaseFunction {
  public:
    float evaluate(Vec3 wo, Vec3 wi) const override;
    PhaseSample sample(Vec3 wo, Sampler &rng) const override;
};

class HenyeyGreensteinPhase final : public PhaseFunction {
    float g;

  public:
    explicit HenyeyGreensteinPhase(float g);
    float evaluate(Vec3 wo, Vec3 wi) const override;
    PhaseSample sample(Vec3 wo, Sampler &rng) const override;
};

} // namespace lux
