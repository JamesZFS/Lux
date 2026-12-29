#include "integrators/integrator.hpp"
#include "film.hpp"
#include "fixtures.hpp"
#include "render.hpp"
#include <ImfChannelList.h>
#include <ImfInputFile.h>
#include <algorithm>
#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <thread>
#include <type_traits>

using namespace lux;
using Catch::Approx;
using lux::test::TemporaryFile;

namespace {

RenderOptions validationOptions() {
    return {64, int(std::max(1u, std::thread::hardware_concurrency())), 23};
}

std::vector<RGB> readReference(const std::filesystem::path &path, int width, int height) {
    namespace exr = OPENEXR_IMF_NAMESPACE;
    INFO(path.string());
    REQUIRE(std::filesystem::is_regular_file(path));
    exr::InputFile input(path.string().c_str());
    const auto &window = input.header().dataWindow();
    REQUIRE(window.min.x == 0);
    REQUIRE(window.min.y == 0);
    REQUIRE(window.max.x == width - 1);
    REQUIRE(window.max.y == height - 1);

    std::vector<RGB> image(size_t(width) * height);
    exr::FrameBuffer frame;
    size_t offset = 0;
    for (const auto name : {"R", "G", "B"}) {
        REQUIRE(input.header().channels().findChannel(name));
        frame.insert(name, exr::Slice(exr::FLOAT, reinterpret_cast<char *>(image.data()) + offset,
                                      sizeof(RGB), sizeof(RGB) * width));
        offset += sizeof(float);
    }
    input.setFrameBuffer(frame);
    input.readPixels(0, height - 1);
    return image;
}

struct Region {
    int x0, y0, x1, y1;
};

std::array<double, 3> signedDifference(const Film &film, const std::vector<RGB> &reference,
                                       Region region) {
    auto [x0, y0, x1, y1] = region;
    std::array<double, 3> sums{};
    for (int y = y0; y < y1; ++y)
        for (int x = x0; x < x1; ++x) {
            const auto index = size_t(y) * film.width + x;
            const auto &[r, g, b] = film.image[index];
            const auto &expected = reference[index];
            sums[0] += double(r) - expected.r;
            sums[1] += double(g) - expected.g;
            sums[2] += double(b) - expected.b;
        }
    const double pixels = double(x1 - x0) * (y1 - y0);
    for (double &sum : sums)
        sum /= pixels;
    return sums;
}

} // namespace

TEST_CASE("Integrator factory selects a concrete estimator once per render", "[integrator]") {
    static_assert(std::is_abstract_v<Integrator>);
    CHECK(dynamic_cast<NormalIntegrator *>(makeIntegrator("normal").get()) != nullptr);
    CHECK(dynamic_cast<DepthIntegrator *>(makeIntegrator("depth").get()) != nullptr);
    CHECK(dynamic_cast<DirectIntegrator *>(makeIntegrator("direct").get()) != nullptr);
    CHECK(dynamic_cast<SimplePathIntegrator *>(makeIntegrator("simplepath").get()) != nullptr);
    CHECK(dynamic_cast<SimpleVolPathIntegrator *>(makeIntegrator("simplevolpath").get()) !=
          nullptr);
    CHECK_THROWS_AS(makeIntegrator("plain"), std::invalid_argument);
    CHECK(dynamic_cast<PathIntegrator *>(makeIntegrator("path").get()) != nullptr);
    CHECK(dynamic_cast<VolPathIntegrator *>(makeIntegrator("volpath").get()) != nullptr);
    CHECK_THROWS_AS(makeIntegrator("unknown"), std::invalid_argument);
}

TEST_CASE("Diffuse furnace converges to the analytical radiance", "[integrator][furnace]") {
    // All windings point inward. Uniform incident radiance satisfies L = Le + rho * L
    // because the Lambertian cosine integral over the hemisphere equals pi.
    TemporaryFile file;
    std::ofstream(file.path) << R"({
        "resolution": [1, 1],
        "depth": 24,
        "camera": {"origin":[0,0,0],"target":[0,0,1],"up":[0,1,0],"fov":60},
        "materials": {"wall":{"type":"diffuse","reflectance":[0.2,0.35,0.5]}},
        "scene": [{
            "type":"mesh","material":"wall","emission":[0.4,0.7,1.1],
            "positions":[-1,-1,-1, 1,-1,-1, 1,1,-1, -1,1,-1, -1,-1,1, 1,-1,1, 1,1,1, -1,1,1],
            "indices":[0,1,2, 0,2,3, 4,6,5, 4,7,6, 0,3,7, 0,7,4,
                       1,5,6, 1,6,2, 0,4,5, 0,5,1, 3,2,6, 3,6,7]
        }]
    })";
    Scene scene(file.path.string());
    constexpr RGB expected{.4f / (1 - .2f), .7f / (1 - .35f), 1.1f / (1 - .5f)};

    for (std::string_view name : {"simplepath", "path"}) {
        DYNAMIC_SECTION(name) {
            Film film(scene.width, scene.height);
            // Disable roulette so the finite-depth error is a small geometric tail.
            const auto integrator = makeIntegrator(name, {scene.depth, scene.depth + 1});
            render(scene, *integrator, validationOptions(), film);
            const auto [red, green, blue] = film.image.front();
            // The BSDF-only estimate is deterministic in a furnace. NEE and MIS
            // have sampling variance even when every wall has identical radiance.
            const double tolerance = name == "simplepath" ? 1e-6 : .05;
            CHECK(red == Approx(expected.r).epsilon(tolerance));
            CHECK(green == Approx(expected.g).epsilon(tolerance));
            CHECK(blue == Approx(expected.b).epsilon(tolerance));
        }
    }
}

