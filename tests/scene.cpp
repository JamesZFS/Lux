#include "scene.hpp"
#include "fixtures.hpp"
#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <fstream>

using namespace lux;
using Catch::Approx;
using lux::test::FixedSampler;
using lux::test::TemporaryFile;

namespace {

constexpr Vec3 z{0, 0, 1};

} // namespace

TEST_CASE("Area light sampling and hit PDFs use the full emitter area", "[scene][light]") {
    Scene scene("scenes/cbox/scene.lux");
    const Hit reference{0, {0, 1.5f, 0}, {0, 1, 0}, {0, 1, 0}, {}, nullptr};
    FixedSampler rng;
    const auto [light, selectionPdf] = scene.selectLight(rng);
    REQUIRE(light);
    CHECK(selectionPdf == 1);

    for (float u : {.25f, .75f}) {
        auto sample = light->sample(reference, {u, .25f});
        REQUIRE(sample);
        Hit hit;
        REQUIRE(scene.intersect({reference.position, sample->wi}, hit));
        REQUIRE(hit.mesh->isEmitter());
        CHECK(hit.geometricNormal.y == Approx(-1));
        CHECK(light->evaluate(sample->wi, &hit) == RGB{17, 12, 4});
        CHECK(sample->weight.r * sample->pdf == Approx(17));
        const float expected = hit.distance * hit.distance / (.47f * .38f * sample->wi.y);
        CHECK(sample->pdf == Approx(expected));
        CHECK(light->pdf(reference.position, sample->wi, &hit) == Approx(sample->pdf));
        CHECK(scene.lightPdf(reference.position, hit) == Approx(sample->pdf * selectionPdf));
        CHECK(scene.visibility(*sample) == 1);
    }
}

TEST_CASE("An emitter selects unequal triangles in proportion to area", "[scene][light]") {
    TemporaryFile file;
    std::ofstream(file.path) << R"({
        "resolution":[1,1],"camera":{"origin":[0,0,0],"target":[0,0,1],"up":[0,1,0],"fov":60},
        "materials":{"light":{"type":"diffuse"}},
        "meshes":[{"material":"light","emission":1,
            "positions":[-3,0,1,-3,1,1,-2,0,1,0,0,1,0,3,1,1,0,1],
            "indices":[0,1,2,3,4,5,0,0,0]}]
    })";
    Scene scene(file.path.string());
    FixedSampler rng;
    const auto [light, selectionPdf] = scene.selectLight(rng);
    REQUIRE(light);
    CHECK(selectionPdf == 1);

    const Hit reference{0, {}, z, z, {}, nullptr};
    int smallerTriangleSamples = 0;
    for (int i = 0; i < 64; ++i) {
        auto sample = light->sample(reference, {(i + .5f) / 64, .3f});
        REQUIRE(sample);
        if (sample->wi.x < 0)
            ++smallerTriangleSamples;
    }
    CHECK(smallerTriangleSamples == 16);
}

TEST_CASE("Mesh light power uses the total transformed surface area", "[scene][light]") {
    TemporaryFile file;
    std::ofstream(file.path) << R"({
        "resolution":[1,1],"camera":{"origin":[0,0,0],"target":[0,0,1],"up":[0,1,0],"fov":60},
        "materials":{"light":{"type":"diffuse"}},
        "scene":[{"type":"mesh","material":"light","power":[37.69911184,75.39822369,113.09733553],
            "scale":[2,3,1],"positions":[0,0,1,0,1,1,1,1,1,1,0,1],
            "indices":[0,1,2,0,2,3]}]
    })";
    Scene scene(file.path.string());
    FixedSampler rng;
    const auto [light, selectionPdf] = scene.selectLight(rng);
    REQUIRE(light);
    CHECK(selectionPdf == 1);

    // The local unit square becomes a 2 by 3 emitter.
    const Hit reference{0, {1, 1, 0}, z, z, {}, nullptr};
    const auto sample = light->sample(reference, {.25f, .25f});
    REQUIRE(sample);
    CHECK(sample->weight.r * sample->pdf == Approx(2));
    CHECK(sample->weight.g * sample->pdf == Approx(4));
    CHECK(sample->weight.b * sample->pdf == Approx(6));

    Hit hit;
    REQUIRE(scene.intersect({reference.position, sample->wi}, hit));
    const auto emitted = light->evaluate(sample->wi, &hit);
    CHECK(emitted.r == Approx(2));
    CHECK(emitted.g == Approx(4));
    CHECK(emitted.b == Approx(6));
}

