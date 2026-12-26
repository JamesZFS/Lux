#include "mitsuba.hpp"
#include "pbrt.hpp"
#include "scene_format.hpp"
#include <CLI/CLI.hpp>
#include <algorithm>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

using Json = nlohmann::json;
using namespace lux;

namespace {

void require(bool valid, const std::string &message) {
    if (!valid)
        throw std::runtime_error(message);
}

// Arrays can stay inline at any depth if they contain no objects.
bool isInlineValue(const Json &value) {
    if (value.is_array())
        return std::ranges::all_of(value, isInlineValue);
    return value.is_primitive();
}

void writeLuxJson(std::ostream &out, const Json &value, size_t depth = 0,
                  bool inlineArray = false) {
    if (value.is_array() && (inlineArray || isInlineValue(value))) {
        out << '[';
        for (size_t i = 0; i < value.size(); ++i) {
            if (i > 0)
                out << ", ";
            writeLuxJson(out, value[i], depth, true);
        }
        out << ']';
        return;
    }
    if (!value.is_structured() || value.empty()) {
        out << value;
        return;
    }

    const bool object = value.is_object();
    const std::string indent(depth * 2, ' ');
    out << (object ? '{' : '[');
    for (auto item = value.begin(); item != value.end(); ++item) {
        if (item != value.begin())
            out << ',';
        out << '\n' << indent << "  ";
        if (object)
            out << Json(item.key()) << ": ";
        writeLuxJson(out, *item, depth + 1);
    }
    out << '\n' << indent << (object ? '}' : ']');
}

void writeLuxScene(Json scene, std::ostream &out) {
    normalizeSceneList(scene);
    writeLuxJson(out, scene);
    out << '\n';
}

} // namespace

int main(int argc, char **argv) try {
    CLI::App app{"Convert between Lux scenes and PBRT v4 or Mitsuba 3"};
    std::string source, destination;
    app.add_option("source", source)->required()->check(CLI::ExistingFile);
    app.add_option("destination", destination)->required();
    CLI11_PARSE(app, argc, argv);
    std::ifstream input(source);
    require(bool(input), "Cannot open " + source);
    std::ostringstream converted;
    const auto isLux = [](const std::string &name) {
        return name.ends_with(".lux") || name.ends_with(".json");
    };
    if (source.ends_with(".pbrt") && isLux(destination)) {
        writeLuxScene(readPbrt(input, source, destination), converted);
    } else if (source.ends_with(".xml") && isLux(destination)) {
        writeLuxScene(readMitsuba(source, destination), converted);
    } else if (isLux(source) && destination.ends_with(".pbrt")) {
        writePbrt(Json::parse(input), converted);
    } else if (isLux(source) && destination.ends_with(".xml")) {
        writeMitsuba(Json::parse(input), source, destination, converted);
    } else {
        throw std::invalid_argument("Unsupported conversion " + source + " -> " + destination);
    }
    std::ofstream output(destination);
    output.exceptions(std::ios::badbit | std::ios::failbit);
    output << converted.str();
    output.close();
} catch (const std::exception &error) {
    std::cerr << "scene_convert: " << error.what() << "\n";
    return 1;
}
