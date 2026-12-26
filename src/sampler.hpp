#pragma once
#include "math.hpp"
#include <bit>

namespace lux {

// PCG-XSH-RR 64/32. A path owns its stream regardless of worker scheduling.
class Sampler {
  public:
    virtual ~Sampler() = default;
    virtual float next() = 0;

    Vec2 pair() { return {next(), next()}; }
};

class IndependentSampler final : public Sampler {
    uint64_t state = 0, increment;

    uint32_t bits() {
        auto old = state;
        state = old * 6364136223846793005ULL + increment;
        return std::rotr(uint32_t(((old >> 18) ^ old) >> 27), int(old >> 59));
    }

  public:
    IndependentSampler(uint64_t seed, uint32_t pixel, uint32_t sample) {
        increment = 2 * ((uint64_t(pixel) << 32) | sample) + 1;
        bits();
        state += seed;
        bits();
    }

    float next() override { return float(bits() >> 8) * 0x1p-24f; }
};

} // namespace lux
