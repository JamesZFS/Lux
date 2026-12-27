#include "mitsuba.hpp"
#include "math.hpp"
#include "scene_format.hpp"
#include <array>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <pugixml.hpp>
#include <set>
#include <sstream>
#include <string_view>

namespace {

using Json = nlohmann::json;
using Node = pugi::xml_node;
using lux::cross;
using lux::dot;
using lux::Point;
using lux::Transform;
using lux::unit;
using lux::Vec3;

void require(bool valid, const std::string &message) {
    if (!valid)
        throw std::runtime_error(message);
}

std::string type(Node node) {
    return node.attribute("type").value();
}

Node property(Node node, const char *name) {
    return node.find_child_by_attribute("name", name);
}

std::string value(Node node, const char *name) {
    return property(node, name).attribute("value").value();
}

std::vector<float> numbers(std::string text) {
    std::replace(text.begin(), text.end(), ',', ' ');
    std::istringstream input(text);
    std::vector<float> result;
    input >> std::ws;
    while (!input.eof()) {
        float value;
        require(bool(input >> value) && std::isfinite(value), "Invalid Mitsuba value " + text);
        result.push_back(value);
        input >> std::ws;
    }
    require(!result.empty(), "Expected a Mitsuba numeric value");
    return result;
}

Vec3 vector3(const Json &value, size_t offset = 0) {
    return {value.at(offset), value.at(offset + 1), value.at(offset + 2)};
}

Json triple(Vec3 value) {
    return {value.x, value.y, value.z};
}

Vec3 coordinates(Node node, Vec3 fallback = {}) {
    if (node.attribute("value")) {
        const auto values = numbers(node.attribute("value").value());
        require(values.size() == 3, "Expected three Mitsuba coordinates");
        return {values[0], values[1], values[2]};
    }
    return {node.attribute("x").as_float(fallback.x), node.attribute("y").as_float(fallback.y),
            node.attribute("z").as_float(fallback.z)};
}

Json spectrum(Node node, Json fallback) {
    if (!node)
        return fallback;
    require(node.attribute("value"), "Expected a constant RGB or scalar Mitsuba spectrum");
    auto values = numbers(node.attribute("value").value());
    require(values.size() == 1 || values.size() == 3, "Expected a Mitsuba RGB triple or scalar");
    if (values.size() == 1)
        return values[0];
    return values;
}

Transform lookAt(Vec3 origin, Vec3 target, Vec3 vertical) {
    Vec3 forward = unit(target - origin), left = unit(cross(vertical, forward));
    return {left, cross(forward, left), forward, origin};
}

Transform compose(Transform outer, Transform inner) {
    return {outer.vector(inner.x), outer.vector(inner.y), outer.vector(inner.z),
            outer.vector(inner.translation) + outer.translation};
}

Transform readTransform(Node transform) {
    Transform result;
    for (Node node : transform.children()) {
        Transform step;
        std::string_view tag = node.name();
        if (tag == "matrix") {
            const auto v = numbers(node.attribute("value").value());
            require(v.size() == 16 && v[12] == 0 && v[13] == 0 && v[14] == 0 && v[15] == 1,
                    "Expected a Mitsuba affine 4 x 4 matrix");
            step = {
                {v[0], v[4], v[8]}, {v[1], v[5], v[9]}, {v[2], v[6], v[10]}, {v[3], v[7], v[11]}};
        } else if (tag == "lookat") {
            auto axis = [&](const char *name) {
                const auto v = numbers(node.attribute(name).value());
                require(v.size() == 3, "Expected three lookat coordinates");
                return Vec3{v[0], v[1], v[2]};
            };
            step = lookAt(axis("origin"), axis("target"),
                          node.attribute("up") ? axis("up") : Vec3{0, 1, 0});
        } else if (tag == "translate") {
            step.translation = coordinates(node);
        } else if (tag == "scale") {
            Vec3 scale = node.attribute("value")
                             ? Vec3{1, 1, 1} * node.attribute("value").as_float()
                             : coordinates(node, {1, 1, 1});
            step = {{scale.x, 0, 0}, {0, scale.y, 0}, {0, 0, scale.z}, {}};
        } else if (tag == "rotate") {
            Vec3 axis = unit(coordinates(node));
            float angle = node.attribute("angle").as_float() * lux::pi / 180;
            auto rotate = [&](Vec3 v) {
                return v * std::cos(angle) + cross(axis, v) * std::sin(angle) +
                       axis * (dot(axis, v) * (1 - std::cos(angle)));
            };
            step = {rotate({1, 0, 0}), rotate({0, 1, 0}), rotate({0, 0, 1}), {}};
        } else {
            throw std::runtime_error("Unsupported Mitsuba transform " + std::string(tag));
        }
        result = compose(step, result);
    }
    return result;
}

Json columnMajor(Transform t) {
    return {t.x.x, t.x.y, t.x.z, 0, t.y.x,           t.y.y,           t.y.z,           0,
            t.z.x, t.z.y, t.z.z, 0, t.translation.x, t.translation.y, t.translation.z, 1};
}

class Importer {
    std::filesystem::path root, output;
    std::map<std::string, std::string> defaults;
    std::map<std::string, Json> masks;
    std::set<std::string> warnings;
    Json scene = {{"scene", Json::array()}, {"materials", Json::object()}};

