#include "camera.hpp"
#include "math.hpp"
#include "rgb.hpp"
#include "sampler.hpp"
#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <vector>

using namespace lux;
using Catch::Approx;

namespace {

constexpr RGB tint{.25f, .5f, 1};
constexpr Vec3 x{1, 0, 0}, y{0, 1, 0}, z{0, 0, 1};

bool close(Vec3 a, Vec3 b) {
    return length(a - b) < 1e-5f;
}

} // namespace

TEST_CASE("Vec2 disk warp preserves radius and azimuth", "[basic][math]") {
    Vec2 v = disk(.25f, .25f);
    CHECK(std::abs(v.x) < 1e-6f);
    CHECK(v.y == Approx(.5f));
}

TEST_CASE("Vec3 operations use a right handed basis", "[basic][math]") {
    CHECK(close(cross(x, y), z));
    CHECK(dot(x, y) == 0);
    CHECK(close(unit(x * 4), x));
    CHECK(close(Vec3{2, 4, 8} * Vec3{3, 2, .5f}, {6, 8, 4}));
    CHECK(close(Vec3{2, 4, 8} / Vec3{2, 1, 4}, {1, 4, 2}));
    CHECK(close(2 * y, {0, 2, 0}));
    CHECK_THROWS_AS(unit({}), std::invalid_argument);
}

TEST_CASE("Point differences are displacement vectors", "[basic][math]") {
    Point p{2, 3, 4};
    CHECK(close((p + x) - p, x));
}

TEST_CASE("Ray evaluates a parametric segment", "[basic][math]") {
    Ray r{{1, 2, 3}, z * 2, .5f};
    CHECK(close(r.at(r.limit) - r.origin, z));
    CHECK(std::isinf(Ray{}.limit));
}

TEST_CASE("Bounds include both extreme points", "[basic][math]") {
    Bounds b;
    b.extend({1, 2, -1});
    b.extend({-4, 5, 0});
    CHECK(close(b.lo - Point{}, {-4, 2, -1}));
    CHECK(close(b.hi - Point{}, {1, 5, 0}));
}

TEST_CASE("Frame is orthonormal even near a coordinate axis", "[basic][math]") {
    for (auto axis : {x, -x, y, z, unit({1, 2, 3})}) {
        Frame f(axis);
        CHECK(close(cross(f.x, f.y), axis));
        CHECK(close(f.world(z), axis));
        CHECK(length(f.world({2, 3, 4})) == Approx(std::sqrt(29.f)));
    }
}

TEST_CASE("Transform treats positions, vectors and normals separately", "[basic][math]") {
    auto t = Transform::rotateY(90);
    t.translation = y;
    CHECK(close(t.point({1, 0, 0}) - Point{}, y - z));
    CHECK(close(t.vector(x), -z));
    t.x = t.x * 3;
    CHECK(std::abs(dot(t.normal(x + y), t.vector(x - y))) < 1e-5);
}

TEST_CASE("Pinhole camera projects the shorter axis field of view", "[basic][camera]") {
    Camera pin({}, Point{0, 0, 1}, y, 90);
    CHECK(close(pin.generate(100, 50, 200, 100, {}).direction, z));
    CHECK(close(pin.generate(200, 0, 200, 100, {}).direction, unit({2, 1, 1})));
    Camera reversed({}, Point{0, 0, -1}, y, 90, 0, 1, true);
    CHECK(close(reversed.generate(100, 50, 100, 100, {}).direction, unit(x - z)));
}

TEST_CASE("Thin lens rays meet on the focus plane", "[basic][camera]") {
    Camera lens({}, Point{0, 0, 1}, y, 90, .5f, 4);
    for (Vec2 v : {Vec2{.5f, .2f}, Vec2{.3f, .6f}}) {
        auto r = lens.generate(75, 50, 100, 100, v);
        CHECK(length(r.at(4 / r.direction.z) - Point{2, 0, 4}) < 1e-5);
    }
}

TEST_CASE("Camera rejects degenerate frames and invalid lenses", "[basic][camera]") {
    Point target{0, 0, 1};
    CHECK_THROWS_AS(Camera({}, Point{}, y, 45), std::invalid_argument);
    CHECK_THROWS_AS(Camera({}, target, z, 45), std::invalid_argument);
    CHECK_THROWS_AS(Camera({}, target, y, 180), std::invalid_argument);
    CHECK_THROWS_AS(Camera({}, target, y, 45, -1), std::invalid_argument);
    CHECK_THROWS_AS(Camera({}, target, y, 45, 1, 0), std::invalid_argument);
}

