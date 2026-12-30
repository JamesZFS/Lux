#pragma once
#include <algorithm>
#include <cmath>

namespace lux {

// Linear RGB. Products represent independent attenuation of each channel.
template <class Scalar> struct LinearRGB {
    Scalar r = 0, g = 0, b = 0;

    static constexpr LinearRGB gray(Scalar v) { return {v, v, v}; }

    constexpr bool operator==(const LinearRGB &) const = default;

    constexpr LinearRGB operator+(LinearRGB c) const { return {r + c.r, g + c.g, b + c.b}; }

    constexpr LinearRGB operator-(LinearRGB c) const { return {r - c.r, g - c.g, b - c.b}; }

    constexpr LinearRGB operator*(LinearRGB c) const { return {r * c.r, g * c.g, b * c.b}; }

    constexpr LinearRGB operator/(LinearRGB c) const { return {r / c.r, g / c.g, b / c.b}; }

    constexpr LinearRGB operator*(Scalar s) const { return {r * s, g * s, b * s}; }

    constexpr LinearRGB operator/(Scalar s) const { return {r / s, g / s, b / s}; }

    friend constexpr LinearRGB operator*(Scalar s, LinearRGB c) { return c * s; }

    friend constexpr LinearRGB operator-(Scalar s, LinearRGB c) { return gray(s) - c; }

    constexpr LinearRGB &operator+=(LinearRGB c) { return *this = *this + c; }

    constexpr LinearRGB &operator*=(LinearRGB c) { return *this = *this * c; }

    constexpr LinearRGB &operator*=(Scalar s) { return *this = *this * s; }

    constexpr LinearRGB &operator/=(Scalar s) { return *this = *this / s; }

    constexpr Scalar minChannel() const { return std::min({r, g, b}); }

    constexpr Scalar maxChannel() const { return std::max({r, g, b}); }

    constexpr Scalar mean() const { return (r + g + b) / 3; }

    template <class To> constexpr LinearRGB<To> cast() const {
        return {static_cast<To>(r), static_cast<To>(g), static_cast<To>(b)};
    }

    template <class Function> constexpr LinearRGB map(Function f) const {
        return {static_cast<Scalar>(f(r)), static_cast<Scalar>(f(g)), static_cast<Scalar>(f(b))};
    }

    bool finite() const { return std::isfinite(r) && std::isfinite(g) && std::isfinite(b); }
};

using RGB = LinearRGB<float>;
using RGB64 = LinearRGB<double>;

static_assert(sizeof(RGB) == 3 * sizeof(float));

} // namespace lux