    int integer(Node node, const char *name, int fallback) {
        auto text = value(node, name);
        if (text.empty())
            return fallback;
        return std::stoi(text.front() == '$' ? defaults.at(text.substr(1)) : text);
    }

    std::string file(Node node) const {
        auto filename = value(node, "filename");
        if (filename.empty())
            throw std::runtime_error("Missing Mitsuba asset");
        return (root / filename).lexically_normal().lexically_relative(output).generic_string();
    }

    void medium(Node node, const std::string &name) {
        require(type(node) == "homogeneous", "Only homogeneous Mitsuba media are supported");
        const auto scale = property(node, "scale").attribute("value").as_float(1);
        const auto extinction = lux::readSceneColor(spectrum(property(node, "sigma_t"), 1)) * scale;
        Json definition = {{"type", "homogeneous"},
                           {"mu_t", {extinction.r, extinction.g, extinction.b}},
                           {"albedo", spectrum(property(node, "albedo"), .75)}};
        if (auto phase = node.child("phase")) {
            const auto kind = type(phase);
            require(kind == "isotropic" || kind == "hg", "Unsupported Mitsuba phase " + kind);
            if (kind == "hg") {
                scene["phases"][name] = {{"type", "hg"},
                                         {"g", property(phase, "g").attribute("value").as_float()}};
                definition["phase"] = name;
            }
        }
        scene["media"][name] = std::move(definition);
    }

    void mediumBinding(Node parent, const char *role, const char *key, Json &object,
                       const std::string &inlineName) {
        const auto node = property(parent, role);
        if (!node)
            return;
        std::string name = node.attribute("id").value();
        if (std::string_view(node.name()) == "medium") {
            if (name.empty())
                name = inlineName;
            medium(node, name);
        }
        require(scene.contains("media") && scene.at("media").contains(name),
                "Unknown Mitsuba medium " + name);
        object[key] = name;
    }

    void camera(Node sensor) {
        const bool thinLens = type(sensor) == "thinlens";
        require(type(sensor) == "perspective" || thinLens,
                "Expected a perspective or thinlens sensor");
        auto film = sensor.child("film");
        int width = integer(film, "width", 768), height = integer(film, "height", 576);
        scene["resolution"] = {width, height};
        scene["filter"] = type(film.child("rfilter")) == "tent" ? "triangle" : "box";
        scene["spp"] = integer(sensor.child("sampler"), "sample_count", 16);
        auto pose = readTransform(property(sensor, "to_world"));
        auto origin = pose.translation, forward = unit(pose.z);
        float fov = std::stof(value(sensor, "fov"));
        const auto axis = value(sensor, "fov_axis");
        const auto shorter = float(std::min(width, height));
        float basis = width;
        if (axis == "y")
            basis = height;
        else if (axis == "smaller")
            basis = shorter;
        else if (axis == "larger")
            basis = std::max(width, height);
        else if (axis == "diagonal")
            basis = std::hypot(float(width), float(height));
        else
            require(axis.empty() || axis == "x", "Unsupported Mitsuba FOV axis " + axis);
        fov = 360 / lux::pi * std::atan(shorter / basis * std::tan(fov * lux::pi / 360));
        scene["camera"] = {{"origin", triple(origin)},
                           {"target", triple(origin + forward)},
                           {"up", triple(unit(pose.y))},
                           {"flipX", dot(cross(pose.y, forward), pose.x) > 0},
                           {"fov", fov}};
        Json mediumFields;
        mediumBinding(sensor, "medium", "medium", mediumFields, "camera-medium");
        scene["camera"].update(mediumFields.is_null() ? Json::object() : mediumFields);
        if (thinLens) {
            scene["camera"]["radius"] =
                property(sensor, "aperture_radius").attribute("value").as_float();
            scene["camera"]["focus"] =
                property(sensor, "focus_distance").attribute("value").as_float(1);
        }
    }

