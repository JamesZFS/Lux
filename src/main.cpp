#include "application.hpp"
#include "film.hpp"
#include "integrators/integrator.hpp"
#include "render.hpp"
#include <CLI/CLI.hpp>
#include <SDL3/SDL.h>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <format>
#include <future>
#include <mutex>
#include <print>
#include <string>
#include <thread>

namespace lux {

struct Options {
    std::string input, output;
    std::string integrator;
    Settings settings;
    int spp = 0, threads = std::max(1u, std::thread::hardware_concurrency()), size = 0, seed = 1;
    double timeLimit = 0;
    bool interactive = false, float32 = false;
    std::string schedule = "tile";
};

void configureArguments(CLI::App &app, Options &options) {
    options.settings.depth = -1;
    app.add_option("scene", options.input, "Lux scene (.lux, JSON format)")
        ->required()
        ->check(CLI::ExistingFile);
    app.add_flag("-i,--interactive", options.interactive, "Show the preview until closed");
    app.add_option("-o,--output", options.output, "Override the scene output EXR");
    app.add_flag("--float32", options.float32,
                 "Save 32-bit float EXR channels (default: 16-bit half)");
    app.add_option("--integrator", options.integrator, "Override the scene estimator")
        ->check(CLI::IsMember({"normal", "depth", "direct", "simplepath", "simplevolpath",
                               "volpath", "fnee", "path"}));
    app.add_option("--schedule", options.schedule, "Rendering order")
        ->check(CLI::IsMember({"tile", "sample"}))
        ->capture_default_str();
    app.add_option("--spp", options.spp, "Override the scene samples per pixel")
        ->check(CLI::PositiveNumber);
    app.add_option("--time", options.timeLimit,
                   "Render budget in seconds (uses sample scheduling and overrides SPP)")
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

void preview(Film &film, const RenderOptions &options, std::future<void> &job) {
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

    const int width = film.width, height = film.height;
    auto fit = [&](int availableWidth, int availableHeight) {
        const double scale =
            std::min({1.0, double(availableWidth) / width, double(availableHeight) / height});
        return SDL_Point{std::max(1, int(std::lround(width * scale))),
                         std::max(1, int(std::lround(height * scale)))};
    };

    SDL_Rect workArea{};
    SDL_Point initialSize{width, height};
    if (SDL_GetDisplayUsableBounds(SDL_GetPrimaryDisplay(), &workArea))
        initialSize = fit(workArea.w, workArea.h);
    if (!SDL_CreateWindowAndRenderer(applicationName, initialSize.x, initialSize.y,
                                     SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIDDEN, &ui.window,
                                     &ui.renderer))
        throw std::runtime_error(SDL_GetError());

    const auto display = SDL_GetDisplayForWindow(ui.window);
    if (SDL_GetDisplayUsableBounds(display, &workArea)) {
        int top = 0, left = 0, bottom = 0, right = 0;
        // Allow room for the title bar on backends that don't report decorations.
        if (!SDL_GetWindowBordersSize(ui.window, &top, &left, &bottom, &right))
            top = 32;
        initialSize =
            fit(std::max(1, workArea.w - left - right), std::max(1, workArea.h - top - bottom));
        SDL_SetWindowSize(ui.window, initialSize.x, initialSize.y);
        SDL_SetWindowPosition(ui.window, SDL_WINDOWPOS_CENTERED_DISPLAY(display),
                              SDL_WINDOWPOS_CENTERED_DISPLAY(display));
    }

    const float aspectRatio = float(width) / height;
    SDL_SetWindowAspectRatio(ui.window, aspectRatio, aspectRatio);
    if (!SDL_SetRenderLogicalPresentation(ui.renderer, width, height,
                                          SDL_LOGICAL_PRESENTATION_LETTERBOX))
        throw std::runtime_error(SDL_GetError());

    ui.texture = SDL_CreateTexture(ui.renderer, SDL_PIXELFORMAT_RGB24, SDL_TEXTUREACCESS_STREAMING,
                                   width, height);
    if (!ui.texture || !SDL_ShowWindow(ui.window))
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
        const uint64_t pixelCount = uint64_t(width) * height;
        const uint64_t samples = film.done.load();
        auto title = options.timeLimit > 0
                         ? std::format("{} {} spp", applicationName, samples / pixelCount)
                         : std::format("{} {}%", applicationName,
                                       100 * samples / (pixelCount * options.spp));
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

} // namespace lux

using namespace lux;

int main(int argc, char **argv) try {
    Options options;
    CLI::App app{std::format("{} - Physically based renderer for education and research purposes.",
                             applicationName)};
    configureArguments(app, options);
    CLI11_PARSE(app, argc, argv);
    if (!std::isfinite(options.timeLimit))
        throw std::invalid_argument("--time must be finite");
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
    const auto integrator = makeIntegrator(
        options.integrator.empty() ? scene.integrator : options.integrator, options.settings);
    Film film(width, height);
    const RenderOptions renderOptions{options.spp, options.threads, uint64_t(options.seed),
                                      options.schedule == "sample", options.timeLimit};
    auto job = std::async(std::launch::async, [&] {
        const double renderSeconds = render(scene, *integrator, renderOptions, film);
        film.save(options.output, options.float32 ? ExrPrecision::Float : ExrPrecision::Half);
        const auto spp = film.done.load() / (uint64_t(width) * height);
        std::println("{} {}x{} {} spp {} s", options.output, width, height, spp, renderSeconds);
    });
    if (options.interactive)
        preview(film, renderOptions, job);
    if (job.valid())
        job.get();
} catch (const std::exception &e) {
    std::println(stderr, "{}: {}", applicationName, e.what());
    return 1;
}
