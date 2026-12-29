#include "medium.hpp"
#include <array>
#include <utility>

namespace lux {
namespace {

double beerLambert(float mu_t, double distance) {
    // A vacuum channel has unit transmittance even for an infinite segment.
    return mu_t == 0 ? 1 : std::exp(-mu_t * distance);
}

} // namespace

HomogeneousMedium::HomogeneousMedium(RGB mu_t, RGB albedo,
                                     std::shared_ptr<const PhaseFunction> phase)
    : coefficients{mu_t, mu_t * albedo, {}}, scatteringPhase(std::move(phase)) {
    if (!mu_t.finite() || std::min({mu_t.r, mu_t.g, mu_t.b}) < 0)
        throw std::invalid_argument("Expected nonnegative finite mu_t");
    if (!albedo.finite() || std::min({albedo.r, albedo.g, albedo.b}) < 0 || albedo.maxChannel() > 1)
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
    const auto [r, g, b] = coefficients.mu_t;
    return {float(beerLambert(r, distance)), float(beerLambert(g, distance)),
            float(beerLambert(b, distance))};
}

RGB HomogeneousMedium::estimateTransmittance(const Ray &, float distance, Sampler &,
                                             TransmittanceEstimator) const {
    return transmittance(distance);
}

FreeFlight HomogeneousMedium::sampleFreeFlight(const Ray &, float limit, Sampler &rng) const {
    const auto [r, g, b] = coefficients.mu_t;
    if (r == 0 && g == 0 && b == 0)
        return {limit, RGB::gray(1), false};

    const std::array rates{r, g, b};
    const float rate = r == g && g == b ? r : rates[size_t(3 * double(rng.next()))];
    const double distance = rate == 0 ? infinity : -std::log1p(-double(rng.next())) / rate;
    const bool collision = distance < limit;
    const double segment = collision ? distance : limit;
    const double tr = beerLambert(r, segment), tg = beerLambert(g, segment),
                 tb = beerLambert(b, segment);
    // The proposal is an equal RGB mixture, with a discrete mass at segment escape.
    const double proposal = collision ? (r * tr + g * tg + b * tb) / 3 : (tr + tg + tb) / 3;
    if (proposal == 0)
        return {float(segment), {}, collision};
    const auto numerator = collision ? coefficients.mu_s : RGB::gray(1);
    return {float(segment),
            {float(tr * numerator.r / proposal), float(tg * numerator.g / proposal),
             float(tb * numerator.b / proposal)},
            collision};
}

} // namespace lux