    Json bitmap(Node node) const {
        auto uv = readTransform(property(node, "to_uv"));
        require(uv.x.y == 0 && uv.y.x == 0,
                "Rotated or sheared bitmap UV transforms are unsupported");
        return {{"file", file(node)},
                {"linear", property(node, "raw").attribute("value").as_bool()},
                {"uvScale", {uv.x.x, uv.y.y}},
                {"uvOffset", {uv.translation.x, uv.translation.y}}};
    }

    void material(Node node, std::string name = {}) {
        Json result;
        while (node) {
            if (name.empty() && node.attribute("id"))
                name = node.attribute("id").value();
            auto kind = type(node);
            if (kind == "mask") {
                masks[name] = bitmap(property(node, "opacity"));
                warnings.insert("Named Mitsuba masks are imported as binary Lux alpha cutouts.");
            } else if (kind == "bumpmap") {
                warnings.insert("Mitsuba bump maps are omitted in Lux.");
            } else if (kind != "twosided") {
                break;
            }
            node = node.child("bsdf");
        }
        auto kind = type(node);
        if (name.empty())
            throw std::runtime_error("Expected named Mitsuba BSDF");
        float alpha = property(node, "alpha").attribute("value").as_float(.01f);
        if (kind == "null")
            result = {{"type", "null"}};
        else if (kind == "diffuse" || kind == "plastic" || kind == "roughplastic") {
            bool coated = kind != "diffuse";
            result["type"] = coated ? "coateddiffuse" : "diffuse";
            if (coated) {
                result["roughness"] = alpha;
                warnings.insert("Mitsuba plastic BSDFs are approximated as Lux coateddiffuse.");
            }
            auto color = property(node, coated ? "diffuse_reflectance" : "reflectance");
            if (!color)
                result["reflectance"] = .5;
            else if (type(color) == "bitmap")
                result["texture"] = bitmap(color);
            else
                result["reflectance"] = spectrum(color, .5);
        } else if (kind == "conductor" || kind == "roughconductor") {
            if (kind == "conductor" && value(node, "material") == "none" && !property(node, "eta"))
                result = {{"type", "mirror"},
                          {"reflectance", spectrum(property(node, "specular_reflectance"), 1)}};
            else {
                require(property(node, "eta") && property(node, "k"),
                        "Mitsuba conductor import requires explicit eta and k");
                if (kind == "roughconductor" && value(node, "distribution") != "ggx")
                    warnings.insert("Mitsuba non-GGX conductors are approximated as Lux GGX.");
                result = {{"type", "conductor"},
                          {"roughness", kind == "conductor" ? 0.f : alpha},
                          {"smithMasking", "separable"},
                          {"eta", spectrum(property(node, "eta"), 0)},
                          {"k", spectrum(property(node, "k"), 0)},
                          {"reflectance", spectrum(property(node, "specular_reflectance"), 1)}};
            }
        } else if (kind == "thindielectric" || kind == "dielectric") {
            result = {{"type", kind == "dielectric" ? "dielectric" : "thinDielectric"},
                      {"reflectance", spectrum(property(node, "specular_reflectance"), 1)},
                      {"eta", property(node, "int_ior").attribute("value").as_float(1.5f) /
                                  property(node, "ext_ior").attribute("value").as_float(1)}};
        } else
            throw std::runtime_error("Unsupported Mitsuba BSDF " + kind);
        scene["materials"][name] = result;
    }

