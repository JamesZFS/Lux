#pragma once

#include "bsdf.hpp"
#include "camera.hpp"

#include <memory>
#include <optional>

namespace lux {

using Material = std::shared_ptr<const BSDF>;

class Medium;
class Mesh;

struct Hit {
    float distance;
    Point position;
    Vec3 geometricNormal, shadingNormal;
    Vec2 uv;
    const Mesh *mesh;

    float opacity() const;
    RGB emitted(Vec3 outgoing) const;
    Point offsetOrigin(Vec3 direction) const;
};

struct EmitterRecord {
    Vec3 wi;
    RGB weight; // Incident radiance divided by the conditional sampling density or mass.
    float pdf;  // Solid-angle density. Zero for a delta light sample.
    Ray shadowRay;
    const Mesh *shadowTarget = nullptr; // If set, the first hit must be this emitter.
};

class Mesh {
  public:
    struct Intersection {
        float distance;
        unsigned primitive;
        Vec2 barycentrics;
        Vec3 normal;
        const Transform *instance;
    };

    Material material;
    Texture alpha, opacity;
    RGB absorption{}, emission{};
    const Medium *interior = nullptr, *exterior = nullptr;

    bool isMediumBoundary() const { return interior != exterior; }

    virtual ~Mesh() = default;
    virtual Bounds bounds() const = 0;
    // Complete the surface interaction from the acceleration structure's closest hit.
    virtual void surfaceHit(const Ray &ray, const Intersection &intersection, Hit &hit) const = 0;
    // Sample a direction toward the emitter and return its weight and density.
    virtual std::optional<EmitterRecord> sample(const Hit &reference, Vec2 u) const = 0;
    // Compute the solid-angle density of a previously sampled direction toward the emitter.
    virtual float pdf(Point origin, const Hit &lightHit) const = 0;

    bool hasAlpha() const { return bool(alpha.image); }

    bool hasOpacity() const { return bool(opacity.image); }

    bool hasAbsorption() const { return absorption.maxChannel() > 0; }

    bool isEmitter() const { return emission.maxChannel() > 0; }
};

} // namespace lux
