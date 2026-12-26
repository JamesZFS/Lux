#pragma once
#include <iosfwd>
#include <nlohmann/json.hpp>
#include <string>

nlohmann::json readPbrt(std::istream &input, const std::string &source,
                        const std::string &destination);
void writePbrt(nlohmann::json scene, std::ostream &out);