    void shape(Node node) {
        const auto local = node.child("bsdf");
        const auto maskReference = type(local) == "mask" ? local.child("ref") : Node{};
        auto materialReference = maskReference;
        if (!materialReference) {
            for (auto ref : node.children("ref")) {
                const std::string_view role = ref.attribute("name").value();
                if (role != "interior" && role != "exterior") {
                    materialReference = ref;
                    break;
                }
            }
        }
        std::string name = materialReference.attribute("id").value();
        if (name.empty()) {
            size_t index = scene["scene"].size();
            do {
                name = "inline-bsdf-" + std::to_string(index++);
            } while (scene["materials"].contains(name));
            if (local)
                material(local, name);
            else if (property(node, "interior") || property(node, "exterior"))
                scene["materials"][name] = {{"type", "null"}};
            else
                scene["materials"][name] = {{"type", "diffuse"}, {"reflectance", .5}};
        }
        require(scene["materials"].contains(name), "Unknown material " + name);
        const auto kind = type(node);
        require(!property(node, "flip_normals").attribute("value").as_bool(),
                "Mitsuba flip_normals is unsupported");
        const auto transform = readTransform(property(node, "to_world"));
        Json mesh = {{"type", kind == "sphere" ? "sphere" : "mesh"}, {"material", name}};
        if (masks.contains(name))
            mesh["alpha"] = masks.at(name);
        if (maskReference)
            mesh["opacity"] = bitmap(property(local, "opacity"));
        if (kind == "sphere") {
            require(!mesh.contains("alpha") && !mesh.contains("opacity"),
                    "Masked spheres are unsupported in Lux");
            const auto scale = lux::length(transform.x);
            const float tolerance = 1e-5f * scale;
            require(scale > 0 && std::abs(lux::length(transform.y) - scale) <= tolerance &&
                        std::abs(lux::length(transform.z) - scale) <= tolerance &&
                        std::abs(dot(transform.x, transform.y)) <= tolerance * scale &&
                        std::abs(dot(transform.x, transform.z)) <= tolerance * scale &&
                        std::abs(dot(transform.y, transform.z)) <= tolerance * scale,
                    "Expected a uniformly scaled Mitsuba sphere");
            mesh["center"] = triple(transform.vector(coordinates(property(node, "center"))) +
                                    transform.translation);
            mesh["radius"] = scale * property(node, "radius").attribute("value").as_float(1);
        } else {
            mesh["matrix"] = columnMajor(transform);
            if (kind == "rectangle") {
                mesh["positions"] = {-1, -1, 0, 1, -1, 0, 1, 1, 0, -1, 1, 0};
                mesh["indices"] = {0, 1, 2, 0, 2, 3};
                mesh["uv"] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
            } else if (kind == "obj" || kind == "ply") {
                mesh["file"] = file(node);
                mesh["faceNormals"] = property(node, "face_normals").attribute("value").as_bool();
                mesh["flipV"] =
                    property(node, "flip_tex_coords").attribute("value").as_bool(kind == "obj");
            } else {
                throw std::runtime_error("Unsupported Mitsuba shape " + kind);
            }
        }
        if (auto emitter = node.child("emitter")) {
            require(type(emitter) == "area", "Expected an area emitter on a Mitsuba shape");
            require(!property(emitter, "two_sided").attribute("value").as_bool(),
                    "Lux area emitters are one-sided");
            mesh["emission"] = spectrum(property(emitter, "radiance"), 1);
        }
        for (const char *side : {"interior", "exterior"})
            mediumBinding(node, side, side, mesh,
                          "medium-" + std::to_string(scene["scene"].size()) + "-" + side);
        scene["scene"].push_back(std::move(mesh));
    }

    void emitter(Node node) {
        const auto kind = type(node);
        if (kind == "point") {
            auto position = property(node, "position");
            Vec3 origin = position ? coordinates(position)
                                   : readTransform(property(node, "to_world")).translation;
            auto power =
                lux::readSceneColor(spectrum(property(node, "intensity"), 1)) * (4 * lux::pi);
            scene["scene"].push_back({{"type", "pointLight"},
                                      {"position", triple(origin)},
                                      {"power", {power.r, power.g, power.b}}});
        } else if (kind == "directional") {
            require(property(node, "angle").attribute("value").as_float() == 0,
                    "Lux directional lights have zero angular diameter");
            auto direction = property(node, "direction");
            Vec3 outgoing =
                direction ? coordinates(direction) : readTransform(property(node, "to_world")).z;
            scene["scene"].push_back({{"type", "distantLight"},
                                      {"direction", triple(-unit(outgoing))},
                                      {"intensity", spectrum(property(node, "irradiance"), 1)}});
        } else if (kind == "constant") {
            require(!scene.contains("environment"), "Only one environment emitter is supported");
            scene["environment"] = spectrum(property(node, "radiance"), 1);
        } else {
            throw std::runtime_error("Unsupported Mitsuba emitter " + kind);
        }
    }

  public:
    Importer(std::filesystem::path source, std::filesystem::path destination)
        : root(std::filesystem::absolute(source).parent_path()),
          output(std::filesystem::absolute(destination).parent_path()) {}

