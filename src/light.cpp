#include "light.hpp"

#include "texture.hpp"

#include <cmath>
#include <utility>

namespace lux {
namespace {

class SurfaceLight final : public Light {
    const Mesh &mesh;

  public:
    explicit SurfaceLight(const Mesh &mesh) : mesh(mesh) {}

    std::optional<EmitterRecord> sample(const LightReference &reference, Vec2 u) const override {
        return mesh.sample(reference, u);
    }

    RGB evaluate(Vec3 wi, const Hit *lightHit) const override {
        return lightHit && lightHit->mesh == &mesh ? lightHit->emitted(-wi) : RGB{};
    }

    float pdf(Point origin, Vec3, const Hit *lightHit) const override {
        return lightHit && lightHit->mesh == &mesh ? mesh.pdf(origin, *lightHit) : 0;
    }
};

class EnvironmentLight final : public Light {
    RGB background{};
    std::unique_ptr<const EnvironmentMap> map;

  public:
    explicit EnvironmentLight(RGB background) : background(background) {}

    explicit EnvironmentLight(std::unique_ptr<const EnvironmentMap> map) : map(std::move(map)) {}

    std::optional<EmitterRecord> sample(const LightReference &reference, Vec2 u) const override {
        Vec3 wi = map ? map->sample(u.x, u.y) : sphere(u.x, u.y);
        float density = pdf(reference.position, wi, nullptr);
        if (density <= 0)
            return std::nullopt;
        return EmitterRecord{
            wi, evaluate(wi, nullptr) / density, density, {reference.offsetOrigin(wi), wi}};
    }

    RGB evaluate(Vec3 wi, const Hit *) const override {
        return map ? map->evaluate(wi) : background;
    }

    float pdf(Point, Vec3 wi, const Hit *) const override {
        return map ? map->pdf(wi) : 1 / (4 * pi);
    }
};

class DeltaLight : public Light {
  public:
    RGB evaluate(Vec3, const Hit *) const final { return {}; }

    float pdf(Point, Vec3, const Hit *) const final { return 0; }
};

class PointLight final : public DeltaLight {
    Point position;
    RGB intensity;

  public:
    PointLight(Point position, RGB intensity) : position(position), intensity(intensity) {}

    std::optional<EmitterRecord> sample(const LightReference &reference, Vec2) const override {
        Vec3 toLight = position - reference.position;
        float distanceSquared = dot(toLight, toLight);
        if (distanceSquared == 0)
            return std::nullopt;
        Vec3 wi = toLight / std::sqrt(distanceSquared);
        Point origin = reference.offsetOrigin(wi);
        return EmitterRecord{
            wi, intensity / distanceSquared, 0, {origin, position - origin, 1 - 2e-6f}};
    }
};

class DistantLight final : public DeltaLight {
    Vec3 direction;
    RGB intensity;

  public:
    DistantLight(Vec3 direction, RGB intensity) : direction(direction), intensity(intensity) {}

    std::optional<EmitterRecord> sample(const LightReference &reference, Vec2) const override {
        return EmitterRecord{
            direction, intensity, 0, {reference.offsetOrigin(direction), direction}};
    }
};

} // namespace

std::unique_ptr<Light> makeSurfaceLight(const Mesh &mesh) {
    return std::make_unique<SurfaceLight>(mesh);
}

std::unique_ptr<Light> makeEnvironmentLight(RGB background) {
    return std::make_unique<EnvironmentLight>(background);
}

std::unique_ptr<Light> makeEnvironmentLight(std::unique_ptr<const EnvironmentMap> map) {
    return std::make_unique<EnvironmentLight>(std::move(map));
}

std::unique_ptr<Light> makePointLight(Point position, RGB intensity) {
    return std::make_unique<PointLight>(position, intensity);
}

std::unique_ptr<Light> makeDistantLight(Vec3 direction, RGB intensity) {
    return std::make_unique<DistantLight>(direction, intensity);
}

} // namespace lux
