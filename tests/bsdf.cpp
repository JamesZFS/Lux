#include "bsdf.hpp"
#include "fixtures.hpp"
#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

using namespace lux;
using Catch::Approx;
using lux::test::FixedSampler;

namespace {

constexpr RGB tint{.25f, .5f, 1};
constexpr Vec3 z{0, 0, 1};

} // namespace

TEST_CASE("DiffuseBSDF returns RGB albedo after cosine sampling", "[bsdf]") {
    DiffuseBSDF diffuse(tint);
    FixedSampler rng;
    const BSDF &b = diffuse;
    CHECK_FALSE(b.delta());
    auto s = b.sample(z, z, true, rng);
    CHECK(s.weight == tint);
    CHECK(s.pdf == Approx(b.pdf(z, s.wi, z)));
    CHECK((b.evaluate(z, s.wi, z) * s.wi.z / s.pdf).g == Approx(tint.g));
    CHECK(b.evaluate(z, -z, z) == RGB{});
    CHECK(b.pdf(z, -z, z) == 0);
}

TEST_CASE("MirrorBSDF preserves tint at a discrete reflection", "[bsdf]") {
    MirrorBSDF mirror(tint);
    FixedSampler rng;
    auto s = mirror.sample(unit({1, 0, 1}), z, true, rng);
    CHECK(length(s.wi - unit({-1, 0, 1})) < 1e-5);
    CHECK(s.weight == tint);
    CHECK(s.pdf == 0);
    CHECK(mirror.delta());
    CHECK_FALSE(s.transmission);
}

TEST_CASE("DielectricBSDF samples reflection, refraction and total internal reflection", "[bsdf]") {
    DielectricBSDF glass(tint, 1.5f);
    FixedSampler rng;
    auto s = glass.sample(z, z, true, rng);
    CHECK(s.transmission);
    CHECK(s.wi.z == Approx(-1));
    CHECK(s.weight.r == Approx(.25 / 2.25));
    CHECK(s.weight.b == Approx(1. / 2.25));
    auto tir = glass.sample(unit({2, 0, 1}), z, false, rng);
    CHECK_FALSE(tir.transmission);
    CHECK(tir.weight == tint);
    rng.value = 0;
    CHECK_FALSE(glass.sample(z, z, true, rng).transmission);
}

TEST_CASE("ConductorBSDF matches normal-incidence Fresnel and rejects invalid roughness",
          "[bsdf]") {
    const RGB index = RGB::gray(2);
    const RGB absorption = RGB::gray(3);
    ConductorBSDF conductor(index, absorption, .5f);
    // F(0) = ((eta-1)^2 + k^2) / ((eta+1)^2 + k^2).
    CHECK(conductor.evaluate(z, z, z).r == Approx((10.f / 18.f) / pi));
    CHECK(conductor.pdf(z, z, z) == Approx(1 / pi));
    CHECK(conductor.evaluate(z, -z, z) == RGB{});
    CHECK_THROWS_AS(ConductorBSDF(index, absorption, -.01f), std::invalid_argument);
    const ConductorBSDF smooth(index, absorption, 0);
    FixedSampler fixed;
    CHECK(smooth.delta());
    CHECK(smooth.sample(z, z, true, fixed).weight.r == Approx(10.f / 18.f));
}

TEST_CASE("ConductorBSDF visible-normal samples agree with evaluation", "[bsdf]") {
    ConductorBSDF conductor({.2f, .9f, 1.1f}, {3.9f, 2.4f, 2.1f}, .1f);
    IndependentSampler sampler(1, 2, 3);
    Vec3 wo = unit({1, 0, .4f});
    unsigned reflected = 0;
    for (int i = 0; i < 1000; ++i) {
        auto scattering = conductor.sample(wo, z, true, sampler);
        if (scattering.pdf == 0)
            continue;
        ++reflected;
        CHECK(length(scattering.wi) == Approx(1));
        CHECK(scattering.wi.z > 0);
        CHECK(scattering.weight.finite());
        CHECK(scattering.pdf == Approx(conductor.pdf(wo, scattering.wi, z)));
        CHECK(scattering.weight.r == Approx(conductor.evaluate(wo, scattering.wi, z).r *
                                            scattering.wi.z / scattering.pdf));
    }
    CHECK(reflected > 900);
}

