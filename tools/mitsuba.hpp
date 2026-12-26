#pragma once
#include <filesystem>
#include <iosfwd>
#include <nlohmann/json.hpp>

nlohmann::json readMitsuba(const std::filesystem::path &source,
                           const std::filesystem::path &destination);

void writeMitsuba(nlohmann::json scene, const std::filesystem::path &source,
                  const std::filesystem::path &destination, std::ostream &out);
