#include "texture.hpp"
#include "fixtures.hpp"
#include <ImfRgbaFile.h>
#include <ImfStandardAttributes.h>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <fstream>

using namespace lux;
using Catch::Approx;
using lux::test::TemporaryFile;

namespace {

constexpr Vec3 z{0, 0, 1};

} // namespace

TEST_CASE("Texture linearizes before bilinear filtering and repeats at seams", "[texture]") {
    TemporaryFile file;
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
          "[texture][lighting]") {
    TemporaryFile file;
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

TEST_CASE("Environment converts ACES primaries to linear film RGB", "[texture][lighting]") {
    TemporaryFile file;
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
