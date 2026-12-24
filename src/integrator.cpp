#include "integrator.hpp"

namespace vr {
namespace {

float powerHeuristic(float sampledPdf, float competingPdf) {
    double sampledSquared = double(sampledPdf) * sampledPdf;
    double competingSquared = double(competingPdf) * competingPdf;
    return float(sampledSquared / (sampledSquared + competingSquared));
}

Point offsetRayOrigin(const Hit &hit, Vec3 wi) {
    auto [x, y, z] = hit.position;
    float epsilon = 2e-6f * std::max({1.f, std::abs(x), std::abs(y), std::abs(z)});
    return hit.position +
           hit.geometricNormal * std::copysign(epsilon, dot(hit.geometricNormal, wi));
}

// Solid angle of a sphere seen from an exterior point. The rationalized
// expression avoids cancellation when a distant light subtends a small cone.
float coneHeight(Vec3 toCenter, float radius) {
    float sinSquared = radius * radius / dot(toCenter, toCenter);
    return sinSquared / (1 + std::sqrt(std::max(0.f, 1 - sinSquared)));
}

// One uniformly chosen light. Continuous PDFs are measured in solid angle.
RGB directRadiance(const Scene &scene, const Hit &hit, Vec3 wo, Vec3 normal, Sampler &rng,
                   bool useMIS) {
    if (scene.lights.empty())
        return {};
    double choice = double(rng.next()) * scene.lightCDF.back();
    auto index = std::upper_bound(scene.lightCDF.begin(), scene.lightCDF.end(), choice) -
                 scene.lightCDF.begin();
    const auto &light = scene.lights[index];
    auto [u, v] = rng.pair();
    Vec3 wi;
    float pdf = light.selectionWeight / scene.lightSelectionTotal();
    RGB emittedRadiance = light.intensity;
    Ray shadow;
    if (light.kind == Light::Environment) {
        wi = scene.environmentMap ? scene.environmentMap->sample(u, v) : sphere(u, v);
        pdf *= scene.skyPdf(wi);
        if (pdf <= 0)
            return {};
        emittedRadiance = scene.sky(wi);
        shadow = {offsetRayOrigin(hit, wi), wi};
    } else if (light.kind == Light::Distant) {
        wi = light.normal;
        shadow = {offsetRayOrigin(hit, wi), wi};
        useMIS = false;
    } else if (light.kind == Light::Sphere) {
        Vec3 toCenter = light.position - hit.position;
        if (dot(toCenter, toCenter) <= light.radius * light.radius)
            return {};
        float height = coneHeight(toCenter, light.radius);
        float offsetCos = u * height;
        float sine = std::sqrt(offsetCos * (2 - offsetCos));
        wi = Frame(unit(toCenter))
                 .world({sine * std::cos(2 * pi * v), sine * std::sin(2 * pi * v), 1 - offsetCos});
        pdf /= 2 * pi * height;
        shadow = {offsetRayOrigin(hit, wi), wi};
    } else {
        Point p = light.position;
        if (light.kind == Light::Area) {
            if (u + v > 1) {
                u = 1 - u;
                v = 1 - v;
            }
            p = p + light.edge1 * u + light.edge2 * v;
        }
        auto to = p - hit.position;
        float d2 = dot(to, to);
        if (d2 == 0)
            return {};
        wi = to / std::sqrt(d2);
        if (light.kind == Light::Area) {
            float lightCosine = dot(light.normal, -wi);
            if (lightCosine <= 0)
                return {};
            pdf *= d2 / (light.area * lightCosine);
        } else {
            emittedRadiance /= d2;
            useMIS = false;
        }
        auto origin = offsetRayOrigin(hit, wi);
        shadow = {origin, p - origin, 1 - 2e-6f};
    }
    float surfaceCosine = dot(normal, wi);
    const BSDF &bsdf = *hit.mesh->material;
    if ((surfaceCosine <= 0 && !bsdf.twoSided()) ||
        surfaceCosine * dot(hit.geometricNormal, wi) * dot(hit.geometricNormal, normal) <= 0)
        return {};
    float visibility = light.kind == Light::Sphere
                           ? float(scene.visibleSphere(shadow, light.geometryIndex))
                           : scene.visibility(shadow);
    if (visibility <= 0)
        return {};
    float weight = useMIS ? powerHeuristic(pdf, bsdf.pdf(wo, wi, normal)) : 1;
    return bsdf.evaluate(wo, wi, normal, hit.uv) * std::abs(surfaceCosine) * emittedRadiance *
           (weight * visibility) / pdf;
}

Vec3 facingNormal(const Hit &hit, Vec3 wo) {
    const bool front = dot(hit.geometricNormal, wo) > 0;
    const Vec3 normal = front ? hit.shadingNormal : -hit.shadingNormal;
    if (dot(normal, wo) > 0)
        return normal;
    return front ? hit.geometricNormal : -hit.geometricNormal;
}

RGB emitted(const Hit &hit, Vec3 wo) {
    return dot(hit.geometricNormal, wo) > 0 ? hit.mesh->emission : RGB{};
}

// Both path estimators use the same BSDF random walk and roulette policy.
struct PathState {
    Ray ray;
    RGB throughput = RGB::gray(1);
    float previousPdf = 0;
    RGB absorption{};

