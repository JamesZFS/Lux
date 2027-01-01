#include "integrator.hpp"
#include "medium.hpp"
#include <format>

namespace lux {
namespace integrator {

float powerHeuristic(double sampledPdf, double competingPdf) {
    if (competingPdf <= 0)
        return 1;
    const double ratio = competingPdf / sampledPdf;
    return float(1 / (1 + ratio * ratio));
}

template <DirectLighting lighting>
RGB directRadiance(const Scene &scene, const Hit &hit, Vec3 wo, Vec3 normal, Sampler &rng,
                   const Medium *medium) {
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
    const RGB visibility = scene.shadowTransmittance<trackMedia>(*sample, medium, rng);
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
    const RGB visibility = scene.shadowTransmittance<true>(*sample, &medium, rng);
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

template RGB directRadiance<Unweighted>(const Scene &, const Hit &, Vec3, Vec3, Sampler &,
                                        const Medium *);
template RGB directRadiance<SurfaceMIS>(const Scene &, const Hit &, Vec3, Vec3, Sampler &,
                                        const Medium *);
template RGB directRadiance<VolumeMIS>(const Scene &, const Hit &, Vec3, Vec3, Sampler &,
                                       const Medium *);

} // namespace integrator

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
    if (name == "fnee")
        return std::make_unique<FneeIntegrator>(settings);
    if (name == "path")
        return std::make_unique<PathIntegrator>(settings);
    throw std::invalid_argument(std::format("Unknown integrator {}", name));
}

} // namespace lux