    Json read(Node document) {
        for (Node node : document.children("default"))
            defaults[node.attribute("name").value()] = node.attribute("value").value();
        for (Node node : document.children("medium")) {
            const std::string name = node.attribute("id").value();
            require(!name.empty(), "Expected a named Mitsuba medium");
            medium(node, name);
        }
        for (Node node : document.children("bsdf"))
            material(node);
        for (Node node : document.children()) {
            std::string tag = node.name();
            if (tag == "default" || tag == "bsdf" || tag == "medium")
                continue;
            if (tag == "sensor")
                camera(node);
            else if (tag == "integrator") {
                int depth = integer(node, "max_depth", 9);
                require(depth >= 1, "Mitsuba import requires a finite positive maximum depth");
                scene["depth"] = depth - 1;
                if (auto roulette = property(node, "rr_depth"))
                    std::cerr << "Mitsuba rr_depth is a Lux command-line option (value "
                              << roulette.attribute("value").value() << ").\n";
            } else if (tag == "shape")
                shape(node);
            else if (tag == "emitter")
                emitter(node);
            else
                throw std::runtime_error("Unsupported Mitsuba element " + tag);
        }
        require(scene.contains("camera") &&
                    (!scene["scene"].empty() || scene.contains("environment")),
                "Incomplete Mitsuba scene");
        for (const auto &message : warnings)
            std::cerr << "Warning: " << message << '\n';
        return std::move(scene);
    }
};

Node plugin(Node parent, const char *tag, const char *kind) {
    auto node = parent.append_child(tag);
    node.append_attribute("type").set_value(kind);
    return node;
}

template <class T> void parameter(Node parent, const char *tag, const char *name, const T &value) {
    auto node = parent.append_child(tag);
    node.append_attribute("name").set_value(name);
    node.append_attribute("value").set_value(value);
}

std::string quantities(std::initializer_list<float> values) {
    std::ostringstream result;
    result << std::setprecision(std::numeric_limits<float>::max_digits10);
    for (auto i = values.begin(); i != values.end(); ++i) {
        if (i != values.begin())
            result << ' ';
        result << *i;
    }
    return result.str();
}

void writeColor(Node parent, const char *name, lux::RGB color) {
    const auto text = quantities({color.r, color.g, color.b});
    parameter(parent, "rgb", name, text.c_str());
}

void writeCoordinates(Node parent, const char *tag, const char *name, Vec3 point) {
    const auto text = quantities({point.x, point.y, point.z});
    parameter(parent, tag, name, text.c_str());
}

void writeTransform(Node parent, const char *name, Transform t) {
    auto transform = parent.append_child("transform");
    transform.append_attribute("name").set_value(name);
    const auto text =
        quantities({t.x.x, t.y.x, t.z.x, t.translation.x, t.x.y, t.y.y, t.z.y, t.translation.y,
                    t.x.z, t.y.z, t.z.z, t.translation.z, 0, 0, 0, 1});
    transform.append_child("matrix").append_attribute("value").set_value(text.c_str());
}

class Exporter {
    using Path = std::filesystem::path;
    Path sourceDirectory, outputDirectory, meshDirectory;
    std::vector<std::pair<Path, std::string>> assets;
    std::set<std::string> warnings;

    std::string assetPath(const Json &object) const {
        auto absolute = (sourceDirectory / object.at("file").get<std::string>()).lexically_normal();
        auto relative = absolute.lexically_relative(outputDirectory);
        return (relative.empty() ? absolute : relative).generic_string();
    }

    void medium(Node root, const std::string &name, const Json &definition, const Json &phases) {
        require(definition.at("type") == "homogeneous", "Only homogeneous Lux media are supported");
        auto node = plugin(root, "medium", "homogeneous");
        node.append_attribute("id").set_value(name.c_str());
        const auto extinction = lux::readSceneColor(definition.at("mu_t"));
        const float scale = std::max(1.f, extinction.maxChannel());
        parameter(node, "float", "scale", scale);
        writeColor(node, "sigma_t", extinction / scale);
        writeColor(node, "albedo", lux::readSceneColor(definition.at("albedo")));
        if (definition.contains("phase")) {
            const auto &phase = phases.at(definition.at("phase").get<std::string>());
            const auto kind = phase.at("type").get<std::string>();
            require(kind == "isotropic" || kind == "hg", "Unsupported Lux phase " + kind);
            auto phaseNode = plugin(node, "phase", kind.c_str());
            if (kind == "hg")
                parameter(phaseNode, "float", "g", phase.at("g").get<float>());
        }
    }

    static void mediumReference(Node node, const Json &object, const char *key) {
        if (!object.contains(key) || object.at(key).is_null())
            return;
        auto ref = node.append_child("ref");
        ref.append_attribute("name").set_value(key);
        ref.append_attribute("id").set_value(object.at(key).get<std::string>().c_str());
    }

