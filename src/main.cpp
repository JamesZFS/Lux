#include "application.hpp"
#include "film.hpp"
#include "integrator.hpp"
#include <CLI/CLI.hpp>
#include <SDL3/SDL.h>
#include <atomic>
#include <barrier>
#include <chrono>
#include <future>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>

namespace vr {

struct Options {
    std::string input, output;
    std::string integrator = "path";
    Settings settings;
    int spp = 0, threads = std::max(1u, std::thread::hardware_concurrency()), size = 0, seed = 1;
    bool interactive = false;
    std::string schedule = "tile";
};

void configureArguments(CLI::App &app, Options &options) {
    options.settings.depth = -1;
    app.add_option("scene", options.input, "Lux scene (.lux, JSON format)")
        ->required()
        ->check(CLI::ExistingFile);
    app.add_flag("-i,--interactive", options.interactive, "Show the preview until closed");
    app.add_option("-o,--output", options.output, "Override the scene output EXR");
    app.add_option("--integrator", options.integrator, "Estimator")
        ->check(CLI::IsMember({"normal", "depth", "direct", "simplepath", "path"}))
        ->capture_default_str();
    app.add_option("--schedule", options.schedule, "Rendering order")
        ->check(CLI::IsMember({"tile", "sample"}))
        ->capture_default_str();
    app.add_option("--spp", options.spp, "Override the scene samples per pixel")
        ->check(CLI::PositiveNumber);
    app.add_option("--threads", options.threads, "Worker count")
        ->check(CLI::PositiveNumber)
        ->capture_default_str();
    app.add_option("--size", options.size, "Override square resolution")
        ->check(CLI::Range(1, 16384));
    app.add_option("--seed", options.seed, "Random seed")
        ->check(CLI::NonNegativeNumber)
        ->capture_default_str();
    app.add_option("--depth", options.settings.depth, "Override scene bounce limit")
        ->check(CLI::NonNegativeNumber);
    app.add_option("--rr-depth", options.settings.rrDepth, "First roulette bounce")
        ->check(CLI::NonNegativeNumber)
        ->capture_default_str();
}

void render(const Scene &scene, const Integrator &integrator, const Options &options, Film &film) {
    const bool progressive = options.schedule == "sample";
    constexpr int tileSize = 16;
    int width = film.width, height = film.height, tilesAcross = (width + tileSize - 1) / tileSize,
        tileCount = tilesAcross * ((height + tileSize - 1) / tileSize);
    int workerCount = std::min({tileCount, options.threads, 256});
    std::atomic<int> nextTile = 0;
    std::barrier pass(workerCount, [&]() noexcept { nextTile = 0; });
    std::exception_ptr failure;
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
        // Workers own disjoint sums. Only the completed preview tileCount are shared.
        std::lock_guard lock(film.mutex);
        for (int y = y0; y < y1; y++)
            for (int x = x0; x < x1; x++)
                film.image[y * width + x] = film.sums[y * width + x].mean(sampleEnd);
        film.done += uint64_t(x1 - x0) * (y1 - y0) * (sampleEnd - firstSample);
    };
    auto worker = [&] {
        try {
            for (int i = 0; i < (progressive ? options.spp : 1); i++) {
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
}

void preview(Film &film, int spp, std::future<void> &job) {
    if (!SDL_Init(SDL_INIT_VIDEO))
        throw std::runtime_error(SDL_GetError());

    struct Window {
        SDL_Window *window = nullptr;
        SDL_Renderer *renderer = nullptr;
        SDL_Texture *texture = nullptr;

        ~Window() {
            SDL_DestroyTexture(texture);
            SDL_DestroyRenderer(renderer);
            SDL_DestroyWindow(window);
            SDL_Quit();
        }
    } ui;

    int width = film.width, height = film.height;
    if (!SDL_CreateWindowAndRenderer(applicationName, width, height, SDL_WINDOW_RESIZABLE,
                                     &ui.window, &ui.renderer))
        throw std::runtime_error(SDL_GetError());
    ui.texture = SDL_CreateTexture(ui.renderer, SDL_PIXELFORMAT_RGB24, SDL_TEXTUREACCESS_STREAMING,
                                   width, height);
    if (!ui.texture)
        throw std::runtime_error(SDL_GetError());
    std::vector<RGB> snapshot(width * height);
    std::vector<unsigned char> pixels(width * height * 3);
    for (;;) {
        SDL_Event e;
        while (SDL_PollEvent(&e))
            if (e.type == SDL_EVENT_QUIT || e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED)
                return;
        bool ready = job.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready;
        {
            std::lock_guard lock(film.mutex);
            snapshot = film.image;
        }
        size_t k = 0;
        for (auto p : snapshot)
            for (float c : {p.r, p.g, p.b})
                pixels[k++] =
                    static_cast<unsigned char>(255 * std::pow(std::clamp(c, 0.f, 1.f), 1 / 2.2f));
        auto title = std::string(applicationName) + " " +
                     std::to_string(100 * film.done.load() / (uint64_t(width) * height * spp)) +
                     "%";
        SDL_SetWindowTitle(ui.window, title.c_str());
        if (!SDL_UpdateTexture(ui.texture, nullptr, pixels.data(), 3 * width) ||
            !SDL_RenderTexture(ui.renderer, ui.texture, nullptr, nullptr) ||
            !SDL_RenderPresent(ui.renderer))
            throw std::runtime_error(SDL_GetError());
        if (ready) {
            job.get();
            // The final texture stays on the GPU. Wake only for window events.
            while (SDL_WaitEvent(&e)) {
                if (e.type == SDL_EVENT_QUIT || e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED ||
                    (e.type == SDL_EVENT_KEY_DOWN && e.key.key == SDLK_ESCAPE))
                    return;
                if (e.type == SDL_EVENT_WINDOW_EXPOSED ||
                    e.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED) {
                    SDL_RenderTexture(ui.renderer, ui.texture, nullptr, nullptr);
                    SDL_RenderPresent(ui.renderer);
                }
            }
            throw std::runtime_error(SDL_GetError());
        }
        SDL_Delay(50);
    }
}

} // namespace vr

int main(int argc, char **argv) try {
    using namespace vr;
    Options options;
    CLI::App app{applicationName};
    configureArguments(app, options);
    CLI11_PARSE(app, argc, argv);
    Scene scene(options.input);
    if (!options.spp)
        options.spp = scene.spp;
    if (options.output.empty())
        options.output = scene.output;
    if (options.settings.depth < 0)
        options.settings.depth = scene.depth;
    int width = options.size ? options.size : scene.width,
        height = options.size ? options.size : scene.height;
    if (width <= 0 || height <= 0 || width > 16384 || height > 16384)
        throw std::invalid_argument("Invalid resolution");
    const auto integrator = makeIntegrator(options.integrator, options.settings);
    Film film(width, height);
    auto start = std::chrono::steady_clock::now();
    auto job = std::async(std::launch::async, [&] {
        render(scene, *integrator, options, film);
        film.save(options.output);
        std::cout << options.output << " " << width << "x" << height << " " << options.spp
                  << " spp "
                  << std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count()
                  << " s" << std::endl;
    });
    if (options.interactive)
        preview(film, options.spp, job);
    if (job.valid())
        job.get();
} catch (const std::exception &e) {
    std::cerr << "render: " << e.what() << "\n";
    return 1;
}
