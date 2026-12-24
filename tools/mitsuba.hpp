#pragma once
#include <filesystem>
#include <nlohmann/json.hpp>

nlohmann::json readMitsuba(const std::filesystem::path &source,
                           const std::filesystem::path &destination);
