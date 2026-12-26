#pragma once
#include <algorithm>
#include <cmath>

namespace lux {

// Linear RGB. Products represent independent attenuation of each channel.
struct RGB {
    float r = 0, g = 0, b = 0;

    static constexpr RGB gray(float v) { return {v, v, v}; }

    constexpr bool operator==(const RGB &) const = default;

    RGB operator+(RGB c) const { return {r + c.r, g + c.g, b + c.b}; }

    RGB operator*(RGB c) const { return {r * c.r, g * c.g, b * c.b}; }

    RGB operator*(float s) const { return {r * s, g * s, b * s}; }

    RGB operator/(float s) const { return {r / s, g / s, b / s}; }

    RGB &operator+=(RGB c) {
        r += c.r;
        g += c.g;
        b += c.b;
        return *this;
    }

    RGB &operator*=(RGB c) { return *this = *this * c; }

    RGB &operator*=(float s) { return *this = *this * s; }

    RGB &operator/=(float s) { return *this = *this / s; }

    float maxChannel() const { return std::max({r, g, b}); }

    bool finite() const { return std::isfinite(r) && std::isfinite(g) && std::isfinite(b); }
};

static_assert(sizeof(RGB) == 3 * sizeof(float));

} // namespace lux
