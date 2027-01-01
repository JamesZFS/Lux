#include "medium.hpp"
#include "fixtures.hpp"
#include "integrators/integrator.hpp"
#include "volume_grid.hpp"
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <fstream>
#include <nanovdb/io/IO.h>
#include <nanovdb/tools/CreateNanoGrid.h>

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
    REQUIRE(scene.integrator == "volpath");
    CHECK(scene.cameraMedium == nullptr);
    const RGB shadow = scene.shadowTransmittance<true>(
        EmitterRecord{{0, 0, 1}, RGB::gray(1), 0, {{0, 0, -3}, {0, 0, 6}, 1}}, nullptr, fixed);
    CHECK(shadow.r == Approx(std::exp(-.2)).margin(1e-6));
    CHECK(shadow.g == Approx(std::exp(-.6)).margin(1e-6));
    CHECK(shadow.b == Approx(std::exp(-1.4)).margin(1e-6));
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

TEST_CASE("Volume next-event estimation includes the shadow segment to a point light",
          "[integrator][medium]") {
    TemporaryFile file;
    std::ofstream(file.path) << R"({
        "resolution":[1,1],"materials":{},
        "camera":{"origin":[0,0,0],"target":[0,0,1],"up":[0,1,0],"fov":60,"medium":"fog"},
        "media":{"fog":{"type":"homogeneous","mu_t":0.7,"albedo":0.8}},
        "scene":[{"type":"pointLight","position":[1,0,0],"intensity":1}]
    })";
    const Scene scene(file.path.string());
    const auto integrator = makeIntegrator("volpath", {1});
    IndependentSampler rng(19, 0, 0);
    constexpr int samples = 65536;
    double actual = 0;
    for (int i = 0; i < samples; ++i)
        actual += integrator->radiance(scene, {{0, 0, 0}, {0, 0, 1}}, rng).r;

    double expected = 0;
    constexpr double step = 0.002;
    for (int i = 0; i < 10000; ++i) {
        const double t = (i + 0.5) * step;
        const double distanceSquared = 1 + t * t;
        expected += step * (0.7 * 0.8) * std::exp(-0.7 * (t + std::sqrt(distanceSquared))) /
                    (4 * pi * distanceSquared);
    }
    CHECK(actual / samples == Approx(expected).margin(0.00015));
}

TEST_CASE("Straight-through boundaries retain the last scattering vertex for MIS",
          "[integrator][medium]") {
    TemporaryFile file;
    std::ofstream(file.path) << R"({
        "resolution":[1,1],"environment":1,
        "camera":{"origin":[0,0,0.5],"target":[0,0,0],"up":[0,1,0],"fov":60},
        "materials":{
            "floor":{"type":"diffuse","reflectance":1},
            "light":{"type":"diffuse","reflectance":0},
            "null":{"type":"null"},"sheet":{"type":"thinDielectric","eta":1.5}
        },
        "media":{"slab":{"type":"homogeneous","mu_t":0.9,"albedo":0}},
        "scene":[
            {"type":"mesh","material":"floor","positions":[-1,-1,0,1,-1,0,1,1,0,-1,1,0],"indices":[0,1,2,0,2,3]},
            {"type":"mesh","material":"null","exterior":"slab","positions":[-100,-100,1,100,-100,1,100,100,1,-100,100,1],"indices":[0,1,2,0,2,3]},
            {"type":"mesh","material":"sheet","interior":"slab","positions":[-100,-100,2,100,-100,2,100,100,2,-100,100,2],"indices":[0,1,2,0,2,3]},
            {"type":"sphere","material":"light","center":[0,0,4],"radius":1,"emission":16}
        ]
    })";
    const Scene scene(file.path.string());
    const ThinDielectricBSDF sheet(1.5f);
    double expected = 0;
    constexpr int steps = 100000;
    const float sphereConeCosine = std::sqrt(1 - 1.f / 16);
    for (int i = 0; i < steps; ++i) {
        const float cosine = (i + 0.5f) / steps;
        const float incidentRadiance = cosine >= sphereConeCosine ? 16.f : 1.f;
        const double transmittance = std::exp(-0.9 / cosine);
        expected += 2 * cosine * sheet.straightThroughTransmittance(cosine).r * incidentRadiance *
                    transmittance / steps;
    }
    // The finite sheet misses less than 0.04% of the cosine-weighted hemisphere.
    const auto integrator = makeIntegrator("volpath", {1});
    IndependentSampler rng(31, 0, 0);
    constexpr int samples = 65536;
    double actual = 0;
    for (int i = 0; i < samples; ++i)
        actual += integrator->radiance(scene, {{0, 0, 0.5f}, {0, 0, -1}}, rng).r;
    CHECK(actual / samples == Approx(expected).margin(0.007));
}

