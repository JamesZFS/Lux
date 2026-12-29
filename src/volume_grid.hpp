#pragma once

#include <filesystem>
#include <nanovdb/GridHandle.h>
#include <string>

namespace lux {

nanovdb::GridHandle<> loadDensityGrid(const std::filesystem::path &file, const std::string &name,
                                      nanovdb::Vec3d translation = nanovdb::Vec3d(0));
void writeDensityGrid(const std::filesystem::path &file, nanovdb::GridHandle<> &handle);

inline float activeDensity(const auto &accessor, nanovdb::Coord voxel) {
    float value;
    return accessor.probeValue(voxel, value) ? value : 0;
}

} // namespace lux