    void camera(Node root, const Json &scene) {
        auto integrator =
            plugin(root, "integrator",
                   scene.contains("media") && !scene.at("media").empty() ? "volpath" : "path");
        parameter(integrator, "integer", "max_depth", scene.value("depth", 8) + 1);
        const auto &params = scene.at("camera");
        float radius = params.value("radius", 0.f);
        auto sensor = plugin(root, "sensor", radius > 0 ? "thinlens" : "perspective");
        parameter(sensor, "float", "fov", params.at("fov").get<float>());
        parameter(sensor, "string", "fov_axis", "smaller");
        auto cameraPose = lookAt(vector3(params.at("origin")), vector3(params.at("target")),
                                 vector3(params.at("up")));
        // Mitsuba projects camera-space +X toward the left side of the image.
        if (!params.value("flipX", false))
            cameraPose.x = -cameraPose.x;
        writeTransform(sensor, "to_world", cameraPose);
        if (radius > 0) {
            parameter(sensor, "float", "aperture_radius", radius);
            parameter(sensor, "float", "focus_distance", params.value("focus", 1.f));
        }
        mediumReference(sensor, params, "medium");
        auto sampler = plugin(sensor, "sampler", "independent");
        parameter(sampler, "integer", "sample_count", scene.value("spp", 64));
        auto film = plugin(sensor, "film", "hdrfilm");
        const auto &size = scene.at("resolution");
        parameter(film, "integer", "width", size.at(0).get<int>());
        parameter(film, "integer", "height", size.at(1).get<int>());
        parameter(film, "string", "file_format", "openexr");
        parameter(film, "string", "pixel_format", "rgb");
        const auto filter = scene.value("filter", "box");
        require(filter == "box" || filter == "triangle", "Unsupported Lux pixel filter " + filter);
        plugin(film, "rfilter", filter == "triangle" ? "tent" : "box");
    }

    void bitmap(Node parent, const char *name, const Json &texture) const {
        require(texture.value("scale", 1.f) == 1, "Mitsuba export requires unscaled bitmap values");
        auto node = plugin(parent, "texture", "bitmap");
        node.append_attribute("name").set_value(name);
        parameter(node, "string", "filename", assetPath(texture).c_str());
        parameter(node, "boolean", "raw", texture.value("linear", false));
        if (texture.contains("uvScale") || texture.contains("uvOffset")) {
            auto scale = texture.value("uvScale", Json{1, 1});
            auto offset = texture.value("uvOffset", Json{0, 0});
            writeTransform(node, "to_uv",
                           {{scale.at(0), 0, 0},
                            {0, scale.at(1), 0},
                            {0, 0, 1},
                            {offset.at(0), offset.at(1), 0}});
        }
    }

    void material(Node root, const std::string &name, const Json &material) {
        auto kind = material.at("type").get<std::string>();
        const bool specularTransmission = kind == "dielectric" || kind == "thinDielectric";
        auto outer = root.append_child("bsdf");
        outer.append_attribute("id").set_value(name.c_str());
        auto node = outer;
        if (!specularTransmission && kind != "null") {
            outer.append_attribute("type").set_value("twosided");
            node = outer.append_child("bsdf");
        }
        auto reflectance = lux::readSceneColor(material.value("reflectance", Json(1)));
        auto setType = [&](const char *name) { node.append_attribute("type").set_value(name); };
        if (kind == "null") {
            setType("null");
        } else if (kind == "diffuse" || kind == "coateddiffuse" || kind == "plastic") {
            const bool coated = kind != "diffuse";
            setType(coated ? "roughplastic" : "diffuse");
            if (coated) {
                parameter(node, "string", "distribution", "ggx");
                parameter(node, "float", "alpha", material.at("roughness").get<float>());
                parameter(node, "float", "int_ior", material.value("eta", 1.5f));
                parameter(node, "float", "ext_ior", 1.f);
                parameter(node, "boolean", "nonlinear", material.value("nonlinear", false));
                warnings.insert(
                    "Lux coated and plastic BSDFs are approximated as Mitsuba roughplastic.");
            }
            const char *name = coated ? "diffuse_reflectance" : "reflectance";
            if (material.contains("texture")) {
                require(reflectance == lux::RGB::gray(1),
                        "Mitsuba export requires white reflectance with bitmap materials");
                bitmap(node, name, material.at("texture"));
            } else {
                writeColor(node, name, reflectance);
            }
        } else if (kind == "mirror" || kind == "conductor") {
            float alpha = material.value("roughness", 0.f);
            setType(alpha > 0 ? "roughconductor" : "conductor");
            if (kind == "mirror") {
                parameter(node, "string", "material", "none");
            } else {
                writeColor(node, "eta", lux::readSceneColor(material.at("eta")));
                writeColor(node, "k", lux::readSceneColor(material.at("k")));
                if (alpha > 0) {
                    parameter(node, "string", "distribution", "ggx");
                    parameter(node, "float", "alpha", alpha);
                    if (material.value("smithMasking", "correlated") == "correlated")
                        warnings.insert("Mitsuba GGX uses separable Smith masking.");
                }
            }
            writeColor(node, "specular_reflectance", reflectance);
        } else if (specularTransmission) {
            setType(kind == "dielectric" ? "dielectric" : "thindielectric");
            parameter(node, "float", "int_ior", material.value("eta", 1.5f));
            parameter(node, "float", "ext_ior", 1.f);
            if (kind == "dielectric") {
                writeColor(node, "specular_reflectance", reflectance);
                writeColor(node, "specular_transmittance", reflectance);
            }
        } else {
            throw std::runtime_error("Unsupported Lux material for Mitsuba export: " + kind);
        }
    }

