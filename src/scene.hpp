#pragma once
#include "camera.hpp"
#include "light.hpp"
#include "medium.hpp"
#include "mesh.hpp"

#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace lux {

class Scene {
    struct Backend;
    std::vector<std::unique_ptr<Medium>> media;
    std::vector<const Medium *> volumeEmitters;
    std::vector<std::unique_ptr<Mesh>> meshes;
    std::unique_ptr<Backend> backend;
    std::vector<std::unique_ptr<Light>> lights;
    const Light *environment = nullptr;
    bool hasTransparentSurfaces = false;

    float lightSelectionPdf = 0;
    TransmittanceEstimator transmittanceEstimator = TransmittanceEstimator::RatioTracking;

  public:
    int width, height, depth, spp;
    std::string output, integrator;
    const Medium *cameraMedium = nullptr;
    bool triangleFilter;
    std::unique_ptr<Camera> camera;
    Bounds bounds;

    explicit Scene(const std::string &path);
    ~Scene();
    std::pair<const Light *, float> selectLight(Sampler &rng) const;
    std::pair<const Medium *, double> selectVolumeEmitter(Sampler &rng) const;
    double volumeDirectionPdf(const Ray &ray) const;
    RGB volumeConnection(Ray ray, const Medium *medium, const Medium &emitter, Sampler &rng) const;
    RGB sky(Vec3 direction) const;
    float skyLightPdf(Vec3 direction) const;
    float lightPdf(Point origin, const Hit &lightHit) const;
    bool intersect(Ray ray, Hit &hit) const;
    bool occluded(Ray ray) const;
    float visibility(Ray ray) const;
    float visibility(const EmitterRecord &sample) const;
    template <bool trackMedia>
    RGB shadowTransmittance(const EmitterRecord &sample, const Medium *medium, Sampler &rng) const;

  private:
    template <bool trackMedia>
    RGB shadowTransmittance(Ray ray, const Mesh *target, const Medium *medium,
                            Sampler *rng = nullptr, const Medium *endpointMedium = nullptr) const;
};

} // namespace lux
