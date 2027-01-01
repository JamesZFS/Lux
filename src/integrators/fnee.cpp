#include "integrator.hpp"
#include <tuple>

namespace lux {
namespace {

using integrator::powerHeuristic;

// Simon et al. (2017), section 3.4. The sampled volume position chooses a direction.
// Its distance is discarded. The next free flight limits how far emission is gathered.
RGB integrateEmissionConnection(const Scene &scene, Ray ray, const Medium *medium, Sampler &rng) {
    RGB emission{}, transmittance = RGB::gray(1);
    Hit hit;
    while (true) {
        const bool hitSurface = scene.intersect(ray, hit);
        if (medium) {
            const auto flight = medium->sampleFreeFlight(ray, hitSurface ? hit.distance : ray.limit,
                                                         rng, FlightEmission::Line);
            emission += transmittance * flight.emission;
            if (flight.scattered)
                break;
            transmittance *= flight.weight;
        }
        if (!hitSurface)
            break;

        const float cosine =
            std::clamp(dot(hit.facingNormal(-ray.direction), -ray.direction), 0.f, 1.f);
        const float opacity = hit.opacity();
        transmittance *= RGB::gray(1 - opacity) +
                         hit.mesh->material->straightThroughTransmittance(cosine) * opacity;
        if (transmittance.maxChannel() == 0)
            break;
        medium = hit.mediumAfterCrossing(ray.direction, medium);
        ray = hit.spawnRay(ray.direction);
    }
    return emission;
}

template <class Evaluate>
RGB forwardNextEvent(const Scene &scene, Point position, const Hit *hit, Sampler &rng,
                     Evaluate evaluate) {
    const auto [emitter, selectionPdf] = scene.selectVolumeEmitter(rng);
    if (!emitter)
        return {};
    const Vec3 offset = emitter->sampleEmissionPosition(rng) - position;
    const float distance = length(offset);
    if (distance == 0)
        return {};

    const Vec3 direction = offset / distance;
    const auto [scattering, scatteringPdf, medium] = evaluate(direction);
    if (scattering.maxChannel() == 0)
        return {};

    const double forwardPdf = scene.volumeDirectionPdf({position, direction});
    if (forwardPdf == 0)
        return {};
    const Ray ray = hit ? hit->spawnRay(direction) : Ray{position, direction};
    const RGB emission = integrateEmissionConnection(scene, ray, medium, rng);
    return emission * scattering * float(powerHeuristic(forwardPdf, scatteringPdf) / forwardPdf);
}

float lineMisWeight(const Scene &scene, Point position, Vec3 direction, float pdf) {
    return pdf > 0 ? powerHeuristic(pdf, scene.volumeDirectionPdf({position, direction})) : 1;
}

} // namespace

RGB FneeIntegrator::radiance(const Scene &scene, Ray ray, Sampler &rng) const {
    using namespace integrator;
    const Medium *medium = scene.cameraMedium;
    RGB estimate{}, throughput = RGB::gray(1);
    Point previousVertex{};
    float previousPdf = 0, lineWeight = 1;
    int depth = 0;
    while (true) {
        Hit hit;
        const bool hitSurface = scene.intersect(ray, hit);
        const Vec3 wo = -ray.direction;
        if (medium) {
            const auto flight = medium->sampleFreeFlight(ray, hitSurface ? hit.distance : ray.limit,
                                                         rng, FlightEmission::Line);
            estimate += throughput * flight.emission * lineWeight;
            throughput *= flight.weight;
            if (throughput.maxChannel() == 0)
                break;
            if (flight.scattered) {
                if (depth >= settings.depth)
                    break;
                const Point position = ray.at(flight.distance);
                const auto &phase = medium->phase();
                estimate += throughput * directVolumeRadiance(scene, position, wo, *medium, rng);
                estimate +=
                    throughput * forwardNextEvent(scene, position, nullptr, rng, [&](Vec3 wi) {
                        const float value = phase.evaluate(wo, wi);
                        return std::tuple{RGB::gray(value), phase.pdf(wo, wi), medium};
                    });
                const auto sample = phase.sample(wo, rng);
                throughput *= sample.weight;
                previousVertex = position;
                previousPdf = sample.pdf;
                lineWeight = lineMisWeight(scene, position, sample.wi, sample.pdf);
                ray = {position, sample.wi};
                if (++depth >= settings.rrDepth && !surviveRR(throughput, rng))
                    break;
                continue;
            }
        }
        if (!hitSurface) {
            estimate +=
                throughput * scene.sky(ray.direction) *
                powerHeuristic(previousPdf, previousPdf > 0 ? scene.skyLightPdf(ray.direction) : 0);
            break;
        }
        if (hit.mesh->hasOpacity() && rng.next() >= hit.opacity()) {
            ray = hit.spawnRay(ray.direction);
            continue;
        }

        // Surface and environment emitters retain their ordinary NEE proposals.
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
        if (!bsdf.delta()) {
            estimate += throughput * directRadiance<VolumeMIS>(scene, hit, wo, normal, rng, medium);
            estimate +=
                throughput * forwardNextEvent(scene, hit.position, &hit, rng, [&](Vec3 wi) {
                    const float cosine = dot(normal, wi);
                    const float geometricCosine = dot(hit.geometricNormal, wi);
                    if ((cosine <= 0 && !bsdf.twoSided()) ||
                        cosine * geometricCosine * dot(hit.geometricNormal, normal) <= 0)
                        return std::tuple{RGB{}, 0.f, medium};
                    const auto *connectionMedium =
                        geometricCosine * dot(hit.geometricNormal, wo) < 0
                            ? hit.mediumAfterCrossing(wi, medium)
                            : medium;
                    return std::tuple{bsdf.evaluate(wo, wi, normal, hit.uv) * std::abs(cosine),
                                      bsdf.pdf(wo, wi, normal), connectionMedium};
                });
        }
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
        if (sample.straightThrough)
            continue;
        previousVertex = hit.position;
        previousPdf = sample.pdf;
        lineWeight = lineMisWeight(scene, hit.position, sample.wi, sample.pdf);
        if (++depth >= settings.rrDepth && !surviveRR(throughput, rng))
            break;
    }
    return estimate;
}

} // namespace lux