TEST_CASE("Volumetric absoprtion of spherical furnace matches the center radiance",
          "[integrator][medium][furnace]") {
    const auto [radius, extinction, albedo] =
        GENERATE(Catch::Generators::table<float, float, float>({
            {1.25f, .45f, .65f}, // absorption and diffuse interreflection
            {.75f, .9f, 0.f},    // absorption with a black wall
            {2.f, 0.f, .65f},    // lossless medium, ordinary diffuse furnace
        }));
    CAPTURE(radius, extinction, albedo);
    std::vector<float> positions;
    std::vector<size_t> indices;
    float maxRadialError = 0;
    float maxFaceInset = 0;

    // Tessellate a unit octahedron on the sphere and keep every face wound inward.
    const auto subdivide = [&](auto &&self, Vec3 a, Vec3 b, Vec3 c, int levels) -> void {
        if (levels == 0) {
            const Vec3 normal = unit(cross(b - a, c - a));
            maxFaceInset = std::max(maxFaceInset, 1 + dot(a, normal));
            for (const Vec3 vertex : {a * radius, b * radius, c * radius}) {
                maxRadialError = std::max(maxRadialError, std::abs(length(vertex) - radius));
                indices.push_back(positions.size() / 3);
                positions.insert(positions.end(), {vertex.x, vertex.y, vertex.z});
            }
            return;
        }
        const Vec3 ab = unit(a + b), bc = unit(b + c), ca = unit(c + a);
        self(self, a, ab, ca, levels - 1);
        self(self, ab, b, bc, levels - 1);
        self(self, ca, bc, c, levels - 1);
        self(self, ab, bc, ca, levels - 1);
    };
    constexpr std::array<Vec3, 4> equator = {{{1, 0, 0}, {0, 1, 0}, {-1, 0, 0}, {0, -1, 0}}};
    for (size_t i = 0; i < equator.size(); ++i) {
        const Vec3 a = equator[i], b = equator[(i + 1) % equator.size()];
        subdivide(subdivide, {0, 0, 1}, b, a, 5);
        subdivide(subdivide, {0, 0, -1}, a, b, 5);
    }

    CHECK(maxRadialError <= 2e-6f * radius);
    // Projected vertices lie on the sphere, but the planar faces still cut inside it.
    CHECK(maxFaceInset <= .003f);

    auto fixture = nlohmann::json::parse(R"({
        "resolution":[1,1],
        "camera":{"origin":[0,0,0],"target":[0,0,1],"up":[0,1,0],"fov":60,"medium":"absorber"},
        "materials":{"wall":{"type":"diffuse"}},
        "media":{"absorber":{"type":"homogeneous","albedo":0}},
        "scene":[{"type":"mesh","material":"wall","exterior":"absorber"}]
    })");
    fixture["materials"]["wall"]["reflectance"] = albedo;
    fixture["media"]["absorber"]["mu_t"] = extinction;
    auto &wall = fixture["scene"][0];
    wall["emission"] = 1;
    wall["positions"] = positions;
    wall["indices"] = indices;
    TemporaryFile file;
    std::ofstream(file.path) << fixture;
    const Scene scene(file.path.string());
    REQUIRE(scene.cameraMedium != nullptr);

    const double opticalDiameter = 2.0 * extinction * radius;
    const double chordTransmittance =
        opticalDiameter == 0 ? 1
                             : 2 * (1 - (1 + opticalDiameter) * std::exp(-opticalDiameter)) /
                                   (opticalDiameter * opticalDiameter);
    const double expected = std::exp(-0.5 * opticalDiameter) / (1 - albedo * chordTransmittance);

    // At depth 24 the remaining geometric tail is negligible. Disable roulette
    // to separate free-flight and MIS variance from roulette variance.
    constexpr Settings settings{24, 25};
    // The vacuum limit has no free-flight variance.
    const int samples = extinction == 0 ? 1 << 12 : 1 << 17;
    const Ray centerRay{{0, 0, 0}, unit({.2f, .3f, 1.f})};
    for (std::string_view name : {"simplevolpath", "volpath"}) {
        DYNAMIC_SECTION(name) {
            const auto integrator = makeIntegrator(name, settings);
            IndependentSampler rng(43, 0, 0);
            std::array<double, 3> sum{};
            for (int i = 0; i < samples; ++i) {
                const auto [r, g, b] = integrator->radiance(scene, centerRay, rng);
                sum[0] += r;
                sum[1] += g;
                sum[2] += b;
            }
            // Allow for Monte Carlo error and the small tessellation error.
            for (const double channel : sum)
                CHECK(channel / samples == Approx(expected).margin(.009));
        }
    }
}