TEST_CASE("VDB tracking agrees with analytic transmittance in a linear density ramp", "[medium]") {
    TemporaryFile file;
    file.path += ".nvdb";
    nanovdb::tools::build::Grid<float> density(0.f, "density", nanovdb::GridClass::FogVolume);
    auto voxel = density.getAccessor();
    for (int x = -1; x <= 21; ++x)
        for (int y = 0; y <= 1; ++y)
            for (int z = 0; z <= 1; ++z)
                voxel.setValue(nanovdb::Coord(x, y, z), .025f * (x + 1));
    auto grid = nanovdb::tools::createNanoGrid(density);
    writeFloatGrid(file.path, grid);

    const auto phase = std::make_shared<IsotropicPhase>();
    const RGB mu_t{.1f, .4f, 0}, albedo{.2f, .75f, 1};
    const Ray ray{{0, .5f, .5f}, {1, 0, 0}};
    const Ray reverse{ray.at(20), -ray.direction};
    const RGB expected{float(std::exp(-.55)), float(std::exp(-2.2)), 1};
    CHECK_THROWS_AS(VdbMedium(file.path, "density", mu_t, albedo, phase, .99),
                    std::invalid_argument);
    for (const double scale : {1., 2.5}) {
        CAPTURE(scale);
        const VdbMedium medium(file.path, "density", mu_t, albedo, phase, scale);
        const auto coefficients = medium.lookup({12.5f, .5f, .5f});
        CHECK(coefficients.mu_t.g == Approx(.135));
        CHECK(coefficients.mu_n.g == Approx(.17 * scale - .135));
        IndependentSampler rng(21, 0, 0);
        CHECK(medium.estimateTransmittance({{0, 2, 0}, {1, 0, 0}}, infinity, rng,
                                           TransmittanceEstimator::RatioTracking) == RGB::gray(1));
        constexpr int samples = 100000;
        RGB ratio, binary, escaped, scattered;
        for (int i = 0; i < samples; ++i) {
            ratio +=
                medium.estimateTransmittance(ray, 20, rng, TransmittanceEstimator::RatioTracking);
            binary +=
                medium.estimateTransmittance(reverse, 20, rng, TransmittanceEstimator::TrackLength);
            const auto flight = medium.sampleFreeFlight(ray, 20, rng);
            (flight.scattered ? scattered : escaped) += flight.weight;
        }
        for (const auto mean : {ratio / samples, binary / samples, escaped / samples}) {
            CHECK(mean.r == Approx(expected.r).margin(.014));
            CHECK(mean.g == Approx(expected.g).margin(.014));
            CHECK(mean.b == Approx(1).margin(.014));
        }
        CHECK(scattered.r / samples == Approx(albedo.r * (1 - expected.r)).margin(.014));
        CHECK(scattered.g / samples == Approx(albedo.g * (1 - expected.g)).margin(.014));
        CHECK(scattered.b == 0);
    }
}

TEST_CASE("VDB tracking crosses cell corners and respects the ray limit", "[medium]") {
    TemporaryFile file;
    file.path += ".nvdb";
    nanovdb::tools::build::Grid<float> density(0.f, "density", nanovdb::GridClass::FogVolume);
    auto voxel = density.getAccessor();
    for (int z = 0; z <= 16; ++z)
        for (int y = 0; y <= 16; ++y)
            for (int x = 0; x <= 16; ++x)
                voxel.setValue(nanovdb::Coord(x, y, z), 1);
    auto grid = nanovdb::tools::createNanoGrid(density);
    writeFloatGrid(file.path, grid);

    const VdbMedium medium(file.path, "density", RGB::gray(1), RGB::gray(1),
                           std::make_shared<IsotropicPhase>());
    FixedSampler rng;
    rng.value = .9f;
    const Vec3 direction = unit({-1, -1, -1});
    const Ray fromBoundary{{17, 17, 17}, direction};
    const double sampleDistance = -std::log1p(-double(rng.value));
    const double expected = -1.0 / direction.x + sampleDistance;

    const auto scattered = medium.sampleFreeFlight(fromBoundary, infinity, rng);
    REQUIRE(scattered.scattered);
    CHECK(scattered.distance == Approx(expected));
    CHECK(scattered.weight == RGB::gray(1));
    CHECK_FALSE(medium.sampleFreeFlight(fromBoundary, float(expected - .1), rng).scattered);

    const auto fromCorner = medium.sampleFreeFlight({{16, 16, 16}, direction}, infinity, rng);
    REQUIRE(fromCorner.scattered);
    CHECK(fromCorner.distance == Approx(sampleDistance));
}