TEST_CASE("IndependentSampler streams repeat by seed, pixel and sample", "[basic][sampler]") {
    IndependentSampler a(5, 2, 7), same(5, 2, 7), other(5, 2, 8);
    IndependentSampler newSeed(6, 2, 7), newPixel(5, 3, 7);
    float first = a.next();
    CHECK(first == same.next());
    CHECK(first != other.next());
    CHECK(first != newSeed.next());
    CHECK(first != newPixel.next());
    for (int i = 0; i < 64; i++) {
        auto p = a.pair(), q = same.pair();
        CHECK(p.x >= 0);
        CHECK(p.y < 1);
        CHECK(p.x == q.x);
        CHECK(p.y == q.y);
        CHECK(p.y >= 0);
        CHECK(p.x < 1);
    }
}

TEST_CASE("IndependentSampler decorrelates neighboring pixel sample means", "[basic][sampler]") {
    constexpr int width = 128, height = 128, stride = 1280, spp = 64, dimensions = 8;
    std::vector<std::array<double, dimensions>> means(width * height);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x)
            for (int sample = 0; sample < spp; ++sample) {
                IndependentSampler rng(23, y * stride + x, sample);
                for (int d = 0; d < dimensions; ++d)
                    means[y * width + x][d] += (rng.next() - .5) / spp;
            }

    for (int d = 0; d < dimensions; ++d)
        for (int offset : {1, width}) {
            double sumA = 0, sumB = 0, sumAA = 0, sumBB = 0, sumAB = 0;
            int n = 0;
            for (int y = 0; y < height - (offset == width); ++y)
                for (int x = 0; x < width - (offset == 1); ++x) {
                    int i = y * width + x;
                    double a = means[i][d], b = means[i + offset][d];
                    sumA += a;
                    sumB += b;
                    sumAA += a * a;
                    sumBB += b * b;
                    sumAB += a * b;
                    ++n;
                }
            double correlation = (n * sumAB - sumA * sumB) /
                                 std::sqrt((n * sumAA - sumA * sumA) * (n * sumBB - sumB * sumB));
            CAPTURE(d, offset, correlation);
            CHECK(std::abs(correlation) < .035);
        }
}

TEST_CASE("IndependentSampler uses all bits of the pixel and sample key", "[basic][sampler]") {
    IndependentSampler a(23, 0, 0), b(23, 1u << 31, 0), c(23, 0, 1u << 31);
    auto first = a.pair();
    auto highPixel = b.pair(), highSample = c.pair();
    CHECK((first.x != highPixel.x || first.y != highPixel.y));
    CHECK((first.x != highSample.x || first.y != highSample.y));
}

TEST_CASE("Sampling warps produce unit lengths and expected mean cosines", "[basic][sampler]") {
    IndependentSampler rng(5, 2, 7);
    double cosine = 0, uniform = 0;
    for (int i = 0; i < 10000; i++) {
        auto [u, v] = rng.pair();
        auto d = cosineHemisphere(u, v), s = sphere(u, v);
        REQUIRE(d.z >= 0);
        REQUIRE(length(d) == Approx(1));
        REQUIRE(length(s) == Approx(1));
        cosine += d.z;
        uniform += s.z;
    }
    CHECK(std::abs(cosine / 10000 - 2. / 3) < .01);
    CHECK(std::abs(uniform / 10000) < .02);
}

TEST_CASE("RGB multiplies channels independently and detects invalid samples", "[basic][rgb]") {
    RGB c = tint * RGB{4, 1, 0};
    CHECK(c == RGB{1, .5f, 0});
    c += RGB{0, 0, 4};
    CHECK(c.maxChannel() == 4);
    CHECK(c.finite());
    c /= 2;
    CHECK(c == RGB{.5f, .25f, 2});
    CHECK(c.minChannel() == .25f);
    CHECK(c.mean() == Approx(2.75f / 3));
    CHECK((2 * tint) == RGB{.5f, 1, 2});
    CHECK((c / c) == RGB::gray(1));
    CHECK((c - c) == RGB{});
    const auto almostWhite = RGB::gray(1).cast<double>() * (1 - 0x1p-30);
    CHECK((1.0 - almostWhite).cast<float>() == RGB::gray(0x1p-30f));
    CHECK(tint.map([](float value) { return value * value; }) == RGB{.0625f, .25f, 1});
    CHECK_FALSE((RGB{1, infinity, 0}.finite()));
}
