#pragma once

#include "mesh.hpp"

#include <memory>
#include <optional>

namespace lux {

class EnvironmentMap;

class Light {
  public:
    virtual ~Light() = default;
    virtual std::optional<EmitterRecord> sample(const LightReference &reference, Vec2 u) const = 0;
    // Direction points toward the light. A surface emitter also needs its hit.
    virtual RGB evaluate(Vec3 wi, const Hit *lightHit = nullptr) const = 0;
    virtual float pdf(Point origin, Vec3 wi, const Hit *lightHit = nullptr) const = 0;
};

std::unique_ptr<Light> makeSurfaceLight(const Mesh &mesh);
std::unique_ptr<Light> makeEnvironmentLight(RGB background);
std::unique_ptr<Light> makeEnvironmentLight(std::unique_ptr<const EnvironmentMap> map);
std::unique_ptr<Light> makePointLight(Point position, RGB intensity);
std::unique_ptr<Light> makeDistantLight(Vec3 direction, RGB intensity);

} // namespace lux
