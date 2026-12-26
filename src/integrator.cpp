#include "integrator.hpp"
#include "medium.hpp"
#include <format>

namespace lux {
namespace {

float powerHeuristic(float sampledPdf, float competingPdf) {
    double sampledSquared = double(sampledPdf) * sampledPdf;
    double competingSquared = double(competingPdf) * competingPdf;
    return float(sampledSquared / (sampledSquared + competingSquared));
}

RGB directRadiance(const Scene &scene, const Hit &hit, Vec3 wo, Vec3 normal, Sampler &rng,
                   bool useMIS) {
    auto [light, selectionPdf] = scene.selectLight(rng);
    if (!light)
        return {};
    auto sample = light->sample(hit, rng.pair());
    if (!sample)
        return {};

    Vec3 wi = sample->wi;
    float surfaceCosine = dot(normal, wi);
    const BSDF &bsdf = *hit.mesh->material;
    if ((surfaceCosine <= 0 && !bsdf.twoSided()) ||
        surfaceCosine * dot(hit.geometricNormal, wi) * dot(hit.geometricNormal, normal) <= 0)
        return {};
    float visibility = scene.visibility(*sample);
    if (visibility <= 0)
        return {};

    float misWeight = 1;
    if (useMIS && sample->pdf > 0)
        misWeight = powerHeuristic(selectionPdf * sample->pdf, bsdf.pdf(wo, wi, normal));
    return bsdf.evaluate(wo, wi, normal, hit.uv) * std::abs(surfaceCosine) * sample->weight *
           (misWeight * visibility / selectionPdf);
}

Vec3 facingNormal(const Hit &hit, Vec3 wo) {
    const bool front = dot(hit.geometricNormal, wo) > 0;
    const Vec3 normal = front ? hit.shadingNormal : -hit.shadingNormal;
    if (dot(normal, wo) > 0)
        return normal;
    return front ? hit.geometricNormal : -hit.geometricNormal;
}

// Both path estimators use the same BSDF random walk and roulette policy.
struct PathState {
    Ray ray;
    RGB throughput = RGB::gray(1);
    float previousPdf = 0;
    RGB absorption{};

    void attenuate(float distance) {  // ! bad design. Absorption should exclusively be handled by the volume renderer in the future
        if (absorption.maxChannel() == 0)
            return;
        throughput *= RGB{std::exp(-absorption.r * distance), std::exp(-absorption.g * distance),
                          std::exp(-absorption.b * distance)};
    }

    // Intersect the ray with the scene, attenuating throughput by absorption along the way.
    bool intersect(const Scene &scene, Hit &hit, Sampler &rng) {
        while (scene.intersect(ray, hit)) {
            attenuate(hit.distance);
            if (!hit.mesh->hasOpacity() || rng.next() < hit.opacity())
                return true;
            ray.origin = hit.offsetOrigin(ray.direction);
        }
        return false;
    }

    // Sample the BSDF and return whether the path continues.
    bool advance(const Hit &hit, Vec3 normal, Sampler &rng, bool roulette) {
        const Vec3 wo = -ray.direction;
        const float cosine = dot(hit.geometricNormal, wo);
        const auto sample = hit.mesh->material->sample(wo, normal, cosine > 0, rng, hit.uv);
        if ((dot(sample.wi, hit.geometricNormal) * cosine < 0) != sample.transmission)
            return false;

        throughput *= sample.weight;
        if (throughput.maxChannel() == 0)
            return false;

        if (sample.transmission && hit.mesh->hasAbsorption())
            absorption = cosine > 0 ? hit.mesh->absorption : RGB{};
        previousPdf = sample.pdf;
        ray = {hit.offsetOrigin(sample.wi), sample.wi};
        return !roulette || survive(rng);
    }

