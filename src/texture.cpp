#include "texture.hpp"
#include <ImfRgbaFile.h>
#include <ImfStandardAttributes.h>
#include <array>
#include <format>
#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>

namespace lux {

Image::Image(const std::string &filename) {
    int channels;
    std::unique_ptr<unsigned char, decltype(&stbi_image_free)> data(
        stbi_load(filename.c_str(), &width, &height, &channels, 3), stbi_image_free);
    if (!data)
        throw std::runtime_error(std::format("Cannot load texture {}", filename));
    pixels.assign(data.get(), data.get() + size_t(width) * height * 3);
}

RGB Image::lookup(Vec2 uv, bool linear) const {
    static const auto decoded = [] {
        std::array<float, 256> values{};
        for (int i = 0; i < 256; i++) {
            float v = i / 255.f;
            values[i] = v <= .04045f ? v / 12.92f : std::pow((v + .055f) / 1.055f, 2.4f);
        }
        return values;
    }();
    auto channel = [&](unsigned char value) { return linear ? value / 255.f : decoded[value]; };
    auto texel = [&](int x, int y) {
        size_t i = 3 * (size_t((y + height) % height) * width + (x + width) % width);
        return RGB{channel(pixels[i]), channel(pixels[i + 1]), channel(pixels[i + 2])};
    };
    float x = (uv.x - std::floor(uv.x)) * width - .5f;
    float y = (1 - (uv.y - std::floor(uv.y))) * height - .5f;
    int i = std::floor(x), j = std::floor(y);
    float a = x - i, b = y - j;
    return (texel(i, j) * (1 - a) + texel(i + 1, j) * a) * (1 - b) +
           (texel(i, j + 1) * (1 - a) + texel(i + 1, j + 1) * a) * b;
}

EnvironmentMap::EnvironmentMap(const std::string &filename, float scale, float degrees)
    : rotation(degrees * pi / 180) {
    Imf::RgbaInputFile input(filename.c_str());
    auto window = input.dataWindow();
    size = window.max.x + 1;
    if (window.min.x || window.min.y || window.max.y != size - 1 || size <= 0 || scale < 0)
        throw std::invalid_argument("Expected square equal-area environment at origin");
    std::vector<Imf::Rgba> data(size_t(size) * size);
    input.setFrameBuffer(data.data(), 1, size);
    input.readPixels(0, size - 1);
    // Match the RGB film primaries while preserving the light white point.
    Imath::M44f toFilm;
    if (Imf::hasChromaticities(input.header())) {
        toFilm = Imf::RGBtoXYZ(Imf::chromaticities(input.header()), 1) *
                 Imf::XYZtoRGB(Imf::Chromaticities{}, 1);
    }
    cumulative.push_back(0);
    for (auto &value : data) {
        auto rgb = Imath::V3f(value.r, value.g, value.b) * toFilm;
        RGB color = RGB{rgb.x, rgb.y, rgb.z} * scale;
        if (!color.finite())
            throw std::invalid_argument("Invalid environment pixel");
        color = {std::max(color.r, 0.f), std::max(color.g, 0.f), std::max(color.b, 0.f)};
        pixels.push_back(color);
        cumulative.push_back(cumulative.back() +
                             std::max(0.f, .2126f * color.r + .7152f * color.g + .0722f * color.b));
    }
    if (cumulative.back() == 0)
        throw std::invalid_argument("Black environment map");
}

// The CDF residual is uniform inside the chosen texel along x.
Vec3 EnvironmentMap::sample(float u, float v) const {
    if (!(u >= 0 && u < 1 && v >= 0 && v < 1))
        throw std::invalid_argument("Expected samples in [0,1)");
    double target = u * cumulative.back();
    size_t i =
        std::upper_bound(cumulative.begin(), cumulative.end(), target) - cumulative.begin() - 1;
    float residual = (target - cumulative[i]) / (cumulative[i + 1] - cumulative[i]);
    float x = 2 * (i % size + residual) / size - 1, y = 2 * (i / size + v) / size - 1;
    float diagonal = 1 - std::abs(x) - std::abs(y);
    float radius = 1 - std::abs(diagonal);
    float phi = (1 + (radius > 0 ? (std::abs(y) - std::abs(x)) / radius : 0)) * pi / 4;
    float distance = radius * std::sqrt(2 - radius * radius);
    float a = std::copysign(std::cos(phi) * distance, x),
          b = std::copysign(std::sin(phi) * distance, y);
    return {a * std::cos(rotation) - b * std::sin(rotation),
            a * std::sin(rotation) + b * std::cos(rotation),
            std::copysign(1 - radius * radius, diagonal)};
}

size_t EnvironmentMap::index(Vec3 direction) const {
    float x = direction.x * std::cos(rotation) + direction.y * std::sin(rotation);
    float y = direction.y * std::cos(rotation) - direction.x * std::sin(rotation);
    float radius = std::sqrt(std::max(0.f, 1 - std::abs(direction.z)));
    float b = radius * std::atan2(std::abs(y), std::abs(x)) * 2 / pi, a = radius - b;
    if (direction.z < 0) {
        std::swap(a, b);
        a = 1 - a;
        b = 1 - b;
    }
    auto coordinate = [&](float t) { return std::clamp(int((1 + t) * .5f * size), 0, size - 1); };
    return size_t(coordinate(std::copysign(b, y))) * size + coordinate(std::copysign(a, x));
}

float EnvironmentMap::pdf(Vec3 direction) const {
    size_t i = index(direction);
    return float((cumulative[i + 1] - cumulative[i]) / cumulative.back() * pixels.size() /
                 (4 * pi));
}

} // namespace lux