TEST_CASE("Mesh resolves its bounds and RGB material", "[scene][mesh]") {
    Scene scene("scenes/cbox/scene.lux");
    Hit h;
    REQUIRE(scene.intersect({{-.8f, 1, 0}, {-1, 0, 0}}, h));
    REQUIRE(h.mesh);
    CHECK(h.mesh->bounds().lo.x == Approx(-1));
    CHECK(h.mesh->bounds().hi.x == Approx(-1));
    CHECK(h.mesh->material->evaluate(z, z, z) == RGB{.63f, .065f, .05f} / pi);
}

TEST_CASE("Hit interpolates vertex attributes at the wall center", "[scene][hit]") {
    Scene scene("scenes/cbox/scene.lux");
    Hit h;
    REQUIRE(scene.intersect({{-.8f, 1, 0}, {-1, 0, 0}}, h));
    CHECK(h.distance == Approx(.2));
    CHECK(h.position.x == Approx(-1));
    CHECK(h.uv.x == Approx(.5));
    CHECK(h.uv.y == Approx(.5));
    CHECK(dot(h.shadingNormal, h.geometricNormal) == Approx(1));
}

TEST_CASE("Surface rays use the scale-aware Mitsuba origin offset", "[scene][hit]") {
    const auto light = makePointLight({0, 0, 2}, RGB::gray(1));
    for (float x : {0.f, 10.f, -100.f}) {
        CAPTURE(x);
        const Hit hit{0, {x, 0, 1}, z, z, {}, nullptr};
        const float epsilon = (1500.f * 0x1p-24f) * (1 + std::max(1.f, std::abs(x)));
        CHECK(hit.spawnRay(z).origin.z == Approx(1 + epsilon).epsilon(0).margin(1e-7));
        CHECK(hit.spawnRay(-z).origin.z == Approx(1 - epsilon).epsilon(0).margin(1e-7));
        auto sample = light->sample(hit, {});
        REQUIRE(sample);
        CHECK(sample->shadowRay.origin.z == Approx(1 + epsilon).epsilon(0).margin(1e-7));
    }
    const LightReference volume(Point{0, 0, 1});
    CHECK(volume.offsetOrigin(z).z == 1);
}

TEST_CASE("Scene limits occlusion to the ray segment", "[scene]") {
    Scene scene("scenes/cbox/scene.lux");
    Ray ray{{-.8f, 1, 0}, {-1, 0, 0}};
    CHECK(scene.occluded(ray));
    ray.limit = .1f;
    CHECK_FALSE(scene.occluded(ray));
}

TEST_CASE("Scene accepts neutral shorthand and rejects malformed RGB", "[scene]") {
    TemporaryFile temp;
    auto write = [&](const char *color) {
        std::ofstream(temp.path)
            << R"({"resolution":[1,1],"camera":{"origin":[0,0,0],"target":[0,0,1],"up":[0,1,0],"fov":60},"materials":{},"meshes":[],"environment":0.5,"points":[{"position":[0,1,0],"intensity":)"
            << color << "}]}";
    };
    write("[0,2,1]");
    Scene scene(temp.path.string());
    CHECK(scene.sky(z) == RGB::gray(.5f));
    CHECK(scene.skyLightPdf(z) == Approx(1 / (8 * pi)));
    FixedSampler rng;
    const auto [light, selectionPdf] = scene.selectLight(rng);
    REQUIRE(light);
    CHECK(selectionPdf == .5f);
    const Hit reference{0, {}, z, z, {}, nullptr};
    auto sample = light->sample(reference, {});
    REQUIRE(sample);
    CHECK(sample->wi.y == Approx(1));
    CHECK(sample->weight == RGB{0, 2, 1});
    CHECK(sample->pdf == 0);
    CHECK(light->pdf(reference.position, sample->wi) == 0);
    write("[1,2]");
    CHECK_THROWS_AS(Scene(temp.path.string()), std::invalid_argument);
    write("[-1,0,0]");
    CHECK_THROWS_AS(Scene(temp.path.string()), std::invalid_argument);
}

