#include "phase.hpp"

namespace lux {

float IsotropicPhase::evaluate(Vec3, Vec3) const {
    return 1 / (4 * pi);
}

PhaseSample IsotropicPhase::sample(Vec3, Sampler &rng) const {
    const auto [u, v] = rng.pair();
    return {sphere(u, v), 1 / (4 * pi), 1};
}

HenyeyGreensteinPhase::HenyeyGreensteinPhase(float g) : g(g) {
    if (!(g > -1 && g < 1))
        throw std::invalid_argument("HG asymmetry g must be in (-1, 1)");
}

float HenyeyGreensteinPhase::evaluate(Vec3 wo, Vec3 wi) const {
    const double cosine = std::clamp(double(dot(-wo, wi)), -1., 1.);
    const double magnitude = std::abs(double(g));
    const double alignedCosine = g >= 0 ? cosine : -cosine;
    const double denominator =
        (1 - magnitude) * (1 - magnitude) + 2 * magnitude * (1 - alignedCosine);
    return float((1 - magnitude * magnitude) / (4 * pi * denominator * std::sqrt(denominator)));
}

PhaseSample HenyeyGreensteinPhase::sample(Vec3 wo, Sampler &rng) const {
    const auto [u, v] = rng.pair();
    const double x = 2 * double(u) - 1, asymmetry = g;
    const double denominator = 1 + asymmetry * x;
    // Invert the HG CDF with the common factor g canceled, including at g = 0.
    const double cosine = std::clamp(
        (2 * x + asymmetry * (3 + x * x + asymmetry * (2 * x + asymmetry * (x * x - 1)))) /
            (2 * denominator * denominator),
        -1., 1.);
    const float sine = float(std::sqrt(std::max(0., 1 - cosine * cosine)));
    const float phi = 2 * pi * v;
    const Vec3 wi = Frame(-wo).world({sine * std::cos(phi), sine * std::sin(phi), float(cosine)});
    return {wi, evaluate(wo, wi), 1};
}

} // namespace lux
