#include "volume_grid.hpp"
// PBRT's older NanoVDB reader requires the original segmented-file signature.
#undef NANOVDB_USE_NEW_MAGIC_NUMBERS
#include <nanovdb/io/IO.h>
#include <nanovdb/tools/GridChecksum.h>

#ifdef LUX_WITH_OPENVDB
#include <nanovdb/tools/CreateNanoGrid.h>
#include <openvdb/io/File.h>
#include <openvdb/openvdb.h>
#endif

namespace lux {

nanovdb::GridHandle<> loadDensityGrid(const std::filesystem::path &file, const std::string &name,
                                      nanovdb::Vec3d translation) {
    if (file.extension() == ".nvdb") {
        if (translation != nanovdb::Vec3d(0))
            throw std::invalid_argument("Grid translation requires an OpenVDB input file");
        return nanovdb::io::readGrid(file.string(), name);
    }
    if (file.extension() != ".vdb")
        throw std::invalid_argument("Expected a .vdb or .nvdb density grid");

#ifdef LUX_WITH_OPENVDB
    static const bool initialized = [] {
        openvdb::initialize();
        return true;
    }();
    (void)initialized;
    openvdb::io::File input(file.string());
    input.open();
    const auto grid = openvdb::gridPtrCast<openvdb::FloatGrid>(input.readGrid(name));
    if (!grid || !grid->transform().isLinear() || grid->background() != 0 || grid->empty())
        throw std::invalid_argument(
            "Expected a nonempty float density grid with a linear transform and zero background");
    grid->transform().postTranslate(openvdb::Vec3d(translation[0], translation[1], translation[2]));
    return nanovdb::tools::createNanoGrid(*grid);
#else
    throw std::invalid_argument(
        "Build with LUX_WITH_OPENVDB=ON to open .vdb files, or convert to .nvdb");
#endif
}

void writeDensityGrid(const std::filesystem::path &file, nanovdb::GridHandle<> &handle) {
    auto *grid = handle.grid<float>();
    if (!grid)
        throw std::invalid_argument("Expected a float density grid");
    grid->data()->mMagic = NANOVDB_MAGIC_NUMB;
    nanovdb::tools::updateChecksum(grid->data());
    nanovdb::io::writeGrid(file.string(), handle);
}

} // namespace lux
