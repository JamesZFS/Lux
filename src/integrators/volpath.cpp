#include "integrator.hpp"
#include "medium.hpp"
#include <tuple>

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
            estimate += throughput * flight.emission;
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

namespace {

// Surface offsets apply only to visibility. Both proposal PDFs are defined at the vertex.
RGB connectVolume(const Scene &scene, Point position, Vec3 direction, Point endpoint,
                  const Medium *medium, const Medium &emitter, const Hit *hit, Sampler &rng) {
    const Point origin = hit ? hit->spawnRay(direction).origin : position;
    return scene.volumeConnection({origin, endpoint - origin, 1}, medium, emitter, rng);
}

template <class Evaluate>
RGB sampleVolumeEmitter(const Scene &scene, Point position, const Hit *hit, Sampler &rng,
                        Evaluate evaluate) {
    const auto [emitter, selectionPdf] = scene.selectVolumeEmitter(rng);
    if (!emitter)
        return {};
    const Point endpoint = emitter->sampleEmissionPosition(rng);
    const Vec3 offset = endpoint - position;
    const float distanceSquared = dot(offset, offset);
    if (distanceSquared == 0)
        return {};
    const float distance = std::sqrt(distanceSquared);
    const Vec3 direction = offset / distance;
    const auto [scattering, directionPdf, connectionMedium] = evaluate(direction);
    const RGB source = emitter->emission(endpoint);
    if (scattering.maxChannel() == 0 || source.maxChannel() == 0)
        return {};

    const double positionPdf = selectionPdf * emitter->emissionPositionPdf(endpoint);
    if (positionPdf <= 0)
        return {};
    // Express both densities in solid angle and distance, where dV = r² dω dt.
    const double lightPdf = positionPdf * distanceSquared;
    const auto interval = emitter->emissionInterval({position, direction});
    const double forwardPdf =
        interval ? selectionPdf * directionPdf / (interval->second - interval->first) : 0;
    const RGB transmittance =
        connectVolume(scene, position, direction, endpoint, connectionMedium, *emitter, hit, rng);
    return source * scattering * transmittance *
           float(powerHeuristic(lightPdf, forwardPdf) / lightPdf);
}

RGB sampleForwardEmission(const Scene &scene, Point position, Vec3 direction, float directionPdf,
                          const Hit *hit, const Medium *medium, Sampler &rng) {
    const auto [emitter, selectionPdf] = scene.selectVolumeEmitter(rng);
    if (!emitter)
        return {};

    // Use an explicit distance proposal. Null-collision throughput is an estimator, so it
    // cannot serve as the distance PDF in the MIS weight.
    const Ray ray{position, direction};
    const auto interval = emitter->emissionInterval(ray);
    if (!interval)
        return {};
    const double distance = std::lerp(interval->first, interval->second, double(rng.next()));
    const auto endpoint = ray.at(float(distance));
    const auto source = emitter->emission(endpoint);
    if (source.maxChannel() == 0)
        return {};
    const double distancePdf = selectionPdf / (interval->second - interval->first);
    const double lightPdf =
        selectionPdf * emitter->emissionPositionPdf(endpoint) * distance * distance;
    const RGB transmittance =
        connectVolume(scene, position, direction, endpoint, medium, *emitter, hit, rng);
    // The scattering sample already includes the reciprocal directional PDF.
    return source * transmittance *
           float(powerHeuristic(directionPdf * distancePdf, lightPdf) / distancePdf);
}

} // namespace

RGB VolPathIntegrator::radiance(const Scene &scene, Ray ray, Sampler &rng) const {
    const Medium *medium = scene.cameraMedium;
    RGB estimate{}, throughput = RGB::gray(1);
    Point previousVertex{};
    float previousPdf = 0;
    int depth = 0;
    bool accumulateFlightEmission = true;
    while (true) {
        Hit hit;
        const bool hitSurface = scene.intersect(ray, hit);
        const Vec3 wo = -ray.direction;
        if (medium) {
            const auto flight = medium->sampleFreeFlight(
                ray, hitSurface ? hit.distance : ray.limit, rng,
                accumulateFlightEmission ? FlightEmission::Point : FlightEmission::None);
            estimate += throughput * flight.emission;
            throughput *= flight.weight;
            if (throughput.maxChannel() == 0)
                break;
            if (flight.scattered) {
                if (depth >= settings.depth)
                    break;
                const Point position = ray.at(flight.distance);
                estimate += throughput * directVolumeRadiance(scene, position, wo, *medium, rng);
                estimate += throughput *
                            sampleVolumeEmitter(scene, position, nullptr, rng, [&](Vec3 direction) {
                                const float value = medium->phase().evaluate(wo, direction);
                                return std::tuple{RGB::gray(value),
                                                  medium->phase().pdf(wo, direction), medium};
                            });
                const auto sample = medium->phase().sample(wo, rng);
                throughput *= sample.weight;
                estimate += throughput * sampleForwardEmission(scene, position, sample.wi,
                                                               sample.pdf, nullptr, medium, rng);
                accumulateFlightEmission = false;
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
        if (!bsdf.delta()) {
            estimate += throughput * directRadiance<VolumeMIS>(scene, hit, wo, normal, rng, medium);
            estimate += throughput *
                        sampleVolumeEmitter(scene, hit.position, &hit, rng, [&](Vec3 direction) {
                            const float cosine = dot(normal, direction);
                            const float geometricCosine = dot(hit.geometricNormal, direction);
                            if ((cosine <= 0 && !bsdf.twoSided()) ||
                                cosine * geometricCosine * dot(hit.geometricNormal, normal) <= 0)
                                return std::tuple{RGB{}, 0.f, medium};
                            const auto *connectionMedium =
                                geometricCosine * dot(hit.geometricNormal, wo) < 0
                                    ? hit.mediumAfterCrossing(direction, medium)
                                    : medium;
                            return std::tuple{bsdf.evaluate(wo, direction, normal, hit.uv) *
                                                  std::abs(cosine),
                                              bsdf.pdf(wo, direction, normal), connectionMedium};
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
        // Straight-through transmission keeps the direction sampled at the last scatter.
        if (sample.straightThrough)
            continue;
        accumulateFlightEmission = sample.pdf <= 0;
        if (!accumulateFlightEmission)
            estimate += throughput * sampleForwardEmission(scene, hit.position, sample.wi,
                                                           sample.pdf, &hit, medium, rng);
        previousVertex = hit.position;
        previousPdf = sample.pdf;
        if (++depth >= settings.rrDepth && !surviveRR(throughput, rng))
            break;
    }
    return estimate;
}

} // namespace lux
