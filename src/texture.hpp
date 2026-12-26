#pragma once
#include "math.hpp"
#include "rgb.hpp"
#include <memory>
#include <string>
#include <vector>

namespace lux {

class Image {
    int width, height;
    std::vector<unsigned char> pixels;

  public:
    explicit Image(const std::string &filename);
    RGB lookup(Vec2 uv, bool linear) const;
};

struct Texture {
    std::shared_ptr<const Image> image;
    Vec2 scale{1, 1}, offset{};
    float multiplier = 1;
    bool linear = false;

    RGB lookup(Vec2 uv) const {
        return image->lookup({scale.x * uv.x + offset.x, scale.y * uv.y + offset.y}, linear) *
               multiplier;
    }
};

// PBRT v4 infinite lights store equal solid angle per square texel.
class EnvironmentMap {
    int size;
    float rotation;
    std::vector<RGB> pixels;
    std::vector<double> cumulative;
    size_t index(Vec3 direction) const;

  public:
    EnvironmentMap(const std::string &filename, float scale, float degrees);
    Vec3 sample(float u, float v) const;
    float pdf(Vec3 direction) const;

    RGB evaluate(Vec3 direction) const { return pixels[index(direction)]; }
};

} // namespace lux
