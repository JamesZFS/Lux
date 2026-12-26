#include "film.hpp"
#include "fixtures.hpp"
#include <ImfChannelList.h>
#include <ImfInputFile.h>
#include <catch2/catch_test_macros.hpp>

using namespace lux;
using lux::test::TemporaryFile;

TEST_CASE("Pixel accumulates distinct HDR channel means", "[film]") {
    Pixel p;
    p.add({1, 0, 5});
    p.add({0, 2, 1});
    CHECK(p.mean(2) == RGB{.5f, 1, 3});
}

TEST_CASE("Film writes half by default and supports full precision EXR output", "[film]") {
    TemporaryFile temp;
    Film f(2, 2);
    const std::vector<RGB> original{{1, 2, 4}, {.12345f, .5f, .75f}, {3, -70000, 1}, {0, 1, 70000}};
    const std::vector<RGB> rounded{
        {1, 2, 4}, {float(Imath::half(.12345f)), .5f, .75f}, {3, -65504, 1}, {0, 1, 65504}};
    f.image = original;
    namespace exr = OPENEXR_IMF_NAMESPACE;
    auto type = exr::HALF;
    SECTION("Default output") {
        f.save(temp.path.string());
    }
    SECTION("Full precision output") {
        type = exr::FLOAT;
        f.save(temp.path.string(), ExrPrecision::Float);
    }
    exr::InputFile input(temp.path.string().c_str());
    exr::FrameBuffer frame;
    float channels[3][4]{};
    int i = 0;
    for (auto name : {"R", "G", "B"}) {
        CHECK(input.header().channels()[name].type == type);
        frame.insert(name, exr::Slice(exr::FLOAT, reinterpret_cast<char *>(channels[i++]),
                                      sizeof(float), 2 * sizeof(float)));
    }
    input.setFrameBuffer(frame);
    input.readPixels(0, 1);
    CHECK(f.image == original);
    const auto &expected = type == exr::HALF ? rounded : original;
    for (int j = 0; j < 4; j++)
        CHECK(expected[j] == RGB{channels[0][j], channels[1][j], channels[2][j]});
}
