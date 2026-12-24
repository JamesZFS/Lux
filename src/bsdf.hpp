#pragma once
#include "sampler.hpp"
#include "texture.hpp"

namespace vr {

// Both directions point away from the surface. The shading normal faces wo.
struct ScatterRecord {
    Vec3 wi;
    RGB weight; // f |cos theta| / pdf, including the branch probability
    float pdf;  // Solid-angle density, zero for delta events
    bool transmission = false;
};

class BSDF {
  public:
    virtual ~BSDF() = default;
    virtual ScatterRecord sample(Vec3 wo, Vec3 n, bool entering, Sampler &rng, Vec2 = {}) const = 0;

    virtual bool twoSided() const { return false; }

    virtual bool delta() const { return true; }

    virtual RGB evaluate(Vec3, Vec3, Vec3, Vec2 = {}) const { return {}; }

    virtual float pdf(Vec3, Vec3, Vec3) const { return {}; }
};

class DiffuseBSDF final : public BSDF {
    RGB albedo;
    Texture texture;

    RGB reflectance(Vec2 uv) const { return texture.image ? albedo * texture.lookup(uv) : albedo; }

  public:
    explicit DiffuseBSDF(RGB r, Texture map = {}) : albedo(r), texture(map) {}

    bool delta() const override { return false; }

    RGB evaluate(Vec3, Vec3 wi, Vec3 normal, Vec2 uv = {}) const override {
        return dot(normal, wi) > 0 ? reflectance(uv) / pi : RGB{};
    }

    float pdf(Vec3, Vec3 wi, Vec3 normal) const override {
        return std::max(dot(normal, wi), 0.f) / pi;
    }

    ScatterRecord sample(Vec3, Vec3 n, bool, Sampler &rng, Vec2 uv = {}) const override {
        auto [u, v] = rng.pair();
        Vec3 local = cosineHemisphere(u, v);
        return {Frame(n).world(local), reflectance(uv), local.z / pi};
    }
};

class MirrorBSDF final : public BSDF {
    RGB reflectance;

  public:
    explicit MirrorBSDF(RGB r) : reflectance(r) {}

    ScatterRecord sample(Vec3 wo, Vec3 n, bool, Sampler &, Vec2 = {}) const override {
        return {n * (2 * dot(wo, n)) - wo, reflectance, 0};
    }
};

class DielectricBSDF final : public BSDF {
    RGB tint;
    float index;

  public:
    DielectricBSDF(RGB r, float eta) : tint(r), index(eta) {}

    ScatterRecord sample(Vec3 wo, Vec3 n, bool entering, Sampler &rng, Vec2 = {}) const override {
        float c = std::clamp(dot(wo, n), 0.f, 1.f);
        Vec3 reflected = n * (2 * c) - wo;
        // Sample Fresnel branches with physical probabilities. eta is incident / transmitted.
        float eta = entering ? 1 / index : index;
        float sin2 = eta * eta * (1 - c * c);
        if (sin2 >= 1)
            return {reflected, tint, 0};
        float t = std::sqrt(1 - sin2);
        float rs = (eta * c - t) / (eta * c + t), rp = (c - eta * t) / (c + eta * t);
        if (rng.next() < .5f * (rs * rs + rp * rp))
            return {reflected, tint, 0};
        // Radiance transport scales by eta^2 at refraction.
        return {unit((n * c - wo) * eta - n * t), tint * eta * eta, 0, true};
    }
};

enum class SmithMasking { Correlated, Separable };

// Isotropic Trowbridge-Reitz (GGX) and RGB conductor Fresnel.
class ConductorBSDF final : public BSDF {
    RGB eta, absorption;
    float alpha;
    SmithMasking masking;

    RGB fresnel(float cosine) const {
        auto channel = [cosine](double index, double k) {
            double cos2 = cosine * cosine, sin2 = 1 - cos2;
            double real = index * index - k * k - sin2;
            double magnitude = std::hypot(real, 2 * index * k);
            double twiceACos = 2 * cosine * std::sqrt(std::max(0., (magnitude + real) * .5));
            double sum = magnitude + cos2;
            double rs = (sum - twiceACos) / (sum + twiceACos);
            double term = cos2 * magnitude + sin2 * sin2;
            double rp = rs * (term - twiceACos * sin2) / (term + twiceACos * sin2);
            return float(.5 * (rs + rp));
        };
        return {channel(eta.r, absorption.r), channel(eta.g, absorption.g),
                channel(eta.b, absorption.b)};
    }

    float distribution(Vec3 halfVector, Vec3 normal) const {
        Vec3 tangent = cross(halfVector, normal);
        float scaledCos = alpha * dot(normal, halfVector);
        float denominator = dot(tangent, tangent) + scaledCos * scaledCos;
        return alpha * alpha / (pi * denominator * denominator);
    }

    float projectedArea(float cosine) const {
        return std::sqrt(alpha * alpha + (1 - alpha * alpha) * cosine * cosine);
    }

  public:
    ConductorBSDF(RGB index, RGB k, float roughness,
                  SmithMasking masking = SmithMasking::Correlated)
        : eta(index), absorption(k), alpha(roughness), masking(masking) {
        if (!(alpha > 0 && alpha <= 1))
            throw std::invalid_argument("Expected GGX roughness in (0,1]");
    }

    bool delta() const override { return false; }

