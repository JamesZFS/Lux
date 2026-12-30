#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <numbers>
#include <stdexcept>

namespace lux {

constexpr float pi = std::numbers::pi_v<float>, infinity = std::numeric_limits<float>::infinity();

struct Vec2 {
    float x, y;
};

struct Vec3 {
    float x = 0, y = 0, z = 0;

    Vec3 operator-() const { return {-x, -y, -z}; }

    Vec3 operator+(Vec3 b) const { return {x + b.x, y + b.y, z + b.z}; }

    Vec3 operator-(Vec3 b) const { return *this + -b; }

    Vec3 operator*(Vec3 b) const { return {x * b.x, y * b.y, z * b.z}; }

    Vec3 operator/(Vec3 b) const { return {x / b.x, y / b.y, z / b.z}; }

    Vec3 operator*(float s) const { return {x * s, y * s, z * s}; }

    Vec3 operator/(float s) const { return *this * (1 / s); }

    friend Vec3 operator*(float s, Vec3 v) { return v * s; }
};

struct Point {
    float x = 0, y = 0, z = 0;

    Point operator+(Vec3 v) const { return {x + v.x, y + v.y, z + v.z}; }

    Vec3 operator-(Point p) const { return {x - p.x, y - p.y, z - p.z}; }
};

inline float dot(Vec3 a, Vec3 b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

inline Vec3 cross(Vec3 a, Vec3 b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

inline float length(Vec3 v) {
    return std::sqrt(dot(v, v));
}

inline Vec3 unit(Vec3 v) {
    float l = length(v);
    if (!(l > 0 && std::isfinite(l)))
        throw std::invalid_argument("Invalid direction");
    return v / l;
}

struct Ray {
    Point origin;
    Vec3 direction;
    float limit = infinity;
    float minimum = 0;

    Point at(float t) const { return origin + direction * t; }
};

struct Bounds {
    Point lo{infinity, infinity, infinity}, hi{-infinity, -infinity, -infinity};

    void extend(Point p) {
        lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
        hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
    }
};

struct Frame {
    Vec3 x, y, z;

    explicit Frame(Vec3 n) : z(n) {
        x = unit(cross(std::abs(n.x) < .9f ? Vec3{1, 0, 0} : Vec3{0, 1, 0}, n));
        y = cross(z, x);
    }

    Vec3 world(Vec3 v) const { return x * v.x + y * v.y + z * v.z; }
};

// Affine 3x4 matrix stored by columns. Normals use its inverse transpose.
struct Transform {
    Vec3 x{1, 0, 0}, y{0, 1, 0}, z{0, 0, 1}, translation{};

    static Transform rotateY(float degrees) {
        float a = degrees * pi / 180, c = std::cos(a), s = std::sin(a);
        return {{c, 0, -s}, {0, 1, 0}, {s, 0, c}};
    }

    Vec3 vector(Vec3 v) const { return x * v.x + y * v.y + z * v.z; }

    Point point(Point p) const { return Point{} + translation + vector(p - Point{}); }

    Vec3 normal(Vec3 n) const {
        float det = dot(x, cross(y, z));
        return unit((cross(y, z) * n.x + cross(z, x) * n.y + cross(x, y) * n.z) / det);
    }
};

inline Vec2 disk(float u, float v) {
    float r = std::sqrt(u), a = 2 * pi * v;
    return {r * std::cos(a), r * std::sin(a)};
}

inline Vec3 cosineHemisphere(float u, float v) {
    auto d = disk(u, v);
    return {d.x, d.y, std::sqrt(1 - u)};
}

inline Vec3 sphere(float u, float v) {
    float z = 1 - 2 * u, r = std::sqrt(std::max(0.f, 1 - z * z));
    return {r * std::cos(2 * pi * v), r * std::sin(2 * pi * v), z};
}

} // namespace lux
