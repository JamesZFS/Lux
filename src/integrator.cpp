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

RGB directRadiance(const Scene &scene, const Hit &hit, Vec3 wo, Vec3 normal, Sampler &rng,
                   bool useMIS, const Medium *medium = nullptr, bool useMedia = false,
                   bool weightByEscape = false) {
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
    if (useMedia && geometricCosine * dot(hit.geometricNormal, wo) < 0)
        medium = hit.mediumAfterCrossing(wi, medium);
    const auto connection = scene.traceShadow(*sample, medium, useMedia);
    if (connection.transmittance.maxChannel() == 0)
        return {};

    const double escape = weightByEscape ? connection.escapeProbability : 1;
    const float misWeight =
        useMIS && sample->pdf > 0
            ? powerHeuristic(selectionPdf * sample->pdf, bsdf.pdf(wo, wi, normal) * escape)
            : 1;
    return bsdf.evaluate(wo, wi, normal, hit.uv) * sample->weight * connection.transmittance *
           (std::abs(surfaceCosine) * misWeight / selectionPdf);
}

RGB directVolumeRadiance(const Scene &scene, Point position, Vec3 wo, const Medium &medium,
                         Sampler &rng, bool weightByEscape) {
    auto [light, selectionPdf] = scene.selectLight(rng);
    if (!light)
        return {};
    const auto sample = light->sample(LightReference(position), rng.pair());
    if (!sample)
        return {};
    const auto connection = scene.traceShadow(*sample, &medium);
    const double escape = weightByEscape ? connection.escapeProbability : 1;
    const float phaseValue = medium.phase().evaluate(wo, sample->wi);
    const float misWeight = sample->pdf > 0
                                ? powerHeuristic(selectionPdf * sample->pdf,
                                                 medium.phase().pdf(wo, sample->wi) * escape)
                                : 1;
    return sample->weight * connection.transmittance * (phaseValue * misWeight / selectionPdf);
}

struct PathState {
    Ray ray;
    RGB throughput = RGB::gray(1);
    Point previousVertex{};
    float previousPdf = 0;
    double connectionEscapeProbability = 1;

    double continuationPdf(bool weightByEscape) const {
        return previousPdf * (weightByEscape ? connectionEscapeProbability : 1);
    }

    void recordScattering(Point vertex, float pdf) {
        previousVertex = vertex;
        previousPdf = pdf;
        connectionEscapeProbability = 1;
    }

    bool surviveRR(Sampler &rng) {
        const float probability = std::clamp(throughput.maxChannel(), .05f, .95f);
        if (rng.next() >= probability)
            return false;
        throughput /= probability;
        return true;
    }
};