    RGB evaluate(Vec3 wo, Vec3 wi, Vec3 normal, Vec2 = {}) const override {
        float outgoing = dot(normal, wo), incoming = dot(normal, wi);
        if (outgoing <= 0 || incoming <= 0)
            return {};
        Vec3 halfVector = unit(wo + wi);
        const float projectedOutgoing = projectedArea(outgoing);
        const float projectedIncoming = projectedArea(incoming);
        // Divide the Smith term by 4 cos(theta_o) cos(theta_i) algebraically,
        // avoiding a division by small cosines at grazing angles.
        const float denominator =
            masking == SmithMasking::Separable
                ? (outgoing + projectedOutgoing) * (incoming + projectedIncoming)
                : 2 * (incoming * projectedOutgoing + outgoing * projectedIncoming);
        return fresnel(std::clamp(dot(wo, halfVector), 0.f, 1.f)) *
               (distribution(halfVector, normal) / denominator);
    }

    float pdf(Vec3 wo, Vec3 wi, Vec3 normal) const override {
        float outgoing = dot(normal, wo);
        if (outgoing <= 0 || dot(normal, wi) <= 0)
            return 0;
        return distribution(unit(wo + wi), normal) / (2 * (outgoing + projectedArea(outgoing)));
    }

    ScatterRecord sample(Vec3 wo, Vec3 normal, bool, Sampler &rng, Vec2 = {}) const override {
        // Sample visible GGX normals via a spherical cap in stretched space.
        auto stretch = [&](Vec3 v) { return v * alpha + normal * ((1 - alpha) * dot(normal, v)); };
        Vec3 view = unit(stretch(wo));
        auto [u, v] = rng.pair();
        float cosine = 1 - u * (1 + std::min(1.f, dot(view, normal)));
        float sine = std::sqrt(std::max(0.f, 1 - cosine * cosine));
        Vec3 cap =
            Frame(normal).world({sine * std::cos(2 * pi * v), sine * std::sin(2 * pi * v), cosine});
        Vec3 halfVector = unit(stretch(view + cap));
        Vec3 wi = halfVector * (2 * dot(wo, halfVector)) - wo;
        float density = pdf(wo, wi, normal);
        if (density <= 0)
            return {};
        return {wi, evaluate(wo, wi, normal) * (dot(normal, wi) / density), density};
    }
};

// Single-interface approximation to coated diffuse. The two proposals
// share a solid-angle PDF, including when the light sampler evaluates it.
class CoatedDiffuseBSDF final : public BSDF {
    DiffuseBSDF base;
    ConductorBSDF interface;
    static constexpr float glossyProbability = .25f;

  public:
    CoatedDiffuseBSDF(RGB reflectance, float roughness, Texture map = {})
        : base(reflectance, map), interface(RGB::gray(1.5f), {}, roughness) {}

    bool delta() const override { return false; }

    RGB evaluate(Vec3 wo, Vec3 wi, Vec3 n, Vec2 uv = {}) const override {
        // Schlick transmission through the coat on both legs.
        auto transmission = [](float cosine) {
            float x = 1 - std::clamp(cosine, 0.f, 1.f);
            return .96f * (1 - x * x * x * x * x);
        };
        return base.evaluate(wo, wi, n, uv) *
                   (transmission(dot(wo, n)) * transmission(dot(wi, n))) +
               interface.evaluate(wo, wi, n);
    }

    float pdf(Vec3 wo, Vec3 wi, Vec3 n) const override {
        return (1 - glossyProbability) * base.pdf(wo, wi, n) +
               glossyProbability * interface.pdf(wo, wi, n);
    }

    ScatterRecord sample(Vec3 wo, Vec3 n, bool entering, Sampler &rng,
                         Vec2 uv = {}) const override {
        auto record = rng.next() < glossyProbability ? interface.sample(wo, n, entering, rng)
                                                     : base.sample(wo, n, entering, rng, uv);
        if (!record.pdf)
            return {};
        record.pdf = pdf(wo, record.wi, n);
        record.weight = evaluate(wo, record.wi, n, uv) * (dot(n, record.wi) / record.pdf);
        return record;
    }
};

class DiffuseTransmissionBSDF final : public BSDF {
    RGB reflection, transmission;
    Texture reflectedMap, transmittedMap;

    RGB coefficient(bool transmit, Vec2 uv) const {
        auto &map = transmit ? transmittedMap : reflectedMap;
        RGB value = transmit ? transmission : reflection;
        return map.image ? value * map.lookup(uv) : value;
    }

  public:
    DiffuseTransmissionBSDF(RGB r, RGB t, Texture a = {}, Texture b = {})
        : reflection(r), transmission(t), reflectedMap(a), transmittedMap(b) {}

    bool delta() const override { return false; }

    bool twoSided() const override { return true; }

    RGB evaluate(Vec3, Vec3 wi, Vec3 n, Vec2 uv = {}) const override {
        return coefficient(dot(wi, n) < 0, uv) / pi;
    }

    float pdf(Vec3, Vec3 wi, Vec3 n) const override { return std::abs(dot(wi, n)) / (2 * pi); }

    ScatterRecord sample(Vec3, Vec3 n, bool, Sampler &rng, Vec2 uv = {}) const override {
        auto [u, v] = rng.pair();
        bool transmit = rng.next() < .5f;
        Vec3 local = cosineHemisphere(u, v);
        return {Frame(transmit ? -n : n).world(local), coefficient(transmit, uv) * 2,
                local.z / (2 * pi), transmit};
    }
};

} // namespace vr
