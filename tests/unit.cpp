#include "camera.hpp"
#include "integrator.hpp"
#include "sampler.hpp"
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <type_traits>
using namespace vr;
using Catch::Approx;

namespace {

constexpr Vec3 x{1, 0, 0}, y{0, 1, 0}, z{0, 0, 1};

bool close(Vec3 a, Vec3 b) {
    return length(a - b) < 1e-5f;
}

} // namespace

TEST_CASE("Vec2 disk warp preserves radius and azimuth", "[math]") {
    Vec2 v = disk(.25f, .25f);
    CHECK(std::abs(v.x) < 1e-6f);
    CHECK(v.y == Approx(.5f));
}

TEST_CASE("Vec3 operations use a right handed basis", "[math]") {
    CHECK(close(cross(x, y), z));
    CHECK(dot(x, y) == 0);
    CHECK(close(unit(x * 4), x));
    CHECK_THROWS_AS(unit({}), std::invalid_argument);
}

TEST_CASE("Point differences are displacement vectors", "[math]") {
    Point p{2, 3, 4};
    CHECK(close((p + x) - p, x));
}

TEST_CASE("Ray evaluates a parametric segment", "[math]") {
    Ray r{{1, 2, 3}, z * 2, .5f};
    CHECK(close(r.at(r.limit) - r.origin, z));
    CHECK(std::isinf(Ray{}.limit));
}

TEST_CASE("Bounds include both extreme points", "[math]") {
    Bounds b;
    b.extend({1, 2, -1});
    b.extend({-4, 5, 0});
    CHECK(close(b.lo - Point{}, {-4, 2, -1}));
    CHECK(close(b.hi - Point{}, {1, 5, 0}));
}

TEST_CASE("Frame is orthonormal even near a coordinate axis", "[math]") {
    for (auto axis : {x, -x, y, z, unit({1, 2, 3})}) {
        Frame f(axis);
        CHECK(close(cross(f.x, f.y), axis));
        CHECK(close(f.world(z), axis));
        CHECK(length(f.world({2, 3, 4})) == Approx(std::sqrt(29.f)));
    }
}

TEST_CASE("Transform treats positions, vectors and normals separately", "[math]") {
    auto t = Transform::rotateY(90);
    t.translation = y;
    CHECK(close(t.point({1, 0, 0}) - Point{}, y - z));
    CHECK(close(t.vector(x), -z));
    t.x = t.x * 3;
    CHECK(std::abs(dot(t.normal(x + y), t.vector(x - y))) < 1e-5);
}

TEST_CASE("Pinhole camera projects the shorter axis field of view", "[camera]") {
    Camera pin({}, Point{0, 0, 1}, y, 90);
    CHECK(close(pin.generate(100, 50, 200, 100, {}).direction, z));
    CHECK(close(pin.generate(200, 0, 200, 100, {}).direction, unit({2, 1, 1})));
    Camera reversed({}, Point{0, 0, -1}, y, 90, 0, 1, true);
    CHECK(close(reversed.generate(100, 50, 100, 100, {}).direction, unit(x - z)));
}

TEST_CASE("Thin lens rays meet on the focus plane", "[camera]") {
    Camera lens({}, Point{0, 0, 1}, y, 90, .5f, 4);
    for (Vec2 v : {Vec2{.5f, .2f}, Vec2{.3f, .6f}}) {
        auto r = lens.generate(75, 50, 100, 100, v);
        CHECK(length(r.at(4 / r.direction.z) - Point{2, 0, 4}) < 1e-5);
    }
}

TEST_CASE("Camera rejects degenerate frames and invalid lenses", "[camera]") {
    Point target{0, 0, 1};
    CHECK_THROWS_AS(Camera({}, Point{}, y, 45), std::invalid_argument);
    CHECK_THROWS_AS(Camera({}, target, z, 45), std::invalid_argument);
    CHECK_THROWS_AS(Camera({}, target, y, 180), std::invalid_argument);
    CHECK_THROWS_AS(Camera({}, target, y, 45, -1), std::invalid_argument);
    CHECK_THROWS_AS(Camera({}, target, y, 45, 1, 0), std::invalid_argument);
}

TEST_CASE("IndependentSampler streams repeat by seed, pixel and sample", "[sampler]") {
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

TEST_CASE("Sampling warps produce unit lengths and expected mean cosines", "[sampler]") {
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

TEST_CASE("Integrator factory selects a concrete estimator once per render", "[integrator]") {
    static_assert(std::is_abstract_v<Integrator>);
    CHECK(dynamic_cast<NormalIntegrator *>(makeIntegrator("normal").get()) != nullptr);
    CHECK(dynamic_cast<DepthIntegrator *>(makeIntegrator("depth").get()) != nullptr);
    CHECK(dynamic_cast<DirectIntegrator *>(makeIntegrator("direct").get()) != nullptr);
    CHECK(dynamic_cast<SimplePathIntegrator *>(makeIntegrator("simplepath").get()) != nullptr);
    CHECK_THROWS_AS(makeIntegrator("plain"), std::invalid_argument);
    CHECK(dynamic_cast<PathIntegrator *>(makeIntegrator("path").get()) != nullptr);
    CHECK_THROWS_AS(makeIntegrator("unknown"), std::invalid_argument);
}
