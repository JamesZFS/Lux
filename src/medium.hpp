#pragma once

#include "phase.hpp"
#include "rgb.hpp"
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <utility>

namespace lux {

struct MediumCoefficients {
    RGB mu_t, mu_s, mu_n;
};

struct FreeFlightRecord {
    float distance;
    RGB weight;
    bool scattered;
    RGB emission{}; // Radiance accumulated along this flight, before the flight weight.
};

enum class FlightEmission { None, Point, Line };

enum class TransmittanceEstimator { RatioTracking, TrackLength };

class Medium {
  public:
    virtual ~Medium() = default;

    virtual bool emits() const { return false; }

    virtual RGB emission(Point) const { return {}; }

    virtual Point sampleEmissionPosition(Sampler &) const { return {}; }

    virtual double emissionPositionPdf(Point) const { return 0; }

    virtual double emissionDirectionPdf(const Ray &) const { return 0; }

    virtual std::optional<std::pair<double, double>> emissionInterval(const Ray &) const {
        return std::nullopt;
    }

    virtual MediumCoefficients lookup(Point position) const = 0;
    virtual const PhaseFunction &phase() const = 0;
    virtual RGB estimateTransmittance(const Ray &ray, float distance, Sampler &rng,
                                      TransmittanceEstimator estimator) const = 0;
    // The limit is a world-space distance along a unit-length ray.
    virtual FreeFlightRecord
    sampleFreeFlight(const Ray &ray, float limit, Sampler &rng,
                     FlightEmission emissionMethod = FlightEmission::Point) const = 0;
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
    FreeFlightRecord
    sampleFreeFlight(const Ray &ray, float limit, Sampler &rng,
                     FlightEmission emissionMethod = FlightEmission::Point) const override;
};

struct TemperatureEmission {
    std::string grid = "temperature";
    double scale = 1, offset = 0;
    float radianceScale = 1;
    std::optional<RGB> mu_e;
};

class VdbMedium final : public Medium {
    struct Grid;
    struct TemperatureGrid;
    std::unique_ptr<const Grid> densityGrid;
    std::unique_ptr<const TemperatureGrid> temperatureGrid;
    MediumCoefficients baseCoefficients;
    RGB emissionCoefficient{};
    std::shared_ptr<const PhaseFunction> scatteringPhase;
    double majorantPerDensity;

  public:
    VdbMedium(const std::filesystem::path &file, const std::string &gridName, RGB mu_t, RGB albedo,
              std::shared_ptr<const PhaseFunction> phase, double majorantScale = 1,
              std::optional<TemperatureEmission> temperature = std::nullopt);
    ~VdbMedium() override;
    bool emits() const override;
    RGB emission(Point position) const override;
    Point sampleEmissionPosition(Sampler &rng) const override;
    double emissionPositionPdf(Point position) const override;
    double emissionDirectionPdf(const Ray &ray) const override;
    std::optional<std::pair<double, double>> emissionInterval(const Ray &ray) const override;
    MediumCoefficients lookup(Point position) const override;
    const PhaseFunction &phase() const override;
    RGB estimateTransmittance(const Ray &ray, float distance, Sampler &rng,
                              TransmittanceEstimator estimator) const override;
    FreeFlightRecord
    sampleFreeFlight(const Ray &ray, float limit, Sampler &rng,
                     FlightEmission emissionMethod = FlightEmission::Point) const override;
};

} // namespace lux