    void attenuate(float distance) {
        if (absorption.maxChannel() == 0)
            return;
        throughput *= RGB{std::exp(-absorption.r * distance), std::exp(-absorption.g * distance),
                          std::exp(-absorption.b * distance)};
    }

    // Intersect the ray with the scene, attenuating throughput by absorption along the way.
    bool intersect(const Scene &scene, Hit &hit, Sampler &rng) {
        while (scene.intersect(ray, hit)) {
            attenuate(hit.distance);
            if (!hit.mesh->opacity.image || rng.next() < hit.opacity())
                return true;
            ray.origin = offsetRayOrigin(hit, ray.direction);
        }
        return false;
    }

    // At a surface intersection, sample the BSDF and update the ray, throughput, and absorption. Return false if the path
    //  terminates due to zero throughput or Russian roulette.
    bool advance(const Hit &hit, Vec3 normal, Sampler &rng, bool roulette) {
        const Vec3 wo = -ray.direction;
        const float cosine = dot(hit.geometricNormal, wo);
        const auto sample = hit.mesh->material->sample(wo, normal, cosine > 0, rng, hit.uv);
        if ((dot(sample.wi, hit.geometricNormal) * cosine < 0) != sample.transmission)
            return false;

        throughput *= sample.weight;
        if (throughput.maxChannel() == 0)
            return false;

        if (sample.transmission && hit.mesh->absorption.maxChannel() > 0)
            absorption = cosine > 0 ? hit.mesh->absorption : RGB{};
        previousPdf = sample.pdf;
        ray = {offsetRayOrigin(hit, sample.wi), sample.wi};
        if (roulette) {
            const float survive = std::clamp(throughput.maxChannel(), .05f, .95f);
            if (rng.next() >= survive)
                return false;
            throughput /= survive;
        }
        return true;
    }
};

} // namespace

RGB NormalIntegrator::radiance(const Scene &scene, Ray ray, Sampler &) const {
    Hit hit;
    if (!scene.intersect(ray, hit))
        return {};
    auto [x, y, z] = hit.shadingNormal + Vec3{1, 1, 1};
    return RGB{x, y, z} * .5f;
}

RGB DepthIntegrator::radiance(const Scene &scene, Ray ray, Sampler &) const {
    Hit hit;
    return scene.intersect(ray, hit) ? RGB::gray(hit.distance) : RGB{};
}

#if 1
RGB DirectIntegrator::radiance(const Scene &scene, Ray ray, Sampler &rng) const {
    Hit hit;
    if (!scene.intersect(ray, hit))
        return scene.sky(ray.direction);

    const Vec3 wo = -ray.direction;
    RGB radianceEstimate = emitted(hit, wo);
    if (settings.depth > 0 && !hit.mesh->material->delta())
        radianceEstimate += directRadiance(scene, hit, wo, facingNormal(hit, wo), rng, false);
    return radianceEstimate;
}
#else  // My implementation
RGB DirectIntegrator::radiance(const Scene &scene, Ray ray, Sampler &rng) const {
    PathState path{ray};
    Hit hit;
    int depth = 0;
    while (depth++ < settings.depth) {
        if (!scene.intersect(ray, hit)) {
            return path.throughput * scene.sky(path.ray.direction);
        }
        const auto &mat = hit.mesh->material;
        Vec3 wo = -path.ray.direction;
        if (!mat->delta()) { // diffuse surface
            auto const &light = scene.lights[0];

            // return path.throughput * (hit.mesh->emission + directRadiance(scene, hit, wo,
            // facingNormal(hit, wo), rng, false));
        }
        path.advance(hit, hit.shadingNormal, rng, false);
    }
    return {};
}
#endif

#if 1
RGB SimplePathIntegrator::radiance(const Scene &scene, Ray ray, Sampler &rng) const {
    PathState path{ray};
    RGB radianceEstimate{};
    for (int depth = 0;; ++depth) {
        Hit hit;
        if (!path.intersect(scene, hit, rng)) {
            radianceEstimate += path.throughput * scene.sky(path.ray.direction);
            break;
        }
        const Vec3 wo = -path.ray.direction;
        radianceEstimate += path.throughput * emitted(hit, wo);
        if (depth >= settings.depth)
            break;

        if (!path.advance(hit, facingNormal(hit, wo), rng, depth + 1 >= settings.rrDepth))
            break;
    }
    return radianceEstimate;
}
#else  // My implementation
RGB SimplePathIntegrator::radiance(const Scene &scene, Ray ray, Sampler &rng) const {
    PathState path(ray);
    Hit hit; 
    RGB L;
    for (int depth = 0; depth < settings.depth; ++depth) {
        if (!path.intersect(scene, hit, rng)) {
            return L += path.throughput * scene.sky(path.ray.direction);
        }
        Vec3 wo = -path.ray.direction;
        L += path.throughput * emitted(hit, wo);
        // Sample BSDF
        bool entering = dot(wo, hit.geometricNormal) > 0;
        ScatterRecord sample = hit.mesh->material->sample(wo, facingNormal(hit, wo), entering, rng, hit.uv);
        path.ray.origin = offsetRayOrigin(hit, sample.wi);
        path.ray.direction = sample.wi;
        path.throughput *= sample.weight;
        if (sample.transmission && hit.mesh->absorption.maxChannel() > 0)
            path.absorption = entering ? hit.mesh->absorption : RGB{};
        // Russian Roulette
        if (depth >= settings.rrDepth) {
            float surviveProba = std::clamp(path.throughput.maxChannel(), 0.05f, 0.95f);
            if (rng.next() > surviveProba) break;
            path.throughput /= surviveProba;
        }
    }
    return L;
}
#endif

RGB PathIntegrator::radiance(const Scene &scene, Ray ray, Sampler &rng) const {
    PathState path{ray};
    RGB radianceEstimate{};
    for (int depth = 0;; ++depth) {
        Hit hit;
        if (!path.intersect(scene, hit, rng)) {
            if (scene.environmentMap || scene.environment.maxChannel() > 0) {
                const float weight =
                    path.previousPdf > 0
                        ? powerHeuristic(path.previousPdf, scene.skyPdf(path.ray.direction) /
                                                               scene.lightSelectionTotal())
                        : 1;
                radianceEstimate += path.throughput * scene.sky(path.ray.direction) * weight;
            }
            break;
        }

        // Camera and specular hits have no competing continuous light sample.
        const Vec3 wo = -path.ray.direction;
        const float lightCosine = dot(hit.geometricNormal, wo);
        if (hit.mesh->emission.maxChannel() > 0 && lightCosine > 0) {
            float weight = 1;
            if (path.previousPdf > 0) {
                const float lightPdf =
                    hit.mesh->radius > 0
                        ? 1 / (scene.lightSelectionTotal() * 2 * pi *
                               coneHeight(hit.mesh->center - path.ray.origin, hit.mesh->radius))
                        : hit.distance * hit.distance /
                              (hit.mesh->emitterArea * lightCosine * scene.lightSelectionTotal());
                weight = powerHeuristic(path.previousPdf, lightPdf);
            }
            radianceEstimate += path.throughput * hit.mesh->emission * weight;
        }
        if (depth >= settings.depth)
            break;

        const Vec3 normal = facingNormal(hit, wo);
        if (!hit.mesh->material->delta())
            radianceEstimate += path.throughput * directRadiance(scene, hit, wo, normal, rng, true);
        if (!path.advance(hit, normal, rng, depth + 1 >= settings.rrDepth))
            break;
    }
    return radianceEstimate;
}

std::unique_ptr<Integrator> makeIntegrator(std::string_view name, Settings settings) {
    if (name == "normal")
        return std::make_unique<NormalIntegrator>();
    if (name == "depth")
        return std::make_unique<DepthIntegrator>();
    if (name == "direct")
        return std::make_unique<DirectIntegrator>(settings);
    if (name == "simplepath")
        return std::make_unique<SimplePathIntegrator>(settings);
    if (name == "path")
        return std::make_unique<PathIntegrator>(settings);
    throw std::invalid_argument("Unknown integrator " + std::string(name));
}

} // namespace vr