TEST_CASE("Scene selects mixed typed lights in list order", "[scene][light]") {
    TemporaryFile file;
    std::ofstream(file.path) << R"({
        "resolution":[1,1],"camera":{"origin":[0,0,0],"target":[0,0,1],"up":[0,1,0],"fov":60},
        "materials":{"light":{"type":"diffuse"}},
        "scene":[
            {"type":"pointLight","position":[0,2,0],"power":[50.26548246,100.53096491,150.79644737]},
            {"type":"sphere","center":[0,0,2],"radius":0.5,"material":"light","power":19.73920880},
            {"type":"distantLight","direction":[0,0,1],"intensity":[4,5,6]}
        ]
    })";
    Scene scene(file.path.string());
    FixedSampler rng;
    const Hit reference{0, {}, z, z, {}, nullptr};
    rng.value = .1f;
    const auto [point, pointPdf] = scene.selectLight(rng);
    CHECK(pointPdf == Approx(1.f / 3));
    const auto pointSample = point->sample(reference, {});
    REQUIRE(pointSample);
    CHECK(pointSample->weight.r == Approx(1));
    CHECK(pointSample->weight.g == Approx(2));
    CHECK(pointSample->weight.b == Approx(3));
    CHECK(pointSample->pdf == 0);

    rng.value = .5f;
    const auto [sphere, spherePdf] = scene.selectLight(rng);
    const auto sphereSample = sphere->sample(reference, {});
    REQUIRE(sphereSample);
    Hit hit;
    REQUIRE(scene.intersect({reference.position, sphereSample->wi}, hit));
    CHECK(hit.distance == Approx(1.5));
    CHECK(sphereSample->weight.r * sphereSample->pdf == Approx(2));
    CHECK(hit.mesh->emission.r == Approx(2));
    CHECK(hit.mesh->emission.g == Approx(2));
    CHECK(hit.mesh->emission.b == Approx(2));
    CHECK(scene.lightPdf(reference.position, hit) == Approx(spherePdf * sphereSample->pdf));

    rng.value = .9f;
    const auto [distant, distantPdf] = scene.selectLight(rng);
    CHECK(distantPdf == Approx(pointPdf));
    const auto distantSample = distant->sample(reference, {});
    REQUIRE(distantSample);
    CHECK(distantSample->weight == RGB{4, 5, 6});
    CHECK(distantSample->wi.z == Approx(1));
    CHECK(distantSample->pdf == 0);
}

TEST_CASE("Veach scene samples analytic sphere emitters by solid angle", "[scene]") {
    Scene scene("scenes/veach-mis/scene.lux");
    CHECK(scene.output == "LuxRender.exr");
    CHECK(scene.spp == 64);
    const std::array centers{Point{0, 6.5f, -2.8f}, Point{0, 6.5f, 0}, Point{0, 6.5f, 2.7f}};
    const std::array radii{1.f, .5f, .05f};
    FixedSampler rng;
    for (size_t i = 0; i < radii.size(); ++i) {
        rng.value = (i + .5f) / radii.size();
        const auto [light, selectionPdf] = scene.selectLight(rng);
        REQUIRE(light);
        CHECK(selectionPdf == Approx(1.f / radii.size()));

        const Vec3 direction{1, 0, 0};
        const Hit reference{0, centers[i] + direction * 2, -direction, -direction, {}, nullptr};
        auto sample = light->sample(reference, {0, .3f});
        REQUIRE(sample);
        Hit hit;
        REQUIRE(scene.intersect({reference.position, sample->wi}, hit));
        CHECK(hit.distance == Approx(2 - radii[i]).margin(1e-5));
        CHECK(hit.geometricNormal.x == Approx(1));
        CHECK(hit.mesh->bounds().hi.x == Approx(radii[i]));
        CHECK(scene.visibility(*sample) == 1);
        CHECK(scene.lightPdf(reference.position, hit) == Approx(sample->pdf * selectionPdf));
    }
}

TEST_CASE("Embree instances transform normals and share alpha-cutout visibility", "[scene]") {
    TemporaryFile sceneFile, mask;
    std::ofstream(mask.path, std::ios::binary) << "P6\n2 1\n255\n" << "!!!\xFF\xFF\xFF";
    std::ofstream(sceneFile.path) << R"({
        "resolution":[1,1],"environment":1,"camera":{"origin":[0,0,0],"target":[0,0,1],"up":[0,1,0],"fov":60},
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

TEST_CASE("Partial opacity multiplies transmittance for successive shadow hits", "[scene]") {
    TemporaryFile sceneFile, mask;
    std::ofstream(mask.path, std::ios::binary) << "P6\n1 1\n255\n" << "@@@";
    std::ofstream(sceneFile.path)
        << R"({"resolution":[1,1],"environment":1,"camera":{"origin":[0,0,0],"target":[0,0,1],"up":[0,1,0],"fov":60},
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
