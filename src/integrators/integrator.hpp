#pragma once

#include "scene.hpp"

#include <memory>
#include <string_view>

namespace lux {

struct Settings {
    int depth = 8, rrDepth = 4;
};

class Integrator {
  public:
    explicit Integrator(Settings settings = {}) : settings(settings) {}

    virtual ~Integrator() = default;

    virtual RGB radiance(const Scene &scene, Ray ray, Sampler &rng) const = 0;

  protected:
    const Settings settings;
};

class NormalIntegrator final : public Integrator {
  public:
    RGB radiance(const Scene &, Ray, Sampler &) const override;
};

class DepthIntegrator final : public Integrator {
  public:
    RGB radiance(const Scene &, Ray, Sampler &) const override;
};

class DirectIntegrator final : public Integrator {
  public:
    using Integrator::Integrator;
    RGB radiance(const Scene &, Ray, Sampler &) const override;
};

// A simple implementation of forward path tracing with only BSDF sampling
class SimplePathIntegrator final : public Integrator {
  public:
    using Integrator::Integrator;
    RGB radiance(const Scene &, Ray, Sampler &) const override;
};

// Forward sampling of free flights, phase functions, and surface BSDFs.
class SimpleVolPathIntegrator final : public Integrator {
  public:
    using Integrator::Integrator;
    RGB radiance(const Scene &, Ray, Sampler &) const override;
};

// Volume and surface path tracing with MIS and NEE.
class VolPathIntegrator final : public Integrator {
  public:
    using Integrator::Integrator;
    RGB radiance(const Scene &, Ray, Sampler &) const override;
};

// Track-length emission and forward next-event estimation.
class FneeIntegrator final : public Integrator {
  public:
    using Integrator::Integrator;
    RGB radiance(const Scene &, Ray, Sampler &) const override;
};

// Path tracing with MIS and NEE
class PathIntegrator final : public Integrator {
  public:
    using Integrator::Integrator;
    RGB radiance(const Scene &, Ray, Sampler &) const override;
};

std::unique_ptr<Integrator> makeIntegrator(std::string_view name, Settings settings = {});

namespace integrator {

enum DirectLighting { Unweighted, SurfaceMIS, VolumeMIS };

float powerHeuristic(double sampledPdf, double competingPdf);

template <DirectLighting lighting>
RGB directRadiance(const Scene &scene, const Hit &hit, Vec3 wo, Vec3 normal, Sampler &rng,
                   const Medium *medium = nullptr);

RGB directVolumeRadiance(const Scene &scene, Point position, Vec3 wo, const Medium &medium,
                         Sampler &rng);

bool validSurfaceSample(const Hit &hit, Vec3 wo, const ScatterRecord &sample);
bool surviveRR(RGB &throughput, Sampler &rng);

} // namespace integrator
} // namespace lux