TEST_CASE("Sphere and point lights illuminate the plane at fixed flux",
          "[integrator][sphere-light]") {
    const std::filesystem::path folder = "scenes/sphere-above-plane";
    std::ifstream input(folder / "scene.lux");
    REQUIRE(input);
    const auto original = nlohmann::json::parse(input);
    const int width = original.at("resolution").at(0), height = original.at("resolution").at(1);
    const auto reference = readReference(folder / "reference.exr", width, height);
    constexpr double tolerance = 5e-4;

    for (float radius : {.1f, .5f, 0.f}) {
        for (std::string_view name : {"direct", "simplepath", "path"}) {
            // A continuous BSDF direction has zero probability of hitting a point light.
            if (radius == 0 && name == "simplepath")
                continue;
            DYNAMIC_SECTION(name << " radius " << radius) {
                auto fixture = original;
                auto &objects = fixture.at("scene");
                auto emitter = std::ranges::find_if(
                    objects, [](const auto &object) { return object.at("type") == "sphere"; });
                REQUIRE(emitter != objects.end());
                if (radius > 0) {
                    (*emitter)["radius"] = radius;
                } else {
                    // Keep the sphere's center and total flux for the ideal point emitter.
                    *emitter = {{"type", "pointLight"},
                                {"position", emitter->at("center")},
                                {"power", emitter->at("power")}};
                }
                TemporaryFile file;
                std::ofstream(file.path) << fixture;
                const Scene scene(file.path.string());
                Film film(width, height);
                const auto integrator = makeIntegrator(name, {scene.depth});
                render(scene, *integrator, validationOptions(), film);

                // Check four regions of the lower half, which excludes the visible emitter.
                // Separate regional and channel means prevent cancellation across the image.
                for (int row = 0; row < 2; ++row)
                    for (int column = 0; column < 2; ++column) {
                        const int x0 = column * width / 2, x1 = (column + 1) * width / 2;
                        const int y0 = (row + 2) * height / 4, y1 = (row + 3) * height / 4;
                        const auto delta = signedDifference(film, reference, {x0, y0, x1, y1});
                        CAPTURE(row, column, delta[0], delta[1], delta[2]);
                        for (double channel : delta)
                            CHECK(std::abs(channel) < tolerance);
                    }
            }
        }
    }
}

TEST_CASE("Path integrator agrees with Cornell box and Bathroom references",
          "[integrator][reference-suite]") {
    constexpr double tolerance = 5e-4;
    for (std::string_view name : {"cbox", "bathroom"}) {
        DYNAMIC_SECTION(name) {
            const auto folder = std::filesystem::path("scenes") / name;
            const Scene scene((folder / "scene.lux").string());
            REQUIRE(scene.width == 1024);
            REQUIRE(scene.height == 1024);
            const auto reference =
                readReference(folder / "reference.exr", scene.width, scene.height);
            Film film(scene.width, scene.height);
            const PathIntegrator integrator({scene.depth});
            render(scene, integrator, validationOptions(), film);
            const auto delta = signedDifference(film, reference, {0, 0, scene.width, scene.height});
            const double mean = (delta[0] + delta[1] + delta[2]) / 3;
            CAPTURE(delta[0], delta[1], delta[2], mean);
            CHECK(std::abs(mean) < tolerance);
        }
    }
}

TEST_CASE("Concentric cloud renders agree for homogeneous boundaries and VDB density",
          "[integrator][medium][cloud-concentric]") {
    const std::filesystem::path folder = "scenes/cloud-concentric";
    const Scene homogeneous((folder / "scene.lux").string());
    const Scene heterogeneous((folder / "heterogeneous.lux").string());
    REQUIRE(homogeneous.width == heterogeneous.width);
    REQUIRE(homogeneous.height == heterogeneous.height);
    REQUIRE(homogeneous.depth == heterogeneous.depth);

    constexpr int width = 160, height = 90;
    Film expected(width, height), actual(width, height);
    auto options = validationOptions();
    options.spp = 256;
    const VolPathIntegrator integrator({homogeneous.depth});
    render(homogeneous, integrator, options, expected);
    render(heterogeneous, integrator, options, actual);

    // Check regional means to resolve the core and shell while averaging out sampling noise.
    // The VDB interpolates across the core boundary, so the two density fields differ there.
    constexpr int tileWidth = 20, tileHeight = 15;
    for (int y = 0; y < height; y += tileHeight)
        for (int x = 0; x < width; x += tileWidth) {
            const auto delta =
                signedDifference(actual, expected.image, {x, y, x + tileWidth, y + tileHeight});
            CAPTURE(x, y, delta[0], delta[1], delta[2]);
            for (double channel : delta)
                CHECK(std::abs(channel) < .004);
        }
}
