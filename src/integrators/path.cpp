#include "integrator.hpp"

namespace lux {

using namespace integrator;

RGB DirectIntegrator::radiance(const Scene &scene, Ray ray, Sampler &rng) const {
    Hit hit;
    if (!scene.intersect(ray, hit))
        return scene.sky(ray.direction);

    const Vec3 wo = -ray.direction;
    RGB radianceEstimate = hit.emitted(wo);
    if (settings.depth > 0 && !hit.mesh->material->delta())
        radianceEstimate += directRadiance<Unweighted>(scene, hit, wo, hit.facingNormal(wo), rng);
    return radianceEstimate;
}

RGB SimplePathIntegrator::radiance(const Scene &scene, Ray ray, Sampler &rng) const {
    RGB estimate{}, throughput = RGB::gray(1);
    int depth = 0;
    while (true) {
        Hit hit;
        if (!scene.intersect(ray, hit)) {
            estimate += throughput * scene.sky(ray.direction);
            break;
        }
        if (hit.mesh->hasOpacity() && rng.next() >= hit.opacity()) {
            ray = hit.spawnRay(ray.direction);
            continue;
        }

        const Vec3 wo = -ray.direction;
        estimate += throughput * hit.emitted(wo);
        const BSDF &bsdf = *hit.mesh->material;
        if (bsdf.isNull()) {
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
        ray = hit.spawnRay(sample.wi);
        if (!sample.straightThrough && ++depth >= settings.rrDepth && !surviveRR(throughput, rng))
            break;
    }
    return estimate;
}

RGB PathIntegrator::radiance(const Scene &scene, Ray ray, Sampler &rng) const {
    RGB estimate{}, throughput = RGB::gray(1);
    Point previousVertex{};
    float previousPdf = 0;
    int depth = 0;
    while (true) {
        Hit hit;
        if (!scene.intersect(ray, hit)) {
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

        const Vec3 wo = -ray.direction;
        const RGB emission = hit.emitted(wo);
        if (emission.maxChannel() > 0) {
            const float weight =
                previousPdf > 0 ? powerHeuristic(previousPdf, scene.lightPdf(previousVertex, hit))
                                : 1;
            estimate += throughput * emission * weight;
        }
        const BSDF &bsdf = *hit.mesh->material;
        if (bsdf.isNull()) {
            ray = hit.spawnRay(ray.direction);
            continue;
        }
        if (depth >= settings.depth && !bsdf.delta())
            break;

        const Vec3 normal = hit.facingNormal(wo);
        if (!bsdf.delta())
            estimate += throughput * directRadiance<SurfaceMIS>(scene, hit, wo, normal, rng);
        const auto sample = bsdf.sample(wo, normal, dot(hit.geometricNormal, wo) > 0, rng, hit.uv);
        if ((depth >= settings.depth && !sample.straightThrough) ||
            !validSurfaceSample(hit, wo, sample))
            break;
        throughput *= sample.weight;
        if (throughput.maxChannel() == 0)
            break;
        ray = hit.spawnRay(sample.wi);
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
