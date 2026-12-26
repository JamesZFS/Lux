#pragma once
#include "math.hpp"
#include "rgb.hpp"
#include <nlohmann/json.hpp>
#include <numbers>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

namespace lux {

// A number remains a convenient shorthand for a neutral RGB triple.
inline RGB readSceneColor(const nlohmann::json &value) {
    RGB c;
    if (value.is_number())
        c = RGB::gray(value.get<float>());
    else if (value.is_array() && value.size() == 3)
        c = {value.at(0), value.at(1), value.at(2)};
    else
        throw std::invalid_argument("Expected a scalar or an RGB triple");
    if (!c.finite() || std::min({c.r, c.g, c.b}) < 0)
        throw std::invalid_argument("Invalid RGB value");
    return c;
}

inline std::optional<RGB> readAreaLightPower(const nlohmann::json &object) {
    if (!object.contains("power"))
        return std::nullopt;
    if (object.contains("emission"))
        throw std::invalid_argument("Area lights accept either power or emission");
    return readSceneColor(object.at("power"));
}

inline double sphereSurfaceArea(double radius) {
    return 4 * std::numbers::pi * radius * radius;
}

inline RGB areaLightRadiance(RGB power, double area) {
    if (power.maxChannel() == 0)
        return {};
    if (!(area > 0 && std::isfinite(area)))
        throw std::invalid_argument("Positive area light power requires finite, nonzero area");
    const double normalization = std::numbers::pi * area;
    RGB radiance{float(power.r / normalization), float(power.g / normalization),
                 float(power.b / normalization)};
    if (!radiance.finite())
        throw std::invalid_argument("Area light radiance is out of range");
    return radiance;
}

inline Transform readAffineTransform(const nlohmann::json &matrix) {
    if (matrix.size() != 16 || matrix.at(3) != 0 || matrix.at(7) != 0 || matrix.at(11) != 0 ||
        matrix.at(15) != 1)
        throw std::invalid_argument("Expected column-major affine matrix");
    auto column = [&](int i) -> Vec3 { return {matrix.at(i), matrix.at(i + 1), matrix.at(i + 2)}; };
    Transform transform{column(0), column(4), column(8), column(12)};
    if (dot(transform.x, cross(transform.y, transform.z)) == 0)
        throw std::invalid_argument("Singular transform");
    return transform;
}

inline Transform readMeshTransform(const nlohmann::json &object) {
    if (object.contains("matrix"))
        return readAffineTransform(object.at("matrix"));

    auto transform = Transform::rotateY(object.value("rotateY", 0.f));
    if (object.contains("translate")) {
        const auto &translation = object.at("translate");
        transform.translation = {translation.at(0), translation.at(1), translation.at(2)};
    }
    if (object.contains("scale")) {
        const auto &scale = object.at("scale");
        transform.x = transform.x * scale.at(0).get<float>();
        transform.y = transform.y * scale.at(1).get<float>();
        transform.z = transform.z * scale.at(2).get<float>();
    }
    return transform;
}

inline void normalizeSceneList(nlohmann::json &document) {
    using Json = nlohmann::json;
    // Keep the legacy light and geometry ordering for deterministic sampling.
    constexpr std::pair<const char *, const char *> groups[] = {
        {"distantLights", "distantLight"},
        {"points", "pointLight"},
        {"meshes", "mesh"},
        {"spheres", "sphere"},
    };
    if (document.contains("scene")) {
        if (!document.at("scene").is_array())
            throw std::invalid_argument("Expected scene to be an array");
        for (auto [group, type] : groups)
            if (document.contains(group))
                throw std::invalid_argument("Cannot combine scene with " + std::string(group));
        return;
    }

    auto objects = Json::array();
    for (auto [group, type] : groups) {
        auto entries = document.find(group);
        if (entries == document.end())
            continue;
        if (!entries->is_array())
            throw std::invalid_argument("Expected an array for " + std::string(group));
        for (auto &entry : *entries) {
            if (!entry.is_object())
                throw std::invalid_argument("Expected objects in " + std::string(group));
            entry["type"] = type;
            objects.push_back(std::move(entry));
        }
        document.erase(entries);
    }
    document["scene"] = std::move(objects);
}

} // namespace lux
