#include "bsdf.hpp"
#include "phase.hpp"
#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <numbers>
#include <numeric>

namespace {

using namespace lux;

constexpr int cosineBins = 24, azimuthBins = 24;
constexpr int directionBins = cosineBins * azimuthBins;
constexpr int rejectedBin = directionBins, deltaBin = directionBins + 1;
constexpr int sampleCount = 100'000;
constexpr double quadratureTolerance = 2e-5;
constexpr double tau = 2 * std::numbers::pi_v<double>;
constexpr double cosineStep = 2.0 / cosineBins, azimuthStep = tau / azimuthBins;
using Histogram = std::array<double, directionBins + 2>;

int directionBin(Vec3 wi, const Frame &frame) {
    double phi = std::atan2(dot(wi, frame.y), dot(wi, frame.x));
    if (phi < 0)
        phi += tau;
    int x = std::clamp(int(phi / azimuthStep), 0, azimuthBins - 1);
    int y = std::clamp(int((dot(wi, frame.z) + 1.0) / cosineStep), 0, cosineBins - 1);
    return y * azimuthBins + x;
}

template <typename Pdf> Histogram integratePdf(const Pdf &pdf, const Frame &frame) {
    // Equal-area bins on the full sphere, with a bin edge at the shading horizon.
    // Composite Gauss-Legendre quadrature in cosine resolves sharply peaked phase PDFs.
    constexpr int cosinePanels = 4, azimuthSteps = 16;

    constexpr struct {
        double position, weight;
    } nodes[] = {
        {-.9602898564975363, .1012285362903763}, {-.7966664774136267, .2223810344533745},
        {-.5255324099163290, .3137066458778873}, {-.1834346424956498, .3626837833783620},
        {.1834346424956498, .3626837833783620},  {.5255324099163290, .3137066458778873},
        {.7966664774136267, .2223810344533745},  {.9602898564975363, .1012285362903763},
    };

    constexpr double solidAngle = cosineStep * azimuthStep / (2 * cosinePanels * azimuthSteps);
    Histogram expected{};
    for (int y = 0; y < cosineBins; ++y) {
        for (int x = 0; x < azimuthBins; ++x) {
            double sum = 0;
            for (int j = 0; j < cosinePanels; ++j) {
                for (const auto &node : nodes) {
                    const double z =
                        -1 + (y + (j + (node.position + 1) / 2) / cosinePanels) * cosineStep;
                    const double r = std::sqrt(1 - z * z);
                    for (int i = 0; i < azimuthSteps; ++i) {
                        const double phi = (x + (i + .5) / azimuthSteps) * azimuthStep;
                        const Vec3 wi = frame.world(
                            {float(r * std::cos(phi)), float(r * std::sin(phi)), float(z)});
                        const float density = pdf(wi);
                        if (!std::isfinite(density) || density < 0) {
                            CAPTURE(x, y, density);
                            FAIL("Invalid solid-angle PDF");
                        }
                        sum += node.weight * density;
                    }
                }
            }
            expected[y * azimuthBins + x] = sampleCount * solidAngle * sum;
        }
    }

    return expected;
}

void checkChi2(const Histogram &observed, const Histogram &expected) {
    std::array<int, directionBins + 2> order{};
    for (int i = 0; i < int(order.size()); ++i)
        order[i] = i;
    std::sort(order.begin(), order.end(), [&](int a, int b) { return expected[a] < expected[b]; });

    double chiSquared = 0, pooledExpected = 0, pooledObserved = 0;
    int groups = 0;
    for (int bin : order) {
        if (expected[bin] == 0) {
            CAPTURE(bin);
            CHECK(observed[bin] == 0);
            continue;
        }
        pooledExpected += expected[bin];
        pooledObserved += observed[bin];
        if (pooledExpected >= 5) {
            const double difference = pooledObserved - pooledExpected;
            chiSquared += difference * difference / pooledExpected;
            pooledExpected = pooledObserved = 0;
            ++groups;
        }
    }

    // Only the smallest bins need pooling. This also guards against an empty PDF.
    REQUIRE(pooledExpected == 0);
    const int degreesOfFreedom = groups - 1;
    REQUIRE(degreesOfFreedom > 0);
    // Upper-tail chi-square bound with a per-case false rejection probability of 1e-6.
    const double t = std::log(1e6);
    const double cutoff = degreesOfFreedom + 2 * std::sqrt(degreesOfFreedom * t) + 2 * t;
    CAPTURE(chiSquared, degreesOfFreedom, cutoff, observed[rejectedBin], expected[rejectedBin],
            observed[deltaBin], expected[deltaBin]);
    CHECK(chiSquared <= cutoff);
}

bool close(float actual, float expected, float relativeTolerance) {
    return std::abs(actual - expected) <= 1e-7f + relativeTolerance * std::abs(expected);
}

void checkDirectionAndPdf(Vec3 wi, float sampledPdf, float density, int i) {
    if (!(std::abs(dot(wi, wi) - 1) < 1e-4f)) {
        CAPTURE(i, wi.x, wi.y, wi.z);
        FAIL("Sample direction is not unit length");
    }
    if (!std::isfinite(density) || density <= 0 || !std::isfinite(sampledPdf) || sampledPdf <= 0 ||
        !close(sampledPdf, density, 2e-4f)) {
        CAPTURE(i, sampledPdf, density);
        FAIL("Sample PDF differs from the solid-angle PDF at its direction");
    }
}

void checkSample(const BSDF &bsdf, const ScatterRecord &sample, Vec3 wo, Vec3 n, Vec2 uv, int i) {
    const float density = bsdf.pdf(wo, sample.wi, n);
    checkDirectionAndPdf(sample.wi, sample.pdf, density, i);

    // Lux's evaluate() returns f, so the sampling weight includes the projected cosine.
    const RGB expected =
        bsdf.evaluate(wo, sample.wi, n, uv) * (std::abs(dot(n, sample.wi)) / density);
    if (!sample.weight.finite() || !expected.finite() ||
        !close(sample.weight.r, expected.r, 5e-4f) || !close(sample.weight.g, expected.g, 5e-4f) ||
        !close(sample.weight.b, expected.b, 5e-4f)) {
        CAPTURE(i, sample.weight.r, sample.weight.g, sample.weight.b, expected.r, expected.g,
                expected.b);
        FAIL("Sample weight differs from evaluate * abs(cosine) / pdf");
    }
}

void checkChi2(const BSDF &bsdf, double deltaProbability = 0) {
    constexpr struct {
        const char *name;
        Vec3 value;
        bool entering;
    } normals[] = {
        {"+Z normal", {0, 0, 1}, true},
        {"-Z normal", {0, 0, -1}, false},
        {"tilted normal", {1, -2, 3}, true},
        {"near -X normal", {-5, 1, -1}, false},
    };

    constexpr struct {
        const char *name;
        Vec3 localWo;
    } directions[] = {
        {"normal incidence", {0, 0, 1}},
        {"oblique incidence", {1, .6f, .8f}},
        {"grazing incidence", {-.7f, 1, .2f}},
        {"near-tangent incidence", {-.4f, -1, .07f}},
    };

    for (const auto &normal : normals) {
        for (const auto &direction : directions) {
            DYNAMIC_SECTION(direction.name << " on " << normal.name) {
                REQUIRE_FALSE(bsdf.delta());
                const Frame frame(unit(normal.value));
                const Vec3 wo = unit(frame.world(direction.localWo));
                constexpr Vec2 uv{.23f, .67f};
                IndependentSampler rng(21, 17, 0);
                Histogram observed{};
                for (int i = 0; i < sampleCount; ++i) {
                    const auto sample = bsdf.sample(wo, frame.z, normal.entering, rng, uv);
                    if (sample.pdf == 0) {
                        if (dot(sample.wi, sample.wi) == 0 && sample.weight == RGB{}) {
                            ++observed[rejectedBin];
                        } else {
                            const Vec3 mirror = frame.z * (2 * dot(wo, frame.z)) - wo;
                            if (deltaProbability == 0 || !(length(sample.wi - mirror) < 1e-5f)) {
                                CAPTURE(i, sample.wi.x, sample.wi.y, sample.wi.z);
                                FAIL("Unexpected zero-PDF sample");
                            }
                            ++observed[deltaBin];
                        }
                        continue;
                    }
                    checkSample(bsdf, sample, wo, frame.z, uv, i);
                    ++observed[directionBin(sample.wi, frame)];
                }
                auto expected =
                    integratePdf([&](Vec3 wi) { return bsdf.pdf(wo, wi, frame.z); }, frame);
                const double continuousProbability =
                    std::accumulate(expected.begin(), expected.end(), 0.0) / sampleCount;
                const double residual = 1 - continuousProbability - deltaProbability;
                CAPTURE(continuousProbability, deltaProbability);
                REQUIRE(residual >= -quadratureTolerance);
                expected[rejectedBin] = sampleCount * std::max(0.0, residual);
                expected[deltaBin] = sampleCount * deltaProbability;
                checkChi2(observed, expected);
            }
        }
    }
}

void checkChi2(const PhaseFunction &phase) {
    constexpr struct {
        const char *name;
        Vec3 wo;
    } directions[] = {
        {"+Z", {0, 0, 1}},
        {"-Z", {0, 0, -1}},
        {"oblique", {1, -2, 3}},
        {"near +X", {5, 1, -1}},
    };

    for (const auto &direction : directions) {
        DYNAMIC_SECTION("wo " << direction.name) {
            const Vec3 wo = unit(direction.wo);
            const Frame frame(-wo);
            IndependentSampler rng(21, 17, 0);
            Histogram observed{};
            for (int i = 0; i < sampleCount; ++i) {
                const auto sample = phase.sample(wo, rng);
                const float density = phase.pdf(wo, sample.wi);
                checkDirectionAndPdf(sample.wi, sample.pdf, density, i);
                const float expected = phase.evaluate(wo, sample.wi) / density;
                if (!std::isfinite(sample.weight) || !std::isfinite(expected) ||
                    !close(sample.weight, expected, 5e-4f)) {
                    CAPTURE(i, sample.weight, expected);
                    FAIL("Phase sample weight differs from evaluate / pdf");
                }
                ++observed[directionBin(sample.wi, frame)];
            }
            const auto expected = integratePdf([&](Vec3 wi) { return phase.pdf(wo, wi); }, frame);
            const double probability =
                std::accumulate(expected.begin(), expected.end(), 0.0) / sampleCount;
            CAPTURE(probability);
            REQUIRE(std::abs(probability - 1) < quadratureTolerance);
            checkChi2(observed, expected);
        }
    }
}

} // namespace