    std::pair<std::string, double> inlineMesh(const Json &object, Transform transform) {
        const auto &positions = object.at("positions");
        const auto &indices = object.at("indices");
        require(positions.size() % 3 == 0 && indices.size() % 3 == 0 && !positions.empty() &&
                    !indices.empty(),
                "Expected vertices and triangle triples");
        const auto vertices = positions.size() / 3;
        const bool hasNormals = object.contains("normals");
        const bool hasUV = object.contains("uv");
        std::ostringstream mesh;
        mesh << std::setprecision(std::numeric_limits<float>::max_digits10);
        for (size_t i = 0; i < vertices; ++i) {
            const auto v = vector3(positions, 3 * i);
            mesh << "v " << v.x << ' ' << v.y << ' ' << v.z << '\n';
        }
        if (hasUV) {
            const auto &uv = object.at("uv");
            require(uv.size() == vertices, "Invalid UV count");
            for (const auto &vertex : uv)
                mesh << "vt " << vertex.at(0).get<float>() << ' ' << vertex.at(1).get<float>()
                     << '\n';
        }
        if (hasNormals) {
            const auto &normals = object.at("normals");
            require(normals.size() == vertices, "Invalid normal count");
            for (const auto &normal : normals) {
                const auto n = vector3(normal);
                mesh << "vn " << n.x << ' ' << n.y << ' ' << n.z << '\n';
            }
        }
        double area = 0;
        for (size_t i = 0; i < indices.size(); i += 3) {
            std::array<Vec3, 3> positionsOnFace;
            mesh << 'f';
            for (size_t corner = 0; corner < 3; ++corner) {
                const auto index = indices.at(i + corner).get<size_t>();
                require(index < vertices, "Invalid triangle index");
                positionsOnFace[corner] = transform.vector(vector3(positions, 3 * index));
                mesh << ' ' << index + 1;
                if (hasNormals || hasUV) {
                    mesh << '/';
                    if (hasUV)
                        mesh << index + 1;
                    if (hasNormals)
                        mesh << '/' << index + 1;
                }
            }
            mesh << '\n';
            const auto &[a, b, c] = positionsOnFace;
            area += .5f * lux::length(cross(b - a, c - a));
        }
        Path filename = meshDirectory / ("mesh-" + std::to_string(assets.size()) + ".obj");
        assets.emplace_back(outputDirectory / filename, std::move(mesh).str());
        return {filename.generic_string(), area};
    }

    void shape(Node root, const Json &object) {
        const auto kind = object.at("type").get<std::string>();
        require(
            !object.contains("instances") && !object.contains("absorption"),
            "Mitsuba export requires explicit media for absorption and does not support instances");
        const auto power = lux::readAreaLightPower(object);
        Node node;
        double area = 0;
        if (kind == "sphere") {
            node = plugin(root, "shape", "sphere");
            writeCoordinates(node, "point", "center", vector3(object.at("center")));
            const auto radius = object.at("radius").get<float>();
            require(radius > 0 && std::isfinite(radius), "Expected a positive sphere radius");
            parameter(node, "float", "radius", radius);
            area = lux::sphereSurfaceArea(radius);
        } else {
            const auto transform = lux::readMeshTransform(object);
            const bool external = object.contains("file");
            std::string filename, format = "obj";
            if (external) {
                require(!power, "Export of mesh power requires inline geometry. Use emission for "
                                "an external mesh.");
                filename = assetPath(object);
                const auto extension = Path(filename).extension();
                require(extension == ".obj" || extension == ".ply", "Expected an OBJ or PLY mesh");
                if (extension == ".ply")
                    format = "ply";
            } else {
                auto generated = inlineMesh(object, transform);
                filename = std::move(generated.first);
                area = generated.second;
            }
            node = plugin(root, "shape", format.c_str());
            parameter(node, "string", "filename", filename.c_str());
            parameter(node, "boolean", "face_normals",
                      object.value("faceNormals", !external && !object.contains("normals")));
            parameter(node, "boolean", "flip_tex_coords", external && object.value("flipV", false));
            writeTransform(node, "to_world", transform);
        }
        const auto name = object.at("material").get<std::string>();
        Node materialParent = node;
        if (object.contains("alpha") || object.contains("opacity")) {
            require(!object.contains("alpha") || !object.contains("opacity"),
                    "Mitsuba export supports one mask per shape");
            if (object.contains("alpha"))
                warnings.insert(
                    "Binary Lux alpha cutouts are exported as fractional Mitsuba masks.");
            materialParent = plugin(node, "bsdf", "mask");
            bitmap(materialParent, "opacity",
                   object.at(object.contains("alpha") ? "alpha" : "opacity"));
        }
        materialParent.append_child("ref").append_attribute("id").set_value(name.c_str());
        mediumReference(node, object, "interior");
        mediumReference(node, object, "exterior");
        const auto radiance = power ? lux::areaLightRadiance(*power, area)
                                    : lux::readSceneColor(object.value("emission", Json(0)));
        if (radiance.maxChannel() > 0)
            writeColor(plugin(node, "emitter", "area"), "radiance", radiance);
    }

