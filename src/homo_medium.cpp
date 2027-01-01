#include "medium.hpp"
#include <array>
#include <utility>

namespace lux {
namespace {

RGB64 beerLambert(RGB64 extinction, double distance) {
    return extinction.map([distance](double mu_t) {
        // A vacuum channel has unit transmittance even for an infinite segment.
        return mu_t == 0 ? 1.0 : std::exp(-mu_t * distance);
    });
}

} // namespace

HomogeneousMedium::HomogeneousMedium(RGB mu_t, RGB albedo,
                                     std::shared_ptr<const PhaseFunction> phase)
    : coefficients{mu_t, mu_t * albedo, {}}, scatteringPhase(std::move(phase)) {
    if (!mu_t.finite() || mu_t.minChannel() < 0)
        throw std::invalid_argument("Expected nonnegative finite mu_t");
    if (!albedo.finite() || albedo.minChannel() < 0 || albedo.maxChannel() > 1)
        throw std::invalid_argument("Medium albedo must be in [0, 1]");
    if (!scatteringPhase)
        throw std::invalid_argument("A medium needs a phase function");
}

MediumCoefficients HomogeneousMedium::lookup(Point) const {
    return coefficients;
}

const PhaseFunction &HomogeneousMedium::phase() const {
    return *scatteringPhase;
}

RGB HomogeneousMedium::transmittance(float distance) const {
    return beerLambert(coefficients.mu_t.cast<double>(), distance).cast<float>();
}

RGB HomogeneousMedium::estimateTransmittance(const Ray &, float distance, Sampler &,
                                             TransmittanceEstimator) const {
    return transmittance(distance);
}

FreeFlightRecord HomogeneousMedium::sampleFreeFlight(const Ray &, float limit, Sampler &rng,
                                                     FlightEmission) const {
    const auto [r, g, b] = coefficients.mu_t;
    if (r == 0 && g == 0 && b == 0)
        return {limit, RGB::gray(1), false};

    const std::array rates{r, g, b};
    const float rate = r == g && g == b ? r : rates[size_t(3 * double(rng.next()))];
    const double distance = rate == 0 ? infinity : -std::log1p(-double(rng.next())) / rate;
    const bool collision = distance < limit;
    const double segment = collision ? distance : limit;
    const auto extinction = coefficients.mu_t.cast<double>();
    const RGB64 transmittance = beerLambert(extinction, segment);
    // The proposal is an equal RGB mixture, with a discrete mass at segment escape.
    const double proposal = (collision ? extinction * transmittance : transmittance).mean();
    if (proposal == 0)
        return {float(segment), {}, collision};
    const auto numerator =
        collision ? transmittance * coefficients.mu_s.cast<double>() : transmittance;
    return {float(segment), (numerator / proposal).cast<float>(), collision};
}

} // namespace lux
