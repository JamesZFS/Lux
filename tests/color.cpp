#include "bsdf.hpp"
#include "film.hpp"
#include "scene.hpp"
#include <ImfInputFile.h>
#include <ImfRgbaFile.h>
#include <ImfStandardAttributes.h>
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
    Scene scene("scenes/cbox/scene.lux");
    REQUIRE(scene.lights.size() == 2);
    for (const auto &light : scene.lights) {
        CHECK(light.kind == Light::Area);
        CHECK(light.intensity == RGB{17, 12, 4});
        CHECK(light.area == Approx(.47 * .38 / 2));
        CHECK(light.normal.y == Approx(-1));
    }
}

TEST_CASE("Mesh resolves triangle indices and RGB material", "[mesh]") {
    Scene scene("scenes/cbox/scene.lux");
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
    Scene scene("scenes/cbox/scene.lux");
    Hit h;
    REQUIRE(scene.intersect({{-.8f, 1, 0}, {-1, 0, 0}}, h));
    CHECK(h.distance == Approx(.2));
    CHECK(h.position.x == Approx(-1));
    CHECK(h.uv.x == Approx(.5));
    CHECK(h.uv.y == Approx(.5));
    CHECK(dot(h.shadingNormal, h.geometricNormal) == Approx(1));
}

TEST_CASE("Scene limits occlusion to the ray segment", "[scene]") {
    Scene scene("scenes/cbox/scene.lux");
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
    CHECK_THROWS_AS(ConductorBSDF(index, absorption, -.01f), std::invalid_argument);
    const ConductorBSDF smooth(index, absorption, 0);
    Fixed fixed;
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

TEST_CASE("Veach scene loads analytic sphere emitters with the correct radii", "[scene]") {
    Scene scene("scenes/veach-mis/scene.lux");
    REQUIRE(scene.lights.size() == 3);
    CHECK(scene.output == "LuxRender.exr");
    CHECK(scene.spp == 64);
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

TEST_CASE("Texture linearizes before bilinear filtering and repeats at seams", "[texture]") {
    Temporary file;
    std::ofstream(file.path, std::ios::binary) << "P6\n2 1\n255\n" << "@@@\xFF\xFF\xFF";
    auto image = std::make_shared<Image>(file.path.string());
    Texture texture{image};
    CHECK(texture.lookup({.25f, .5f}).r == Approx(.05126946f));
    CHECK(texture.lookup({0, .5f}).r == Approx(.52563473f));
    texture.linear = true;
    texture.offset = {-1, 0};
    CHECK(texture.lookup({.25f, .5f}).r == Approx(64.f / 255));
}

TEST_CASE("Environment light samples equal-area pixels with luminance probabilities",
          "[lighting]") {
    Temporary file;
    {
        Imf::Rgba pixels[4];
        for (int i = 0; i < 4; i++)
            pixels[i] = Imf::Rgba(i, i, i);
        Imf::RgbaOutputFile output(file.path.string().c_str(), 2, 2, Imf::WRITE_RGB);
        output.setFrameBuffer(pixels, 1, 2);
        output.writePixels(2);
    }
    EnvironmentMap map(file.path.string(), 2, 125);
    float normalization = 0;
    for (int i = 0; i < 600; i++) {
        auto direction = map.sample((i + .5f) / 600, .37f);
        float intensity = i < 100 ? 1 : i < 300 ? 2 : 3;
        CHECK(length(direction) == Approx(1));
        CHECK(map.evaluate(direction).r == Approx(2 * intensity));
        CHECK(map.pdf(direction) == Approx(intensity / (6 * pi)));
        normalization += map.pdf(sphere((i + .5f) / 600, (i % 100 + .5f) / 100)) * 4 * pi / 600;
    }
    CHECK(normalization == Approx(1).margin(.02));
    CHECK_THROWS(map.sample(1, 0));
}

TEST_CASE("Environment converts ACES primaries to linear film RGB", "[lighting]") {
    Temporary file;
    {
        Imf::Header header(1, 1);
        Imf::addChromaticities(header, Imf::Chromaticities({.7347f, .2653f}, {0, 1},
                                                           {.0001f, -.077f}, {.32168f, .33767f}));
        Imf::Rgba pixel(1, 1, 1);
        Imf::RgbaOutputFile output(file.path.string().c_str(), header, Imf::WRITE_RGB);
        output.setFrameBuffer(&pixel, 1, 1);
        output.writePixels(1);
    }
    auto color = EnvironmentMap(file.path.string(), 1, 0).evaluate(z);
    CHECK(color.r == Approx(1.047f).margin(.002));
    CHECK(color.b == Approx(.916f).margin(.002));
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

TEST_CASE("Embree instances transform normals and share alpha-cutout visibility", "[scene]") {
    Temporary sceneFile, mask;
    std::ofstream(mask.path, std::ios::binary) << "P6\n2 1\n255\n" << "!!!\xFF\xFF\xFF";
    std::ofstream(sceneFile.path) << R"({
        "resolution":[1,1],"camera":{"origin":[0,0,0],"target":[0,0,1],"up":[0,1,0],"fov":60},
        "materials":{"leaf":{"type":"diffuse"}},
        "meshes":[{"material":"leaf","alpha":{"file":")"
                                  << mask.path.string() << R"("},
        "positions":[0,0,0,1,0,0,0,1,0],"indices":[0,1,2],"uv":[[0,0],[1,0],[0,1]],
        "instances":[[2,0,1,0,0,1,0,0,0,0,1,0,3,0,2,1]]}]})";
    Scene scene(sceneFile.path.string());
    Hit hit;
    Ray hole{{3.5f, .1f, 0}, z}, leaf{{4.5f, .1f, 0}, z};
    CHECK_FALSE(scene.intersect(hole, hit));
    CHECK_FALSE(scene.occluded(hole));
    REQUIRE(scene.intersect(leaf, hit));
    CHECK(scene.occluded(leaf));
    CHECK(hit.distance == Approx(2.75));
    CHECK(hit.uv.x == Approx(.75));
    CHECK(dot(hit.geometricNormal, unit({-1, 0, 2})) == Approx(1));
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
    Fixed rng;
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

TEST_CASE("Partial opacity multiplies transmittance for successive shadow hits", "[scene]") {
    Temporary sceneFile, mask;
    std::ofstream(mask.path, std::ios::binary) << "P6\n1 1\n255\n" << "@@@";
    std::ofstream(sceneFile.path)
        << R"({"resolution":[1,1],"camera":{"origin":[0,0,0],"target":[0,0,1],"up":[0,1,0],"fov":60},
            "materials":{"leaf":{"type":"diffuse"}},"meshes":[
            {"material":"leaf","opacity":{"linear":true,"file":")"
        << mask.path.string() << R"("},"positions":[0,0,1,1,0,1,0,1,1],"indices":[0,1,2]},
            {"material":"leaf","opacity":{"linear":true,"file":")"
        << mask.path.string() << R"("},"positions":[0,0,2,1,0,2,0,1,2],"indices":[0,1,2]}]})";
    Scene scene(sceneFile.path.string());
    const Ray one{{.2f, .2f, 0}, z, 1.5f}, two{{.2f, .2f, 0}, z, 3};
    const float pass = 1 - 64.f / 255;
    CHECK(scene.visibility(one) == Approx(pass));
    CHECK(scene.visibility(two) == Approx(pass * pass));
}