TEST_CASE("Coated diffuse and diffuse transmission share sampling and evaluation densities",
          "[bsdf]") {
    CoatedDiffuseBSDF coat(tint, .25f);
    DiffuseTransmissionBSDF sheet(tint, RGB::gray(.2f));
    IndependentSampler rng(21, 0, 0);
    for (const BSDF *bsdf : std::array<const BSDF *, 2>{&coat, &sheet}) {
        for (int i = 0; i < 128; i++) {
            auto sample = bsdf->sample(z, z, true, rng);
            if (!sample.pdf)
                continue;
            CHECK(sample.pdf == Approx(bsdf->pdf(z, sample.wi, z)));
            CHECK(sample.transmission == (sample.wi.z < 0));
            auto expected = bsdf->evaluate(z, sample.wi, z) * (std::abs(sample.wi.z) / sample.pdf);
            CHECK(sample.weight.r == Approx(expected.r));
            CHECK(sample.weight.b == Approx(expected.b));
        }
    }
}

TEST_CASE("Conductor supports separable and correlated Smith masking with the same PDF", "[bsdf]") {
    const auto index = RGB{.2f, .9f, 1.1f}, k = RGB{3.9f, 2.45f, 2.14f};
    const ConductorBSDF correlated(index, k, .25f);
    const ConductorBSDF separable(index, k, .25f, SmithMasking::Separable);
    const Vec3 wo{std::sqrt(.96f), 0, .2f};
    const Vec3 wi{-std::sqrt(.91f), 0, .3f};
    auto lambda = [](float cosTheta) {
        const double tangent2 = 1.0 / (cosTheta * cosTheta) - 1;
        return (std::sqrt(1 + .25 * .25 * tangent2) - 1) / 2;
    };
    auto lo = lambda(wo.z), li = lambda(wi.z);
    const auto expected = (1 + lo + li) / ((1 + lo) * (1 + li));
    CHECK(separable.evaluate(wo, wi, z).r / correlated.evaluate(wo, wi, z).r == Approx(expected));
    CHECK(separable.pdf(wo, wi, z) == correlated.pdf(wo, wi, z));
    IndependentSampler rng(19, 0, 0);
    for (int i = 0; i < 128; ++i) {
        auto sample = separable.sample(wo, z, true, rng);
        if (sample.pdf > 0) {
            CHECK(sample.pdf == Approx(separable.pdf(wo, sample.wi, z)));
            CHECK(sample.weight.r ==
                  Approx(separable.evaluate(wo, sample.wi, z).r * sample.wi.z / sample.pdf));
        }
    }
}

TEST_CASE("Thin dielectric sums repeated reflections without bending transmission", "[bsdf]") {
    ThinDielectricBSDF sheet(1.5f);
    FixedSampler rng;
    rng.value = .07f;
    CHECK_FALSE(sheet.sample(z, z, true, rng).transmission);
    rng.value = .08f;
    const auto transmitted = sheet.sample(z, z, true, rng);
    CHECK(transmitted.transmission);
    CHECK(transmitted.wi.z == Approx(-1));
    CHECK(transmitted.weight.r == Approx(1));
}

TEST_CASE("Plastic layer uses the same mixture density for sampling and MIS", "[bsdf]") {
    const PlasticBSDF plastic(RGB::gray(.5f), {}, 1.5f, .1f, {.5f, 1.f}, .4f, .6f, true);
    IndependentSampler rng(23, 1, 0);
    for (int i = 0; i < 128; ++i) {
        const auto sample = plastic.sample(z, z, true, rng);
        if (sample.pdf > 0) {
            CHECK(sample.pdf == Approx(plastic.pdf(z, sample.wi, z)));
            CHECK(sample.weight.r ==
                  Approx(plastic.evaluate(z, sample.wi, z).r * sample.wi.z / sample.pdf));
        }
    }
}