    void object(Node root, const Json &object) {
        const auto kind = object.at("type").get<std::string>();
        if (kind == "mesh" || kind == "sphere") {
            shape(root, object);
        } else if (kind == "pointLight") {
            auto node = plugin(root, "emitter", "point");
            require(!object.contains("power") || !object.contains("intensity"),
                    "Point lights accept either power or intensity");
            const auto intensity = object.contains("power")
                                       ? lux::readSceneColor(object.at("power")) / (4 * lux::pi)
                                       : lux::readSceneColor(object.at("intensity"));
            writeCoordinates(node, "point", "position", vector3(object.at("position")));
            writeColor(node, "intensity", intensity);
        } else if (kind == "distantLight") {
            auto node = plugin(root, "emitter", "directional");
            writeCoordinates(node, "vector", "direction", -unit(vector3(object.at("direction"))));
            writeColor(node, "irradiance", lux::readSceneColor(object.at("intensity")));
        } else {
            throw std::runtime_error("Unsupported Lux object for Mitsuba export: " + kind);
        }
    }

  public:
    Exporter(const Path &source, const Path &destination)
        : sourceDirectory(std::filesystem::absolute(source).parent_path()),
          outputDirectory(std::filesystem::absolute(destination).parent_path()),
          meshDirectory(destination.stem().string() + ".meshes") {}

    void write(const Json &scene, std::ostream &out) {
        require(!scene.contains("environment") || !scene.at("environment").is_object(),
                "Mitsuba export requires a constant environment. Lux equal-area maps need "
                "reprojection.");
        pugi::xml_document document;
        auto root = document.append_child("scene");
        root.append_attribute("version").set_value("3.0.0");
        const auto media = scene.value("media", Json::object());
        const auto phases = scene.value("phases", Json::object());
        for (const auto &[name, definition] : media.items())
            medium(root, name, definition, phases);
        camera(root, scene);
        for (const auto &[name, bsdf] : scene.at("materials").items())
            material(root, name, bsdf);
        for (const auto &entry : scene.at("scene"))
            object(root, entry);
        const auto background = lux::readSceneColor(scene.value("environment", Json(0)));
        if (background.maxChannel() > 0)
            writeColor(plugin(root, "emitter", "constant"), "radiance", background);

        if (!assets.empty())
            std::filesystem::create_directories(outputDirectory / meshDirectory);
        for (const auto &[filename, contents] : assets) {
            std::ofstream meshFile;
            meshFile.exceptions(std::ios::failbit | std::ios::badbit);
            meshFile.open(filename);
            meshFile << contents;
            meshFile.close();
        }
        document.save(out, "    ");
        for (const auto &message : warnings)
            std::cerr << "Warning: " << message << '\n';
    }
};

} // namespace

nlohmann::json readMitsuba(const std::filesystem::path &source,
                           const std::filesystem::path &destination) {
    pugi::xml_document document;
    auto parsed = document.load_file(source.c_str());
    if (!parsed)
        throw std::runtime_error(parsed.description());
    return Importer(source, destination).read(document.child("scene"));
}

void writeMitsuba(Json scene, const std::filesystem::path &source,
                  const std::filesystem::path &destination, std::ostream &out) {
    lux::normalizeSceneList(scene);
    Exporter(source, destination).write(scene, out);
}
