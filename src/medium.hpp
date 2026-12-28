#pragma once

#include "phase.hpp"
#include "rgb.hpp"
#include <memory>

namespace lux {

struct MediumCoefficients {
    RGB mu_t, mu_s, mu_n;
};

struct FreeFlight {
    float distance;
    RGB weight;
    bool scattered;
    double escapeProbability = 1; // Probability mass when the sampled ray reaches its limit.
};

class Medium {
  public:
    virtual ~Medium() = default;
    virtual MediumCoefficients lookup(Point position) const = 0;
    virtual const PhaseFunction &phase() const = 0;
    virtual RGB transmittance(float distance) const = 0;
    // The limit is a world-space distance along a unit-length ray.
    virtual FreeFlight sampleFreeFlight(const Ray &ray, float limit, Sampler &rng) const = 0;
};

class HomogeneousMedium final : public Medium {
    MediumCoefficients coefficients;
    std::shared_ptr<const PhaseFunction> scatteringPhase;

  public:
    HomogeneousMedium(RGB mu_t, RGB albedo, std::shared_ptr<const PhaseFunction> phase);
    MediumCoefficients lookup(Point position) const override;
    const PhaseFunction &phase() const override;
    RGB transmittance(float distance) const override;
    FreeFlight sampleFreeFlight(const Ray &ray, float limit, Sampler &rng) const override;
};

} // namespace lux
