#pragma once
#include <cstdint>

namespace lux {

class Integrator;
class Scene;
struct Film;

struct RenderOptions {
    int spp;
    int threads;
    uint64_t seed;
    bool progressive = false;
    double timeLimit = 0;
};

double render(const Scene &scene, const Integrator &integrator, const RenderOptions &options,
              Film &film);

} // namespace lux
