#include "integrator.hpp"
#include "medium.hpp"
#include <format>

namespace lux {
namespace {

float powerHeuristic(double sampledPdf, double competingPdf) {
    if (competingPdf <= 0)
        return 1;
    const double ratio = competingPdf / sampledPdf;
    return float(1 / (1 + ratio * ratio));
}

enum DirectLighting { Unweighted, SurfaceMIS, VolumeMIS };

template <DirectLighting lighting>
RGB directRadiance(const Scene &scene, const Hit &hit, Vec3 wo, Vec3 normal, Sampler &rng,
                   const Medium *medium = nullptr) {
    auto [light, selectionPdf] = scene.selectLight(rng);
    if (!light)
        return {};
    const auto sample = light->sample(hit, rng.pair());
    if (!sample)
        return {};

    const Vec3 wi = sample->wi;
    const float surfaceCosine = dot(normal, wi);
    const BSDF &bsdf = *hit.mesh->material;
    const float geometricCosine = dot(hit.geometricNormal, wi);
    if ((surfaceCosine <= 0 && !bsdf.twoSided()) ||
        surfaceCosine * geometricCosine * dot(hit.geometricNormal, normal) <= 0)
        return {};
    constexpr bool trackMedia = lighting == VolumeMIS;
    if constexpr (trackMedia) {
        if (geometricCosine * dot(hit.geometricNormal, wo) < 0)
            medium = hit.mediumAfterCrossing(wi, medium);
    }
    const RGB visibility = scene.shadowTransmittance<trackMedia>(*sample, medium);
    if (visibility.maxChannel() == 0)
        return {};

    float misWeight = 1;
    if constexpr (lighting != Unweighted) {
        if (sample->pdf > 0)
            misWeight = powerHeuristic(selectionPdf * sample->pdf, bsdf.pdf(wo, wi, normal));
    }
    return bsdf.evaluate(wo, wi, normal, hit.uv) * sample->weight * visibility *
           (std::abs(surfaceCosine) * misWeight / selectionPdf);
}

RGB directVolumeRadiance(const Scene &scene, Point position, Vec3 wo, const Medium &medium,
                         Sampler &rng) {
    auto [light, selectionPdf] = scene.selectLight(rng);
    if (!light)
        return {};
    const auto sample = light->sample(LightReference(position), rng.pair());
    if (!sample)
        return {};
    const RGB visibility = scene.shadowTransmittance<true>(*sample, &medium);
    const float phaseValue = medium.phase().evaluate(wo, sample->wi);
    const float misWeight = sample->pdf > 0 ? powerHeuristic(selectionPdf * sample->pdf,
                                                             medium.phase().pdf(wo, sample->wi))
                                            : 1;
    return sample->weight * visibility * (phaseValue * misWeight / selectionPdf);
}

bool validSurfaceSample(const Hit &hit, Vec3 wo, const ScatterRecord &sample) {
    const float incidentCosine = dot(hit.geometricNormal, wo);
    return (dot(sample.wi, hit.geometricNormal) * incidentCosine < 0) == sample.transmission;
}

bool surviveRR(RGB &throughput, Sampler &rng) {
    const float probability = std::clamp(throughput.maxChannel(), .05f, .95f);
    if (rng.next() >= probability)
        return false;
    throughput /= probability;
    return true;
}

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
        radianceEstimate +=
            directRadiance<Unweighted>(scene, hit, wo, hit.facingNormal(wo), rng);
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
            estimate += throughput *
                        directRadiance<SurfaceMIS>(scene, hit, wo, normal, rng);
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
            estimate += throughput * directRadiance<VolumeMIS>(scene, hit, wo,
                                                                               normal, rng, medium);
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
    if (name == "volpath")
        return std::make_unique<VolPathIntegrator>(settings);
    if (name == "path")
        return std::make_unique<PathIntegrator>(settings);
    throw std::invalid_argument(std::format("Unknown integrator {}", name));
}

} // namespace lux
