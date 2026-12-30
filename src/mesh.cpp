#include "mesh.hpp"

#include <algorithm>
#include <cmath>

namespace lux {

float Hit::opacity() const {
    if (!mesh->hasOpacity())
        return 1;
    auto c = mesh->opacity.lookup(uv);
    return std::clamp(.2126f * c.r + .7152f * c.g + .0722f * c.b, 0.f, 1.f);
}

RGB Hit::emitted(Vec3 outgoing) const {
    return dot(geometricNormal, outgoing) > 0 ? mesh->emission : RGB{};
}

Ray Hit::spawnRay(Vec3 direction) const {
    return {LightReference(*this).offsetOrigin(direction), direction};
}

Point LightReference::offsetOrigin(Vec3 direction) const {
    auto [x, y, z] = position;
    const float magnitude = std::max({std::abs(x), std::abs(y), std::abs(z)});
    // Match Mitsuba's scale-aware float32 surface-origin displacement.
    const float epsilon = (1500.f * 0x1p-24f) * (1 + magnitude);
    return position + normal * std::copysign(epsilon, dot(normal, direction));
}

Vec3 Hit::facingNormal(Vec3 outgoing) const {
    const bool front = dot(geometricNormal, outgoing) > 0;
    const Vec3 normal = front ? shadingNormal : -shadingNormal;
    if (dot(normal, outgoing) > 0)
        return normal;
    return front ? geometricNormal : -geometricNormal;
}

const Medium *Hit::mediumAfterCrossing(Vec3 direction, const Medium *current) const {
    if (!mesh->isMediumBoundary())
        return current;
    return dot(direction, geometricNormal) < 0 ? mesh->interior : mesh->exterior;
}

} // namespace lux
