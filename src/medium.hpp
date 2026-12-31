#pragma once

#include "phase.hpp"
#include "rgb.hpp"
#include <filesystem>
#include <memory>

namespace lux {

struct MediumCoefficients {
    RGB mu_t, mu_s, mu_n;
};

struct FreeFlightRecord {
    float distance;
    RGB weight;
    bool scattered;
};

enum class TransmittanceEstimator { RatioTracking, TrackLength };

class Medium {
  public:
    virtual ~Medium() = default;
    virtual MediumCoefficients lookup(Point position) const = 0;
    virtual const PhaseFunction &phase() const = 0;
    virtual RGB estimateTransmittance(const Ray &ray, float distance, Sampler &rng,
                                      TransmittanceEstimator estimator) const = 0;
    // The limit is a world-space distance along a unit-length ray.
    virtual FreeFlightRecord sampleFreeFlight(const Ray &ray, float limit, Sampler &rng) const = 0;
};

class HomogeneousMedium final : public Medium {
    MediumCoefficients coefficients;
    std::shared_ptr<const PhaseFunction> scatteringPhase;

  public:
    HomogeneousMedium(RGB mu_t, RGB albedo, std::shared_ptr<const PhaseFunction> phase);
    MediumCoefficients lookup(Point position) const override;
    const PhaseFunction &phase() const override;
    RGB transmittance(float distance) const;
    RGB estimateTransmittance(const Ray &ray, float distance, Sampler &rng,
                              TransmittanceEstimator estimator) const override;
    FreeFlightRecord sampleFreeFlight(const Ray &ray, float limit, Sampler &rng) const override;
};

class VdbMedium final : public Medium {
    struct Grid;
    std::unique_ptr<const Grid> densityGrid;
    MediumCoefficients baseCoefficients;
    std::shared_ptr<const PhaseFunction> scatteringPhase;
    double majorantPerDensity;

  public:
    VdbMedium(const std::filesystem::path &file, const std::string &gridName, RGB mu_t, RGB albedo,
              std::shared_ptr<const PhaseFunction> phase, double majorantScale = 1);
    ~VdbMedium() override;
    MediumCoefficients lookup(Point position) const override;
    const PhaseFunction &phase() const override;
    RGB estimateTransmittance(const Ray &ray, float distance, Sampler &rng,
                              TransmittanceEstimator estimator) const override;
    FreeFlightRecord sampleFreeFlight(const Ray &ray, float limit, Sampler &rng) const override;
};

} // namespace lux