    bool survive(Sampler &rng) {
        const float probability = std::clamp(throughput.maxChannel(), .05f, .95f);
        if (rng.next() >= probability)
            return false;
        throughput /= probability;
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

RGB DirectIntegrator::radiance(const Scene &scene, Ray ray, Sampler &rng) const {
    Hit hit;
    if (!scene.intersect(ray, hit))
        return scene.sky(ray.direction);

    const Vec3 wo = -ray.direction;
    RGB radianceEstimate = hit.emitted(wo);
    if (settings.depth > 0 && !hit.mesh->material->delta())
        radianceEstimate += directRadiance(scene, hit, wo, facingNormal(hit, wo), rng, false);
    return radianceEstimate;
}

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
        radianceEstimate += path.throughput * hit.emitted(wo);
        if (depth >= settings.depth)
            break;

        if (!path.advance(hit, facingNormal(hit, wo), rng, depth + 1 >= settings.rrDepth))
            break;
    }
    return radianceEstimate;
}

RGB SimpleVolPathIntegrator::radiance(const Scene &scene, Ray ray, Sampler &rng) const {
    PathState path{ray};
    const Medium *medium = scene.cameraMedium;
    RGB radianceEstimate{};
    int depth = 0;
    while (true) {
        Hit hit;
        const bool hitSurface = scene.intersect(path.ray, hit);
        const float limit = hitSurface ? hit.distance : path.ray.limit;

        if (medium) {
            const auto ffSample = medium->sampleFreeFlight(path.ray, limit, rng);
            path.throughput *= ffSample.weight;
            if (path.throughput.maxChannel() == 0)
                break;
            if (ffSample.scattered) {
                if (depth >= settings.depth)
                    break;
                path.attenuate(ffSample.distance);
                const auto phSample = medium->phase().sample(-path.ray.direction, rng);
                path.throughput *= phSample.weight;
                path.ray = {path.ray.at(ffSample.distance), phSample.wi};
                if (++depth >= settings.rrDepth && !path.survive(rng))
                    break;
                continue;
            }
        }

        if (!hitSurface) {
            radianceEstimate += path.throughput * scene.sky(path.ray.direction);
            break;
        }
        path.attenuate(hit.distance);
        const Vec3 direction = path.ray.direction;
        const float incidentCosine = dot(direction, hit.geometricNormal);
        if (hit.mesh->hasOpacity() && rng.next() >= hit.opacity()) {
            path.ray.origin = hit.offsetOrigin(direction);
            continue;
        }

        const auto crossBoundary = [&] {
            if (hit.mesh->isMediumBoundary())
                medium = incidentCosine < 0 ? hit.mesh->interior : hit.mesh->exterior;
        };
        if (hit.mesh->material->isNull()) {
            crossBoundary();
            path.ray.origin = hit.offsetOrigin(direction);
            continue;
        }

        const Vec3 wo = -direction;
        radianceEstimate += path.throughput * hit.emitted(wo);
        if (depth >= settings.depth)
            break;
        if (!path.advance(hit, facingNormal(hit, wo), rng, ++depth >= settings.rrDepth))
            break;
        if (incidentCosine * dot(path.ray.direction, hit.geometricNormal) > 0)
            crossBoundary();
    }
    return radianceEstimate;
}

RGB PathIntegrator::radiance(const Scene &scene, Ray ray, Sampler &rng) const {
    PathState path{ray};
    RGB radianceEstimate{};
    for (int depth = 0;; ++depth) {
        Hit hit;
        if (!path.intersect(scene, hit, rng)) {
            const Vec3 direction = path.ray.direction;
            const RGB background = scene.sky(direction);
            if (background.maxChannel() > 0) {
                const float weight =
                    path.previousPdf > 0
                        ? powerHeuristic(path.previousPdf, scene.skyLightPdf(direction))
                        : 1;
                radianceEstimate += path.throughput * background * weight;
            }
            break;
        }

        // Camera and specular hits have no competing continuous light sample.
        const Vec3 wo = -path.ray.direction;
        if (hit.mesh->isEmitter() && dot(hit.geometricNormal, wo) > 0) {
            const float weight =
                path.previousPdf > 0
                    ? powerHeuristic(path.previousPdf, scene.lightPdf(path.ray.origin, hit))
                    : 1;
            radianceEstimate += path.throughput * hit.emitted(wo) * weight;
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
    if (name == "simplevolpath")
        return std::make_unique<SimpleVolPathIntegrator>(settings);
    if (name == "path")
        return std::make_unique<PathIntegrator>(settings);
    throw std::invalid_argument(std::format("Unknown integrator {}", name));
}

} // namespace lux