TEST_CASE("A constant-temperature absorber integrates its blackbody source", "[medium]") {
    TemporaryFile file;
    file.path += ".nvdb";
    using Grid = nanovdb::tools::build::Grid<float>;
    Grid density(0.f, "density", nanovdb::GridClass::FogVolume);
    Grid temperature(0.f, "temperature", nanovdb::GridClass::FogVolume);
    auto densityVoxel = density.getAccessor();
    auto temperatureVoxel = temperature.getAccessor();
    for (int z = -1; z <= 3; ++z)
        for (int y = -1; y <= 3; ++y)
            for (int x = -1; x <= 3; ++x) {
                densityVoxel.setValue({x, y, z}, 1.f);
                temperatureVoxel.setValue({x, y, z}, 2600.f);
            }
    auto densityHandle = nanovdb::tools::createNanoGrid(density);
    auto temperatureHandle = nanovdb::tools::createNanoGrid(temperature);
    writeFloatGrid(file.path, densityHandle);
    writeFloatGrid(file.path, temperatureHandle, true);
    REQUIRE(nanovdb::io::readGridMetaData(file.path.string()).size() == 2);

    const VdbMedium medium(file.path, "density", RGB::gray(.8f), {},
                           std::make_shared<IsotropicPhase>(), 2.5, TemperatureEmission{});
    REQUIRE(medium.emits());
    const Ray ray{{.5f, .5f, .5f}, {1, 0, 0}};
    const RGB source = medium.emission(ray.origin);
    REQUIRE(source.r > source.g);
    REQUIRE(source.g > source.b);
    IndependentSampler rng(117, 0, 0);
    constexpr int samples = 24000;
    const double expected = source.r / .8 * -std::expm1(-.8 * 2);
    for (const auto method : {FlightEmission::Point, FlightEmission::Line}) {
        double mean = 0;
        for (int i = 0; i < samples; ++i)
            mean += medium.sampleFreeFlight(ray, 2, rng, method).emission.r;
        CHECK(mean / samples == Approx(expected).epsilon(.02));
    }
    CHECK(medium.sampleFreeFlight(ray, 2, rng, FlightEmission::None).emission == RGB{});
    CHECK(medium.emissionPositionPdf(medium.sampleEmissionPosition(rng)) > 0);
    CHECK(medium.emissionPositionPdf({20, 20, 20}) == 0);
    double totalMass = 0;
    for (float z : {0.f, 4.f})
        for (float y : {0.f, 4.f})
            for (float x : {0.f, 4.f})
                totalMass += 64 * medium.emissionPositionPdf({x, y, z});
    CHECK(totalMass == Approx(1));
    // The ray crosses a cell face at x = 2 and leaves the proposal box at x = 6.
    const double inside = 1.5, outside = 5.5;
    const double expectedPdf =
        (medium.emissionPositionPdf(ray.origin) * std::pow(inside, 3) +
         medium.emissionPositionPdf(ray.at(3)) * (std::pow(outside, 3) - std::pow(inside, 3))) /
        3;
    CHECK(medium.emissionDirectionPdf(ray) == Approx(expectedPdf));
    CHECK_FALSE(medium.emissionInterval({{0, 20, 20}, {1, 0, 0}}));

    TemperatureEmission transparentTemperature;
    transparentTemperature.mu_e = RGB::gray(.8f);
    const VdbMedium transparent(file.path, "density", {}, {}, std::make_shared<IsotropicPhase>(), 1,
                                transparentTemperature);
    REQUIRE(transparent.emits());
    for (const auto method : {FlightEmission::Point, FlightEmission::Line}) {
        double mean = 0;
        for (int i = 0; i < samples; ++i)
            mean += transparent.sampleFreeFlight(ray, 2, rng, method).emission.r;
        CHECK(mean / samples == Approx(source.r * 2).epsilon(.02));
    }
}