template <bool useMedia, bool useMIS>
RGB tracePath(const Scene &scene, Ray ray, Sampler &rng, Settings settings,
              bool weightByEscape = false) {
    PathState path{ray};
    const Medium *medium = useMedia ? scene.cameraMedium : nullptr;
    RGB estimate{};
    int depth = 0;
    while (true) {
        Hit hit;
        const bool hitSurface = scene.intersect(path.ray, hit);
        if constexpr (useMedia) {
            if (medium) {
                const float limit = hitSurface ? hit.distance : path.ray.limit;
                const auto flight = medium->sampleFreeFlight(path.ray, limit, rng);
                path.throughput *= flight.weight;
                if (path.throughput.maxChannel() == 0)
                    break;
                if (flight.scattered) {
                    if (depth >= settings.depth)
                        break;
                    const Point position = path.ray.at(flight.distance);
                    const Vec3 wo = -path.ray.direction;
                    if constexpr (useMIS)
                        estimate +=
                            path.throughput *
                            directVolumeRadiance(scene, position, wo, *medium, rng, weightByEscape);
                    const auto sample = medium->phase().sample(wo, rng);
                    path.throughput *= sample.weight;
                    path.recordScattering(position, sample.pdf);
                    path.ray = {position, sample.wi};
                    if (++depth >= settings.rrDepth && !path.surviveRR(rng))
                        break;
                    continue;
                }
                if (weightByEscape)
                    path.connectionEscapeProbability *= flight.escapeProbability;
            }
        }

        const Vec3 direction = path.ray.direction;
        const Vec3 wo = -direction;
        if (!hitSurface) {
            const RGB emission = scene.sky(direction);
            if (emission.maxChannel() > 0) {
                const float weight = useMIS && path.previousPdf > 0
                                         ? powerHeuristic(path.continuationPdf(weightByEscape),
                                                          scene.skyLightPdf(direction))
                                         : 1;
                estimate += path.throughput * emission * weight;
            }
            break;
        }
        if (hit.mesh->hasOpacity() &&
            rng.next() >= hit.opacity()) { // ? probably need to correct the materialPDF
            path.ray = {hit.offsetOrigin(direction), direction};
            continue;
        }

        const RGB emission = hit.emitted(wo);
        if (emission.maxChannel() > 0) {
            const float weight = useMIS && path.previousPdf > 0
                                     ? powerHeuristic(path.continuationPdf(weightByEscape),
                                                      scene.lightPdf(path.previousVertex, hit))
                                     : 1;
            estimate += path.throughput * emission * weight;
        }
        const BSDF &bsdf = *hit.mesh->material;
        if (bsdf.isNull()) {
            if constexpr (useMedia)
                medium = hit.mediumAfterCrossing(direction, medium);
            path.ray = {hit.offsetOrigin(direction), direction};
            continue;
        }

        const Vec3 normal = hit.facingNormal(wo);
        const float incidentCosine = dot(hit.geometricNormal, wo);
        if (depth >= settings.depth && !bsdf.delta())
            break;
        if constexpr (useMIS) {
            if (!bsdf.delta())
                estimate += path.throughput * directRadiance(scene, hit, wo, normal, rng, true,
                                                             medium, useMedia, weightByEscape);
        }
        const auto sample = bsdf.sample(wo, normal, incidentCosine > 0, rng, hit.uv);
        if (depth >= settings.depth && !sample.straightThrough)
            break;
        if ((dot(sample.wi, hit.geometricNormal) * incidentCosine < 0) != sample.transmission)
            break;
        path.throughput *= sample.weight;
        if (path.throughput.maxChannel() == 0)
            break;
        if constexpr (useMedia) {
            if (sample.transmission)
                medium = hit.mediumAfterCrossing(sample.wi, medium);
        }
        path.ray = {hit.offsetOrigin(sample.wi), sample.wi};
        // Straight-through events leave both competing directional proposals at the last scatter.
        if (!sample.straightThrough) {
            path.recordScattering(hit.position, sample.pdf);
            if (++depth >= settings.rrDepth && !path.surviveRR(rng))
                break;
        }
    }
    return estimate;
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
        radianceEstimate += directRadiance(scene, hit, wo, hit.facingNormal(wo), rng, false);
    return radianceEstimate;
}

RGB SimplePathIntegrator::radiance(const Scene &scene, Ray ray, Sampler &rng) const {
    return tracePath<false, false>(scene, ray, rng, settings);
}

RGB SimpleVolPathIntegrator::radiance(const Scene &scene, Ray ray, Sampler &rng) const {
    return tracePath<true, false>(scene, ray, rng, settings);
}

RGB VolPathIntegrator::radiance(const Scene &scene, Ray ray, Sampler &rng) const {
    return tracePath<true, true>(scene, ray, rng, settings, weightByEscape);
}

RGB PathIntegrator::radiance(const Scene &scene, Ray ray, Sampler &rng) const {
    return tracePath<false, true>(scene, ray, rng, settings);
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
    if (name == "volpath-distance-mis")
        return std::make_unique<VolPathIntegrator>(settings, true);
    if (name == "path")
        return std::make_unique<PathIntegrator>(settings);
    throw std::invalid_argument(std::format("Unknown integrator {}", name));
}

} // namespace lux
