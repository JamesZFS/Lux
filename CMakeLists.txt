cmake_minimum_required(VERSION 3.24)
project(Lux VERSION 0.2 LANGUAGES C CXX)

include(CTest)
find_package(Threads REQUIRED)
add_subdirectory(third_party)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(MSVC)
  add_compile_options(/W4)
else()
  add_compile_options(-Wall -Wextra -Wpedantic)
endif()

option(LUX_WITH_OPENVDB "Enable importing OpenVDB .vdb files" OFF)
if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/openvdb/nanovdb/nanovdb/NanoVDB.h")
  message(FATAL_ERROR "Missing NanoVDB. Run git submodule update --init --recursive")
endif()
add_library(volume_grid STATIC src/volume_grid.cpp)
target_include_directories(volume_grid SYSTEM PUBLIC third_party/openvdb/nanovdb)
find_package(ZLIB REQUIRED)
target_link_libraries(volume_grid PRIVATE ZLIB::ZLIB)
target_compile_definitions(volume_grid PRIVATE NANOVDB_USE_ZIP)
if(LUX_WITH_OPENVDB)
  find_package(OpenVDB CONFIG REQUIRED)
  target_link_libraries(volume_grid PRIVATE OpenVDB::openvdb)
  target_compile_definitions(volume_grid PRIVATE LUX_WITH_OPENVDB NANOVDB_USE_OPENVDB)
endif()

add_executable(volume_convert tools/volume_convert.cpp)
target_link_libraries(volume_convert PRIVATE volume_grid CLI11::CLI11)
target_include_directories(volume_convert PRIVATE src)

add_library(transport STATIC 
  src/texture.cpp src/mesh.cpp src/light.cpp src/scene.cpp src/render.cpp
  src/integrators/integrator.cpp src/integrators/path.cpp src/integrators/volpath.cpp src/integrators/fnee.cpp
  src/blackbody.cpp src/homo_medium.cpp src/phase.cpp src/vdb_medium.cpp)
target_include_directories(transport PUBLIC src PRIVATE third_party/embree/include third_party/stb)
target_link_libraries(transport PRIVATE volume_grid tinyobj miniply OpenEXR::OpenEXR embree nlohmann_json::nlohmann_json Threads::Threads)

configure_file(src/application.hpp.in generated/application.hpp @ONLY)
add_executable(lux src/main.cpp)
target_include_directories(lux PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_link_libraries(lux PRIVATE transport CLI11::CLI11 OpenEXR::OpenEXR SDL3::SDL3 Threads::Threads)

if(BUILD_TESTING)
  add_executable(unittest
    tests/basic.cpp
    tests/bsdf.cpp
    tests/chi2test.cpp
    tests/film.cpp
    tests/integrator.cpp
    tests/medium.cpp
    tests/scene.cpp
    tests/texture.cpp
  )
  target_link_libraries(unittest PRIVATE transport volume_grid Catch2::Catch2WithMain OpenEXR::OpenEXR nlohmann_json::nlohmann_json)
  include(third_party/Catch2/extras/Catch.cmake)
  catch_discover_tests(unittest WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
endif()

add_executable(scene_convert tools/scene_convert.cpp tools/mitsuba.cpp tools/pbrt.cpp)
target_include_directories(scene_convert PRIVATE src)
target_link_libraries(scene_convert PRIVATE pugixml CLI11::CLI11 nlohmann_json::nlohmann_json)
