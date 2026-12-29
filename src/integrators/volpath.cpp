#include "integrator.hpp"
#include "medium.hpp"

namespace lux {

using namespace integrator;

RGB SimpleVolPathIntegrator::radiance(const Scene &scene, Ray ray, Sampler &rng) const {
    const Medium *medium = scene.cameraMedium;
    RGB estimate{}, throughput = RGB::gray(1);
    int depth = 0;
    while (true) {
        Hit hit;
        const bool hitSurface = scene.intersect(ray, hit);
        const Vec3 wo = -ray.direction;
        if (medium) {
            const auto flight =
                medium->sampleFreeFlight(ray, hitSurface ? hit.distance : ray.limit, rng);
            throughput *= flight.weight;
            if (throughput.maxChannel() == 0)
                break;
            if (flight.scattered) {
                if (depth >= settings.depth)
                    break;
                const auto sample = medium->phase().sample(wo, rng);
                throughput *= sample.weight;
                ray = {ray.at(flight.distance), sample.wi};
                if (++depth >= settings.rrDepth && !surviveRR(throughput, rng))
                    break;
                continue;
            }
        }
        if (!hitSurface) {
            estimate += throughput * scene.sky(ray.direction);
            break;
        }
        if (hit.mesh->hasOpacity() && rng.next() >= hit.opacity()) {
            ray = hit.spawnRay(ray.direction);
            continue;
        }

        estimate += throughput * hit.emitted(wo);
        const BSDF &bsdf = *hit.mesh->material;
        if (bsdf.isNull()) {
            medium = hit.mediumAfterCrossing(ray.direction, medium);
            ray = hit.spawnRay(ray.direction);
            continue;
        }
        if (depth >= settings.depth && !bsdf.delta())
            break;

        const auto sample =
            bsdf.sample(wo, hit.facingNormal(wo), dot(hit.geometricNormal, wo) > 0, rng, hit.uv);
        if ((depth >= settings.depth && !sample.straightThrough) ||
            !validSurfaceSample(hit, wo, sample))
            break;
        throughput *= sample.weight;
        if (throughput.maxChannel() == 0)
            break;
        if (sample.transmission)
            medium = hit.mediumAfterCrossing(sample.wi, medium);
        ray = hit.spawnRay(sample.wi);
        if (!sample.straightThrough && ++depth >= settings.rrDepth && !surviveRR(throughput, rng))
            break;
    }
    return estimate;
}

RGB VolPathIntegrator::radiance(const Scene &scene, Ray ray, Sampler &rng) const {
    const Medium *medium = scene.cameraMedium;
    RGB estimate{}, throughput = RGB::gray(1);
    Point previousVertex{};
    float previousPdf = 0;
    int depth = 0;
    while (true) {
        Hit hit;
        const bool hitSurface = scene.intersect(ray, hit);
        const Vec3 wo = -ray.direction;
        if (medium) {
            const auto flight =
                medium->sampleFreeFlight(ray, hitSurface ? hit.distance : ray.limit, rng);
            throughput *= flight.weight;
            if (throughput.maxChannel() == 0)
                break;
            if (flight.scattered) {
                if (depth >= settings.depth)
                    break;
                const Point position = ray.at(flight.distance);
                estimate += throughput * directVolumeRadiance(scene, position, wo, *medium, rng);
                const auto sample = medium->phase().sample(wo, rng);
                throughput *= sample.weight;
                previousVertex = position;
                previousPdf = sample.pdf;
                ray = {position, sample.wi};
                if (++depth >= settings.rrDepth && !surviveRR(throughput, rng))
                    break;
                continue;
            }
        }
        if (!hitSurface) {
            const RGB emission = scene.sky(ray.direction);
            if (emission.maxChannel() > 0) {
                const float weight =
                    previousPdf > 0 ? powerHeuristic(previousPdf, scene.skyLightPdf(ray.direction))
                                    : 1;
                estimate += throughput * emission * weight;
            }
            break;
        }
        if (hit.mesh->hasOpacity() && rng.next() >= hit.opacity()) {
            ray = hit.spawnRay(ray.direction);
            continue;
        }

        const RGB emission = hit.emitted(wo);
        if (emission.maxChannel() > 0) {
            const float weight =
                previousPdf > 0 ? powerHeuristic(previousPdf, scene.lightPdf(previousVertex, hit))
                                : 1;
            estimate += throughput * emission * weight;
        }
        const BSDF &bsdf = *hit.mesh->material;
        if (bsdf.isNull()) {
            medium = hit.mediumAfterCrossing(ray.direction, medium);
            ray = hit.spawnRay(ray.direction);
            continue;
        }
        if (depth >= settings.depth && !bsdf.delta())
            break;

        const Vec3 normal = hit.facingNormal(wo);
        if (!bsdf.delta())
            estimate += throughput * directRadiance<VolumeMIS>(scene, hit, wo, normal, rng, medium);
        const auto sample = bsdf.sample(wo, normal, dot(hit.geometricNormal, wo) > 0, rng, hit.uv);
        if ((depth >= settings.depth && !sample.straightThrough) ||
            !validSurfaceSample(hit, wo, sample))
            break;
        throughput *= sample.weight;
        if (throughput.maxChannel() == 0)
            break;
        if (sample.transmission)
            medium = hit.mediumAfterCrossing(sample.wi, medium);
        ray = hit.spawnRay(sample.wi);
        // Straight-through transmission keeps the direction sampled at the last scatter.
        if (sample.straightThrough)
            continue;
        previousVertex = hit.position;
        previousPdf = sample.pdf;
        if (++depth >= settings.rrDepth && !surviveRR(throughput, rng))
            break;
    }
    return estimate;
}

} // namespace lux
