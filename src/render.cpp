#include "render.hpp"
#include "film.hpp"
#include "integrators/integrator.hpp"
#include <atomic>
#include <barrier>
#include <chrono>
#include <limits>
#include <thread>
#include <vector>

namespace lux {

double render(const Scene &scene, const Integrator &integrator, const RenderOptions &options,
              Film &film) {
    const auto start = std::chrono::steady_clock::now();
    auto elapsed = [&] {
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    };
    const bool timed = options.timeLimit > 0;
    const bool progressive = timed || options.progressive;
    int passes = progressive ? options.spp : 1;
    if (timed)
        passes = std::numeric_limits<int>::max();

    constexpr int tileSize = 16;
    int width = film.width, height = film.height, tilesAcross = (width + tileSize - 1) / tileSize,
        tileCount = tilesAcross * ((height + tileSize - 1) / tileSize);
    int workerCount = std::min({tileCount, options.threads, 256});
    std::atomic<int> nextTile = 0;
    std::exception_ptr failure;
    double renderSeconds = 0;
    bool stop = false;
    std::barrier pass(workerCount, [&]() noexcept {
        nextTile = 0;
        if (timed)
            renderSeconds = elapsed();
        stop = failure || (timed && renderSeconds >= options.timeLimit);
    });
    auto tile = [&](int tileIndex, int firstSample, int sampleEnd) {
        int x0 = tileIndex % tilesAcross * tileSize, y0 = tileIndex / tilesAcross * tileSize,
            x1 = std::min(width, x0 + tileSize), y1 = std::min(height, y0 + tileSize);
        for (int y = y0; y < y1; y++)
            for (int x = x0; x < x1; x++) {
                int pixel = y * width + x;
                for (int sampleIndex = firstSample; sampleIndex < sampleEnd; sampleIndex++) {
                    IndependentSampler rng(options.seed, pixel, sampleIndex);
                    auto jitter = rng.pair();
                    if (scene.triangleFilter) {
                        auto tent = [](float u) {
                            return u < .5f ? std::sqrt(2 * u) - .5f : 1.5f - std::sqrt(2 - 2 * u);
                        };
                        jitter = {tent(jitter.x), tent(jitter.y)};
                    }
                    auto ray = scene.camera->generate(x + jitter.x, y + jitter.y, width, height,
                                                      rng.pair());
                    auto value = integrator.radiance(scene, ray, rng);
                    if (!value.finite())
                        throw std::runtime_error("Nonfinite radiance");
                    film.sums[pixel].add(value);
                }
            }
        // Workers own disjoint sums. Only the completed preview tiles are shared.
        std::lock_guard lock(film.mutex);
        for (int y = y0; y < y1; y++)
            for (int x = x0; x < x1; x++)
                film.image[y * width + x] = film.sums[y * width + x].mean(sampleEnd);
        film.done += uint64_t(x1 - x0) * (y1 - y0) * (sampleEnd - firstSample);
    };
    auto worker = [&] {
        try {
            for (int i = 0; i < passes && !stop; i++) {
                for (int tileIndex = nextTile++; tileIndex < tileCount; tileIndex = nextTile++)
                    tile(tileIndex, i, progressive ? i + 1 : options.spp);
                pass.arrive_and_wait();
            }
        } catch (...) {
            std::lock_guard lock(film.mutex);
            failure = std::current_exception();
            pass.arrive_and_drop();
        }
    };
    std::vector<std::jthread> pool;
    try {
        for (int i = 0; i < workerCount; i++)
            pool.emplace_back(worker);
    } catch (...) {
        for (int i = pool.size(); i < workerCount; i++)
            pass.arrive_and_drop();
        throw;
    }
    pool.clear();
    if (failure)
        std::rethrow_exception(failure);
    return timed ? renderSeconds : elapsed();
}

} // namespace lux
