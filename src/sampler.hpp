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
    uint64_t state, increment;

    // SplitMix64's bijective finalizer: avalanche both halves of a packed path key.
    static uint64_t mix(uint64_t value) {
        value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ULL;
        value = (value ^ (value >> 27)) * 0x94d049bb133111ebULL;
        return value ^ (value >> 31);
    }

    uint32_t bits() {
        auto old = state;
        state = old * 6364136223846793005ULL + increment;
        return std::rotr(uint32_t(((old >> 18) ^ old) >> 27), int(old >> 59));
    }

  public:
    IndependentSampler(uint64_t seed, uint32_t pixel, uint32_t sample) {
        const uint64_t key = (uint64_t(pixel) << 32) | sample;
        // A PCG stream accepts any initial state. Hash the entire path key rather
        // than warming up from a common seed with linearly related increments.
        // For each seed, the initial state is a permutation of all 64-bit keys.
        // The offset also keeps seed zero from sharing the stream hash.
        state = mix(key + mix(seed + 0x9e3779b97f4a7c15ULL));
        increment = (mix(key) << 1) | 1;
    }

    float next() override { return float(bits() >> 8) * 0x1p-24f; }
};

} // namespace lux
