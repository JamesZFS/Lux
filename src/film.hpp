#pragma once
#include "rgb.hpp"
#include <ImfChannelList.h>
#include <ImfFrameBuffer.h>
#include <ImfHeader.h>
#include <ImfOutputFile.h>
#include <algorithm>
#include <atomic>
#include <half.h>
#include <limits>
#include <mutex>
#include <string>
#include <vector>

namespace lux {

struct Pixel {
    double r = 0, g = 0, b = 0;

    void add(RGB v) {
        r += v.r;
        g += v.g;
        b += v.b;
    }

    RGB mean(int n) const { return {float(r / n), float(g / n), float(b / n)}; }
};

enum class ExrPrecision { Half, Float };

struct Film {
    int width, height;
    std::vector<Pixel> sums;
    std::vector<RGB> image;
    std::mutex mutex;
    std::atomic<uint64_t> done = 0;

    Film(int w, int h) : width(w), height(h), sums(w * h), image(w * h) {}

    void save(const std::string &path, ExrPrecision precision = ExrPrecision::Half) {
        namespace exr = OPENEXR_IMF_NAMESPACE;
        const bool halfPrecision = precision == ExrPrecision::Half;
        const auto channelType = halfPrecision ? exr::HALF : exr::FLOAT;
        const size_t channelStride = halfPrecision ? sizeof(Imath::half) : sizeof(float);
        const size_t pixelStride = 3 * channelStride;

        // A zero row stride lets OpenEXR reuse the half buffer for every scanline.
        std::vector<Imath::half> scanline(halfPrecision ? size_t(width) * 3 : 0);
        auto *pixels = halfPrecision ? reinterpret_cast<char *>(scanline.data())
                                     : reinterpret_cast<char *>(image.data());
        const size_t rowStride = halfPrecision ? 0 : pixelStride * width;
        exr::Header header(width, height);
        exr::FrameBuffer frame;
        size_t offset = 0;
        for (auto name : {"R", "G", "B"}) {
            header.channels().insert(name, exr::Channel(channelType));
            frame.insert(name, exr::Slice(channelType, pixels + offset, pixelStride, rowStride));
            offset += channelStride;
        }
        exr::OutputFile out(path.c_str(), header);
        out.setFrameBuffer(frame);
        if (!halfPrecision) {
            out.writePixels(height);
            return;
        }

        const float maxHalf = std::numeric_limits<Imath::half>::max();
        for (int y = 0; y < height; ++y) {
            for (int x = 0; x < width; ++x) {
                const auto &[r, g, b] = image[size_t(y) * width + x];
                scanline[3 * x] = std::clamp(r, -maxHalf, maxHalf);
                scanline[3 * x + 1] = std::clamp(g, -maxHalf, maxHalf);
                scanline[3 * x + 2] = std::clamp(b, -maxHalf, maxHalf);
            }
            out.writePixels(1);
        }
    }
};

} // namespace lux
