#include "bsdf.hpp"
#include "film.hpp"
#include "scene.hpp"
#include <ImfInputFile.h>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <filesystem>
#include <fstream>
using namespace vr;
using Catch::Approx;

namespace {

constexpr RGB tint{.25f, .5f, 1};
constexpr Vec3 z{0, 0, 1};

struct Fixed : Sampler {
    float value = .8f;

    float next() override { return value; }
};

struct Temporary {
    std::filesystem::path path =
        std::filesystem::temp_directory_path() /
        ("vr-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));

    ~Temporary() {
        std::error_code ec;
        std::filesystem::remove(path, ec);
    }
};

} // namespace

TEST_CASE("RGB multiplies channels independently and detects invalid samples", "[rgb]") {
    RGB c = tint * RGB{4, 1, 0};
    CHECK(c == RGB{1, .5f, 0});
    c += RGB{0, 0, 4};
    CHECK(c.maxChannel() == 4);
    CHECK(c.finite());
    c /= 2;
    CHECK(c == RGB{.5f, .25f, 2});
    CHECK_FALSE((RGB{1, infinity, 0}.finite()));
}

TEST_CASE("DiffuseBSDF returns RGB albedo after cosine sampling", "[bsdf]") {
    DiffuseBSDF diffuse(tint);
    Fixed rng;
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
    Fixed rng;
    auto s = mirror.sample(unit({1, 0, 1}), z, true, rng);
    CHECK(length(s.wi - unit({-1, 0, 1})) < 1e-5);
    CHECK(s.weight == tint);
    CHECK(s.pdf == 0);
    CHECK(mirror.delta());
    CHECK_FALSE(s.transmission);
}

TEST_CASE("DielectricBSDF samples reflection, refraction and total internal reflection", "[bsdf]") {
    DielectricBSDF glass(tint, 1.5f);
    Fixed rng;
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

TEST_CASE("Pixel accumulates distinct HDR channel means", "[film]") {
    Pixel p;
    p.add({1, 0, 5});
    p.add({0, 2, 1});
    CHECK(p.mean(2) == RGB{.5f, 1, 3});
}

TEST_CASE("Film writes interleaved full precision linear EXR channels", "[film]") {
    Temporary temp;
    Film f(2, 2);
    f.image = {{1, 2, 4}, {.25f, .5f, .75f}, {3, 0, 1}, {0, 1, 0}};
    f.save(temp.path.string());
    namespace exr = OPENEXR_IMF_NAMESPACE;
    exr::InputFile input(temp.path.string().c_str());
    exr::FrameBuffer frame;
    float channels[3][4]{};
    int i = 0;
    for (auto name : {"R", "G", "B"})
        frame.insert(name, exr::Slice(exr::FLOAT, reinterpret_cast<char *>(channels[i++]),
                                      sizeof(float), 2 * sizeof(float)));
    input.setFrameBuffer(frame);
    input.readPixels(0, 1);
    for (int j = 0; j < 4; j++)
        CHECK(f.image[j] == RGB{channels[0][j], channels[1][j], channels[2][j]});
}

TEST_CASE("Area light stores RGB emission and a normalized face normal", "[light]") {
    Scene scene("scenes/cbox.json");
    REQUIRE(scene.lights.size() == 2);
    for (const auto &light : scene.lights) {
        CHECK(light.kind == Light::Area);
        CHECK(light.intensity == RGB{17, 12, 4});
        CHECK(light.area == Approx(.47 * .38 / 2));
        CHECK(light.normal.y == Approx(-1));
    }
}

TEST_CASE("Mesh resolves triangle indices and RGB material", "[mesh]") {
    Scene scene("scenes/cbox.json");
    Hit h;
    REQUIRE(scene.intersect({{-.8f, 1, 0}, {-1, 0, 0}}, h));
    REQUIRE(h.mesh);
    REQUIRE(h.mesh->triangles.size() == 2);
    auto [a, b, c] = h.mesh->triangles[0];
    CHECK(a == 0);
    CHECK(b == 1);
    CHECK(c == 2);
    CHECK(h.mesh->material->evaluate(z, z, z) == RGB{.63f, .065f, .05f} / pi);
}

TEST_CASE("Hit interpolates vertex attributes at the wall center", "[hit]") {
    Scene scene("scenes/cbox.json");
    Hit h;
    REQUIRE(scene.intersect({{-.8f, 1, 0}, {-1, 0, 0}}, h));
    CHECK(h.distance == Approx(.2));
    CHECK(h.position.x == Approx(-1));
    CHECK(h.uv.x == Approx(.5));
    CHECK(h.uv.y == Approx(.5));
    CHECK(dot(h.shadingNormal, h.geometricNormal) == Approx(1));
}

TEST_CASE("Scene limits occlusion to the ray segment", "[scene]") {
    Scene scene("scenes/cbox.json");
    Ray ray{{-.8f, 1, 0}, {-1, 0, 0}};
    CHECK(scene.occluded(ray));
    ray.limit = .1f;
    CHECK_FALSE(scene.occluded(ray));
}

TEST_CASE("Scene accepts neutral shorthand and rejects malformed RGB", "[scene]") {
    Temporary temp;
    auto write = [&](const char *color) {
        std::ofstream(temp.path)
            << R"({"resolution":[1,1],"camera":{"origin":[0,0,0],"target":[0,0,1],"up":[0,1,0],"fov":60},"materials":{},"meshes":[],"environment":0.5,"points":[{"position":[0,1,0],"intensity":)"
            << color << "}]}";
    };
    write("[0,2,1]");
    Scene scene(temp.path.string());
    CHECK(scene.environment == RGB::gray(.5f));
    REQUIRE(scene.lights.size() == 2);
    CHECK(scene.lights.back().intensity == RGB{0, 2, 1});
    write("[1,2]");
    CHECK_THROWS_AS(Scene(temp.path.string()), std::invalid_argument);
    write("[-1,0,0]");
    CHECK_THROWS_AS(Scene(temp.path.string()), std::invalid_argument);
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
    CHECK_THROWS_AS(ConductorBSDF(index, absorption, 0), std::invalid_argument);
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

TEST_CASE("Veach scene loads analytic sphere emitters with the correct radii", "[scene]") {
    Scene scene("scenes/veach-mis/scene.json");
    REQUIRE(scene.lights.size() == 3);
    CHECK(scene.output == "veach-mis.exr");
    for (const Light &light : scene.lights) {
        REQUIRE(light.kind == Light::Sphere);
        Ray ray{light.position + Vec3{2, 0, 0}, {-1, 0, 0}};
        Hit hit;
        REQUIRE(scene.intersect(ray, hit));
        CHECK(hit.distance == Approx(2 - light.radius).margin(1e-5));
        CHECK(hit.geometricNormal.x == Approx(1));
        CHECK(scene.visibleSphere(ray, light.geometryIndex));
    }
}
