#include "mitsuba.hpp"
#include "math.hpp"
#include <iostream>
#include <map>
#include <pugixml.hpp>
#include <sstream>

namespace {

using Json = nlohmann::json;
using Node = pugi::xml_node;

std::string type(Node node) {
    return node.attribute("type").value();
}

Node property(Node node, const char *name) {
    return node.find_child_by_attribute("name", name);
}

std::string value(Node node, const char *name) {
    return property(node, name).attribute("value").value();
}

std::vector<float> numbers(Node node, size_t count) {
    std::string text = node.attribute("value").value();
    std::replace(text.begin(), text.end(), ',', ' ');
    std::istringstream input(text);
    std::vector<float> values(count);
    for (float &v : values)
        if (!(input >> v) || !std::isfinite(v))
            throw std::runtime_error("Invalid Mitsuba value " + text);
    return values;
}

Json matrix(Node node) {
    auto transform = property(node, "to_world");
    if (!transform)
        return {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    auto rowMajor = numbers(transform.child("matrix"), 16);
    Json columns = Json::array();
    for (int col = 0; col < 4; col++)
        for (int row = 0; row < 4; row++)
            columns.push_back(rowMajor[4 * row + col]);
    return columns;
}

class Importer {
    std::filesystem::path root, output;
    std::map<std::string, std::string> defaults;
    std::map<std::string, Json> masks;
    Json scene = {{"meshes", Json::array()}, {"materials", Json::object()}};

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

    void camera(Node sensor) {
        if (type(sensor) != "perspective")
            throw std::runtime_error("Expected a perspective sensor");
        auto film = sensor.child("film");
        int width = integer(film, "width", 768), height = integer(film, "height", 576);
        scene["resolution"] = {width, height};
        scene["filter"] = type(film.child("rfilter")) == "tent" ? "triangle" : "box";
        scene["spp"] = integer(sensor.child("sampler"), "sample_count", 16);
        auto m = matrix(sensor);
        auto axis = [&](int i) -> vr::Vec3 { return {m.at(i), m.at(i + 1), m.at(i + 2)}; };
        auto origin = axis(12), target = origin + axis(8);
        float fov = std::stof(value(sensor, "fov"));
        auto fovAxis = value(sensor, "fov_axis");
        if (fovAxis.empty())
            fovAxis = "x";
        if (fovAxis != "x" && fovAxis != "y")
            throw std::runtime_error("Expected x or y FOV");
        float ratio = float(std::min(width, height)) / (fovAxis == "x" ? width : height);
        fov = 360 / vr::pi * std::atan(ratio * std::tan(fov * vr::pi / 360));
        scene["camera"] = {{"origin", {origin.x, origin.y, origin.z}},
                           {"target", {target.x, target.y, target.z}},
                           {"up", {m[4], m[5], m[6]}},
                           {"flipX", vr::dot(vr::cross(axis(4), axis(8)), axis(0)) > 0},
                           {"fov", fov}};
    }

    void material(Node node) {
        std::string name;
        Json result;
        while (node) {
            if (node.attribute("id"))
                name = node.attribute("id").value();
            auto kind = type(node);
            if (kind == "mask")
                masks[name] = {{"file", file(property(node, "opacity"))}, {"linear", true}};
            else if (kind != "twosided" && kind != "bumpmap")
                break;
            node = node.child("bsdf");
        }
        auto kind = type(node);
        if (name.empty())
            throw std::runtime_error("Expected named Mitsuba BSDF");
        float alpha = property(node, "alpha").attribute("value").as_float(.01f);
        if (kind == "diffuse" || kind == "plastic" || kind == "roughplastic") {
            bool coated = kind != "diffuse";
            result["type"] = coated ? "coateddiffuse" : "diffuse";
            if (coated)
                result["roughness"] = alpha;
            auto color = property(node, coated ? "diffuse_reflectance" : "reflectance");
            if (!color)
                result["reflectance"] = .5;
            else if (type(color) == "bitmap")
                result["texture"] = {{"file", file(color)}};
            else
                result["reflectance"] = numbers(color, 3);
        } else if (kind == "conductor" || kind == "roughconductor") {
            if (value(node, "material") == "none")
                result["type"] = "mirror";
            else
                result = {{"type", "conductor"},
                          {"roughness", std::max(.001f, alpha)},
                          {"eta", numbers(property(node, "eta"), 3)},
                          {"k", numbers(property(node, "k"), 3)}};
        } else if (kind == "thindielectric" || kind == "dielectric") {
            result = {{"type", "dielectric"},
                      {"eta", property(node, "int_ior").attribute("value").as_float(1.5f) /
                                  property(node, "ext_ior").attribute("value").as_float(1)}};
        } else
            throw std::runtime_error("Unsupported Mitsuba BSDF " + kind);
        scene["materials"][name] = result;
    }

    void shape(Node node) {
        std::string name = node.child("ref").attribute("id").value();
        if (!scene["materials"].contains(name))
            throw std::runtime_error("Unknown material " + name);
        Json mesh = {{"material", name}, {"matrix", matrix(node)}};
        if (masks.contains(name))
            mesh["alpha"] = masks.at(name);
        if (type(node) == "rectangle") {
            mesh["positions"] = {-1, -1, 0, 1, -1, 0, 1, 1, 0, -1, 1, 0};
            mesh["indices"] = {0, 1, 2, 0, 2, 3};
            mesh["uv"] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
        } else if (type(node) == "obj" || type(node) == "ply") {
            mesh["file"] = file(node);
            mesh["faceNormals"] = property(node, "face_normals").attribute("value").as_bool();
        } else
            throw std::runtime_error("Unsupported Mitsuba shape " + type(node));
        if (auto emitter = node.child("emitter")) {
            if (type(emitter) != "area")
                throw std::runtime_error("Expected area light");
            mesh["emission"] = numbers(property(emitter, "radiance"), 3);
        }
        scene["meshes"].push_back(mesh);
    }

  public:
    Importer(std::filesystem::path source, std::filesystem::path destination)
        : root(std::filesystem::absolute(source).parent_path()),
          output(std::filesystem::absolute(destination).parent_path()) {}

    Json read(Node document) {
        for (Node node : document.children()) {
            std::string tag = node.name();
            if (tag == "default")
                defaults[node.attribute("name").value()] = node.attribute("value").value();
            else if (tag == "sensor")
                camera(node);
            else if (tag == "integrator")
                scene["depth"] = integer(node, "max_depth", 8);
            else if (tag == "bsdf")
                material(node);
            else if (tag == "shape")
                shape(node);
            else
                throw std::runtime_error("Unsupported Mitsuba element " + tag);
        }
        if (!scene.contains("camera") || scene["meshes"].empty())
            throw std::runtime_error("Incomplete Mitsuba scene");
        std::cerr << "Mitsuba subset: approximate coatings, metal and thin glass, binary masks, no "
                     "bump maps or specular tint.\\n";
        return std::move(scene);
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
