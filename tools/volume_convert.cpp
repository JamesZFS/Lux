#include "volume_grid.hpp"
#include <CLI/CLI.hpp>
#include <bit>
#include <fstream>
#include <iostream>
#include <vector>

namespace {

void writeMitsubaVolume(const std::filesystem::path &file, const nanovdb::FloatGrid &grid) {
    static_assert(std::endian::native == std::endian::little);
    const auto &bounds = grid.tree().root().bbox();
    const auto lo = bounds.min() - nanovdb::Coord(1);
    const auto hi = bounds.max() + nanovdb::Coord(1);
    const auto lower = grid.indexToWorld(lo.asVec3d() - nanovdb::Vec3d(.5));
    const auto upper = grid.indexToWorld(hi.asVec3d() + nanovdb::Vec3d(.5));
    for (int axis = 0; axis < 3; ++axis) {
        nanovdb::Vec3d basis(0);
        basis[axis] = 1;
        const auto step = grid.indexToWorldDir(basis);
        if (step[axis] <= 0 || step[(axis + 1) % 3] != 0 || step[(axis + 2) % 3] != 0)
            throw std::invalid_argument(
                "Mitsuba volume export needs a positive axis-aligned grid transform");
    }

    std::ofstream out(file, std::ios::binary);
    out.exceptions(std::ios::badbit | std::ios::failbit);
    out.write("VOL\x03", 4);
    const int32_t header[]{1, hi[0] - lo[0] + 1, hi[1] - lo[1] + 1, hi[2] - lo[2] + 1, 1};
    const float box[]{float(lower[0]), float(lower[1]), float(lower[2]),
                      float(upper[0]), float(upper[1]), float(upper[2])};
    out.write(reinterpret_cast<const char *>(header), sizeof(header));
    out.write(reinterpret_cast<const char *>(box), sizeof(box));
    const auto accessor = grid.getAccessor();
    std::vector<float> row(header[1]);
    for (int z = lo[2]; z <= hi[2]; ++z) {
        for (int y = lo[1]; y <= hi[1]; ++y) {
            for (int x = lo[0]; x <= hi[0]; ++x)
                row[x - lo[0]] = lux::activeVoxelValue(accessor, nanovdb::Coord(x, y, z));
            out.write(reinterpret_cast<const char *>(row.data()), row.size() * sizeof(float));
        }
    }
}

} // namespace

int main(int argc, char **argv) {
    CLI::App app{"Convert OpenVDB or NanoVDB density grids for Lux, PBRT and Mitsuba"};
    std::string input, output, mitsubaVolume, densityGrid = "density", temperatureGrid,
                                              temperatureFile;
    std::vector<double> offset{0, 0, 0};
    app.add_option("input", input)->required()->check(CLI::ExistingFile);
    app.add_option("output", output)->required();
    app.add_option("mitsuba-volume", mitsubaVolume, "Optional Mitsuba .vol output");
    app.add_option("--translate", offset, "World offset to apply to an OpenVDB input")->expected(3);
    app.add_option("--density-grid", densityGrid, "Name of the input density grid");
    auto *temperatureOption = app.add_option("--temperature-grid", temperatureGrid,
                                             "Name of an optional temperature grid");
    app.add_option("--temperature-file", temperatureFile, "Separate temperature input")
        ->check(CLI::ExistingFile)
        ->needs(temperatureOption);
    CLI11_PARSE(app, argc, argv);
    try {
        const nanovdb::Vec3d translation(offset[0], offset[1], offset[2]);
        auto handle = lux::loadFloatGrid(input, densityGrid, translation);
        const auto *grid = handle.grid<float>();
        if (!grid)
            throw std::invalid_argument("Expected a float density grid");
        nanovdb::GridHandle<> temperature;
        if (!temperatureGrid.empty()) {
            if (temperatureGrid == densityGrid)
                throw std::invalid_argument("Density and temperature grids need distinct names");
            temperature = lux::loadFloatGrid(temperatureFile.empty() ? input : temperatureFile,
                                             temperatureGrid, translation);
            if (!temperature.grid<float>())
                throw std::invalid_argument("Expected a float temperature grid");
        }
        lux::writeFloatGrid(output, handle);
        if (temperature)
            lux::writeFloatGrid(output, temperature, true);
        if (!mitsubaVolume.empty())
            writeMitsubaVolume(mitsubaVolume, *grid);
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
