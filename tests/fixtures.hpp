#pragma once
#include "sampler.hpp"
#include <chrono>
#include <filesystem>

namespace lux::test {

struct FixedSampler : Sampler {
    float value = .8f;

    float next() override { return value; }
};

struct TemporaryFile {
    std::filesystem::path path =
        std::filesystem::temp_directory_path() /
        ("lux-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));

    ~TemporaryFile() {
        std::error_code ec;
        std::filesystem::remove(path, ec);
    }
};

} // namespace lux::test
