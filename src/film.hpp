#pragma once
#include "rgb.hpp"
#include <ImfChannelList.h>
#include <ImfFrameBuffer.h>
#include <ImfHeader.h>
#include <ImfOutputFile.h>
#include <atomic>
#include <mutex>
#include <string>
#include <vector>

namespace vr {

struct Pixel {
    double r = 0, g = 0, b = 0;

    void add(RGB v) {
        r += v.r;
        g += v.g;
        b += v.b;
    }

    RGB mean(int n) const { return {float(r / n), float(g / n), float(b / n)}; }
};

struct Film {
    int width, height;
    std::vector<Pixel> sums;
    std::vector<RGB> image;
    std::mutex mutex;
    std::atomic<uint64_t> done = 0;

    Film(int w, int h) : width(w), height(h), sums(w * h), image(w * h) {}

    void save(const std::string &path) {
        namespace exr = OPENEXR_IMF_NAMESPACE;
        exr::Header header(width, height);
        exr::FrameBuffer frame;
        size_t offset = 0;
        for (auto name : {"R", "G", "B"}) {
            header.channels().insert(name, exr::Channel(exr::FLOAT));
            frame.insert(name,
                         exr::Slice(exr::FLOAT, reinterpret_cast<char *>(image.data()) + offset,
                                    sizeof(RGB), sizeof(RGB) * width));
            offset += sizeof(float);
        }
        exr::OutputFile out(path.c_str(), header);
        out.setFrameBuffer(frame);
        out.writePixels(height);
    }
};

} // namespace vr