TEST_CASE("Non-delta BSDF sampling agrees with its PDF and evaluation", "[bsdf][chi2]") {
    constexpr RGB tint{.25f, .5f, .8f};
    SECTION("Diffuse") {
        checkChi2(DiffuseBSDF(tint));
    }
    SECTION("Diffuse transmission") {
        checkChi2(DiffuseTransmissionBSDF(tint, {.9f, .1f, .3f}));
    }
    SECTION("Conductor") {
        for (float alpha : {.12f, .45f, 1.f}) {
            DYNAMIC_SECTION("alpha " << alpha) {
                const auto masking =
                    alpha == .45f ? SmithMasking::Separable : SmithMasking::Correlated;
                checkChi2(
                    ConductorBSDF({.2f, .9f, 1.1f}, {3.9f, 2.4f, 2.1f}, alpha, masking, tint));
            }
        }
    }
    SECTION("Coated diffuse") {
        for (float roughness : {0.f, .18f, .7f}) {
            DYNAMIC_SECTION("roughness " << roughness) {
                checkChi2(CoatedDiffuseBSDF(tint, roughness));
            }
        }
    }
    SECTION("Plastic") {
        for (float roughness : {0.f, .15f, .65f}) {
            DYNAMIC_SECTION("roughness " << roughness) {
                const PlasticBSDF plastic(tint, {}, 1.5f, roughness, {.5f, 1.f}, .4f, .6f, true);
                // The smooth coat proposes a discrete mirror event one quarter of the time.
                checkChi2(plastic, roughness == 0 ? .25 : 0);
            }
        }
    }
}

TEST_CASE("Phase function sampling agrees with its PDF and evaluation", "[phase][chi2]") {
    SECTION("Isotropic") {
        checkChi2(IsotropicPhase());
    }
    SECTION("Henyey-Greenstein") {
        for (float g : {-.9f, -.45f, 0.f, .45f, .9f}) {
            DYNAMIC_SECTION("g " << g) {
                checkChi2(HenyeyGreensteinPhase(g));
            }
        }
    }
}
