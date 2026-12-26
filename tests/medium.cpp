#include "medium.hpp"
#include "fixtures.hpp"
#include "integrator.hpp"
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <fstream>

using namespace lux;
using Catch::Approx;
using lux::test::FixedSampler;
using lux::test::TemporaryFile;

TEST_CASE("Homogeneous RGB free flights use mixture densities and escape masses", "[medium]") {
    const auto phase = std::make_shared<IsotropicPhase>();
    const HomogeneousMedium medium({1, 2, 4}, {.5f, .25f, .125f}, phase);
    const auto coefficients = medium.lookup({});
    CHECK(coefficients.mu_t == RGB{1, 2, 4});
    CHECK(coefficients.mu_s == RGB::gray(.5f));
    CHECK(coefficients.mu_n == RGB{});
    CHECK_THROWS_AS(HomogeneousMedium(RGB::gray(1), {1.1f, 0, 0}, phase), std::invalid_argument);

    FixedSampler rng;
    rng.value = .25f;
    const auto scatter = medium.sampleFreeFlight({}, 1, rng);
    REQUIRE(scatter.scattered);
    CHECK(scatter.distance == Approx(-std::log(.75)));
    const auto t = medium.transmittance(scatter.distance);
    const double pdf = (t.r + 2 * t.g + 4 * t.b) / 3;
    CHECK(scatter.weight.r == Approx(.5 * t.r / pdf));
    CHECK(scatter.weight.g == Approx(.5 * t.g / pdf));
    CHECK(scatter.weight.b == Approx(.5 * t.b / pdf));

    const auto escape = medium.sampleFreeFlight({}, .1f, rng);
    REQUIRE_FALSE(escape.scattered);
    const double meanT = (std::exp(-.1) + std::exp(-.2) + std::exp(-.4)) / 3;
    CHECK(escape.weight.r == Approx(std::exp(-.1) / meanT));
    CHECK(escape.weight.b == Approx(std::exp(-.4) / meanT));

    const HomogeneousMedium transparentChannel({1, 0, 4}, {}, phase);
    CHECK(transparentChannel.transmittance(infinity) == RGB{0, 1, 0});
    rng.value = .5f;
    const auto infiniteEscape = transparentChannel.sampleFreeFlight({}, infinity, rng);
    CHECK_FALSE(infiniteEscape.scattered);
    CHECK(infiniteEscape.weight == RGB{0, 3, 0});
}

TEST_CASE("Phase functions sample the forward direction with the configured asymmetry", "[phase]") {
    const IsotropicPhase isotropic;
    const Vec3 wo{0, 0, -1};
    CHECK(isotropic.evaluate(wo, {1, 0, 0}) == Approx(1 / (4 * pi)));
    CHECK_THROWS_AS(HenyeyGreensteinPhase(1), std::invalid_argument);
    for (float asymmetry : {-.65f, 0.f, .65f}) {
        const HenyeyGreensteinPhase phase(asymmetry);
        IndependentSampler rng(19, 1, 0);
        double mean = 0;
        constexpr int samples = 10000;
        for (int i = 0; i < samples; ++i) {
            const auto sample = phase.sample(wo, rng);
            CHECK(sample.pdf == Approx(phase.evaluate(wo, sample.wi)));
            CHECK(sample.weight == 1);
            mean += dot(-wo, sample.wi);
        }
        CHECK(mean / samples == Approx(asymmetry).margin(.02));
    }
}

TEST_CASE("An index-matched boundary preserves direction and does not consume path depth",
          "[integrator][medium]") {
    const NullBSDF boundary;
    FixedSampler fixed;
    const auto sample = boundary.sample({0, 0, -1}, {0, 0, 1}, true, fixed);
    CHECK(boundary.delta());
    CHECK(sample.transmission);
    CHECK(sample.wi.z == 1);
    CHECK(sample.weight == RGB::gray(1));

    TemporaryFile file;
    std::ofstream(file.path) << R"({
        "resolution":[1,1],"environment":[1,1,1],
        "camera":{"origin":[0,0,-3],"target":[0,0,0],"up":[0,1,0],"fov":60},
        "materials":{"boundary":{"type":"null"}},
        "phases":{"uniform":{"type":"isotropic"}},
        "media":{"absorber":{"type":"homogeneous","phase":"uniform","mu_t":[0.1,0.3,0.7],"albedo":0}},
        "scene":[{"type":"sphere","center":[0,0,0],"radius":1,"material":"boundary","interior":"absorber"}]
    })";
    const Scene scene(file.path.string());
    REQUIRE(scene.integrator == "simplevolpath");
    CHECK(scene.cameraMedium == nullptr);
    const auto integrator = makeIntegrator("simplevolpath", {0});
    IndependentSampler rng(24, 0, 0);
    RGB sum{};
    constexpr int samples = 65536;
    for (int i = 0; i < samples; ++i)
        sum += integrator->radiance(scene, {{0, 0, -3}, {0, 0, 1}}, rng);
    const auto radiance = sum / samples;
    CHECK(radiance.r == Approx(std::exp(-.2)).margin(.008));
    CHECK(radiance.g == Approx(std::exp(-.6)).margin(.008));
    CHECK(radiance.b == Approx(std::exp(-1.4)).margin(.008));
}
