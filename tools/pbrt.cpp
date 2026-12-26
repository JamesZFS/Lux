#include "pbrt.hpp"
#include "math.hpp"
#include "scene_format.hpp"
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iomanip>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <string_view>
#include <vector>

using Json = nlohmann::json;
using namespace lux;

namespace {

void require(bool valid, const std::string &message) {
    if (!valid)
        throw std::runtime_error(message);
}

Json triple(Vec3 value) {
    return {value.x, value.y, value.z};
}

Vec3 vector3(const Json &values, size_t first = 0) {
    return {values.at(first), values.at(first + 1), values.at(first + 2)};
}

Json grouped(const Json &flat, int stride) {
    require(flat.size() % stride == 0, "Incomplete vertex attribute");
    Json result = Json::array();
    for (size_t i = 0; i < flat.size(); i += stride) {
        Json value = Json::array();
        for (int j = 0; j < stride; j++)
            value.push_back(flat.at(i + j));
        result.push_back(value);
    }
    return result;
}

// PBRT serializes the world-to-camera transform column by column.
// Its orthogonal rows are the camera axes, including any reflection.
Json cameraFromMatrix(const Json &matrix) {
    auto axis = [&](int row) -> Vec3 {
        return {matrix.at(row), matrix.at(row + 4), matrix.at(row + 8)};
    };
    Vec3 right = axis(0), up = axis(1), forward = axis(2);
    require(std::abs(length(right) - 1) < 1e-5 && std::abs(length(up) - 1) < 1e-5 &&
                std::abs(length(forward) - 1) < 1e-5 &&
                std::abs(dot(right, up)) + std::abs(dot(up, forward)) +
                        std::abs(dot(forward, right)) <
                    1e-5,
            "Expected orthogonal camera transform");
    Vec3 translation = vector3(matrix, 12);
    Vec3 origin = -(right * translation.x + up * translation.y + forward * translation.z);
    return {{"origin", triple(origin)},
            {"target", triple(origin + forward)},
            {"up", triple(up)},
            {"flipX", dot(cross(up, forward), right) < 0}};
}

class PbrtReader {
    std::istream &input;

    struct State {
        std::string material;
        Json emission;
        Json matrix;
        float rotation = 0;
    } state;

    std::filesystem::path root, destination;
    std::string objectName;
    std::map<std::string, std::vector<size_t>> prototypes;
    std::map<std::string, Json> textures;
    std::set<std::string> warnings;
    std::vector<State> stack;
    Json scene = {{"meshes", Json::array()}, {"materials", Json::object()}, {"filter", "box"}};
    bool world = false;

    int peek() {
        input >> std::ws;
        while (input.peek() == '#') {
            input.ignore(std::numeric_limits<std::streamsize>::max(), '\n');
            input >> std::ws;
        }
        return input.peek();
    }

    std::string quoted() {
        std::string value;
        require(peek() == '"' && bool(input >> std::quoted(value)), "Expected quoted string");
        return value;
    }

    Json values() {
        bool array = peek() == '[';
        if (array)
            input.get();
        Json list = Json::array();
        do {
            int token = peek();
            if (token == '"')
                list.push_back(quoted());
            else if (token == 'f' || token == 't') {
                bool flag;
                require(bool(input >> std::boolalpha >> flag), "Invalid boolean");
                list.push_back(flag);
            } else {
                double number;
                require(bool(input >> number) && std::isfinite(number), "Expected numeric value");
                list.push_back(number);
            }
        } while (array && peek() != ']');
        if (array)
            input.get();
        return list;
    }

    Json parameters(std::initializer_list<std::string_view> supported) {
        Json params = Json::object();
        while (peek() == '"') {
            auto key = quoted();
            require(std::find(supported.begin(), supported.end(), key) != supported.end(),
                    "Unsupported PBRT parameter " + key);
            require(!params.contains(key), "Duplicate PBRT parameter " + key);
            auto list = values();
            params[key] = list.size() == 1 ? list.at(0) : list;
        }
        return params;
    }

    std::string asset(const std::string &name) const {
        return (root / name).lexically_normal().lexically_relative(destination).generic_string();
    }

    void texture() {
        auto name = quoted();
        auto channel = quoted();
        require(channel == "float" || channel == "spectrum", "Unsupported texture channel");
        auto kind = quoted();
        if (kind == "scale") {
            auto params = parameters({"float scale", "texture tex"});
            auto map = textures.at(params.at("texture tex").get<std::string>());
            map["scale"] = params.at("float scale");
            textures[name] = map;
            return;
        }
        require(kind == "imagemap", "Unsupported texture " + kind);
        auto params = parameters({"float uscale", "float vscale", "float udelta", "float vdelta",
                                  "float maxanisotropy", "string mapping", "string wrap",
                                  "string filename", "string filter"});
        require(params.value("string wrap", "repeat") == "repeat" &&
                    params.value("string mapping", "uv") == "uv",
                "Expected repeating UV map");
        textures[name] = {
            {"file", asset(params.at("string filename"))},
            {"linear", false},
            {"uvScale", {params.value("float uscale", 1.f), params.value("float vscale", 1.f)}},
            {"uvOffset", {params.value("float udelta", 0.f), params.value("float vdelta", 0.f)}}};
        warnings.insert("Image maps use bilinear filtering");
    }

    void material(bool named) {
        auto label = quoted();
        auto name = named ? label : "__inline" + std::to_string(scene["materials"].size());
        auto params =
            parameters({"string type", "rgb reflectance", "rgb eta", "rgb k", "float uroughness",
                        "float vroughness", "bool remaproughness", "float eta", "float roughness",
                        "texture reflectance", "texture roughness", "texture displacement",
                        "texture transmittance", "rgb transmittance", "spectrum eta", "spectrum k",
                        "float scale"});
        auto type = named ? params.at("string type").get<std::string>() : label;
        Json result = {{"type", type}};
        if (params.contains("texture displacement"))
            warnings.insert("Displacement maps omitted");
        if (params.contains("texture roughness"))
            warnings.insert("Textured roughness replaced by constant");
        float roughness = params.value("float uroughness", params.value("float roughness", 0.f));
        require(params.value("float vroughness", roughness) == roughness,
                "Anisotropic material " + name);
        if (params.value("bool remaproughness", true))
            roughness = std::sqrt(roughness);
        if (type == "diffuse" || type == "coateddiffuse" || type == "diffusetransmission") {
            if (type == "coateddiffuse") {
                warnings.insert("Coated diffuse uses a single glossy layer approximation");
                result["roughness"] = std::max(.01f, roughness);
            }
            result["reflectance"] = params.value(
                "rgb reflectance", Json(params.contains("texture reflectance")
                                            ? 1.f
                                            : (type == "diffusetransmission" ? .25f : .5f)));
            if (params.contains("texture reflectance"))
                result["texture"] =
                    textures.at(params.at("texture reflectance").get<std::string>());
            if (type == "diffusetransmission") {
                result["transmittance"] =
                    params.value("rgb transmittance",
                                 Json(params.contains("texture transmittance") ? 1.f : .25f));
                if (params.contains("texture transmittance"))
                    result["transmissionTexture"] =
                        textures.at(params.at("texture transmittance").get<std::string>());
                result["scale"] = params.value("float scale", 1.f);
            }
        } else if (type == "dielectric") {
            result["eta"] = params.value("float eta", 1.5f);
            if (roughness > 0)
                warnings.insert("Dielectric uses smooth interfaces");
        } else if (type == "conductor") {
            if (params.contains("spectrum eta")) {
                require(params.at("spectrum eta") == "metal-Ag-eta" &&
                            params.at("spectrum k") == "metal-Ag-k",
                        "Unknown metal");
                warnings.insert("Silver uses approximate RGB optical constants");
                result["eta"] = {.15, .14, .13};
                result["k"] = {4.83, 3.12, 2.14};
            } else {
                result["eta"] = params.at("rgb eta");
                result["k"] = params.at("rgb k");
            }
            result["roughness"] = std::max(.001f, roughness);
            if (roughness < .001f)
                warnings.insert("Smooth metal roughness clamped to 0.001");
        } else
            throw std::runtime_error("Unsupported material " + type);
        scene["materials"][name] = result;
        if (!named)
            state.material = name;
    }

    void shape() {
        auto type = quoted();
        auto params = parameters({"point3 P", "integer indices", "point2 uv", "normal N",
                                  "float radius", "string filename", "texture alpha"});
        Json object = {{"material", state.material}};
        if (!state.emission.is_null())
            object["emission"] = state.emission;
        if (type == "sphere") {
            require(params.size() == 1 && objectName.empty(),
                    "Only complete non-instanced spheres are supported");
            if (!state.matrix.is_null())
                for (int i = 0; i < 12; i++)
                    require(state.matrix.at(i) == (i % 5 == 0 ? 1 : 0),
                            "Only translated spheres supported");
            object["center"] =
                state.matrix.is_null() ? Json::array({0, 0, 0}) : triple(vector3(state.matrix, 12));
            object["radius"] = params.at("float radius");
            scene["spheres"].push_back(object);
        } else {
            if (!state.matrix.is_null())
                object["matrix"] = state.matrix;
            if (params.contains("texture alpha")) {
                warnings.insert("Alpha uses a binary threshold at 0.5");
                object["alpha"] = textures.at(params.at("texture alpha").get<std::string>());
            }
            if (!objectName.empty()) {
                prototypes[objectName].push_back(scene["meshes"].size());
                object["instances"] = Json::array();
            }
            if (type == "plymesh")
                object["file"] = asset(params.at("string filename"));
            else if (type == "disk") {
                constexpr int segments = 64;
                float radius = params.value("float radius", 1.f);
                object["positions"] = {0, 0, 0};
                for (int i = 0; i < segments; ++i) {
                    float angle = 2 * pi * i / segments;
                    for (float coordinate :
                         {radius * std::cos(angle), radius * std::sin(angle), 0.f})
                        object["positions"].push_back(coordinate);
                    for (int index : {0, i + 1, (i + 1) % segments + 1})
                        object["indices"].push_back(index);
                }
            } else {
                require(type == "trianglemesh", "Unsupported shape " + type);
                object["positions"] = params.at("point3 P");
                for (auto &index : params.at("integer indices")) {
                    double value = index;
                    require(value >= 0 && value <= std::numeric_limits<unsigned>::max() &&
                                std::floor(value) == value,
                            "Invalid index");
                    object["indices"].push_back(unsigned(value));
                }
                if (params.contains("normal N"))
                    object["normals"] = grouped(params.at("normal N"), 3);
                if (params.contains("point2 uv"))
                    object["uv"] = grouped(params.at("point2 uv"), 2);
                // PBRT orients sampled emitter normals toward vertex normals.
                // Keep constant-facing triangles consistent with Lux's winding-based emission.
                if (object.contains("emission") && object.contains("normals")) {
                    auto &indices = object.at("indices");
                    const auto &positions = object.at("positions");
                    const auto &normals = object.at("normals");
                    for (size_t offset = 0; offset + 2 < indices.size(); offset += 3) {
                        auto a = indices.at(offset).get<size_t>();
                        auto b = indices.at(offset + 1).get<size_t>();
                        auto c = indices.at(offset + 2).get<size_t>();
                        auto origin = vector3(positions, 3 * a);
                        auto geometric = cross(vector3(positions, 3 * b) - origin,
                                               vector3(positions, 3 * c) - origin);
                        if (dot(geometric, vector3(normals.at(a))) < 0 &&
                            dot(geometric, vector3(normals.at(b))) < 0 &&
                            dot(geometric, vector3(normals.at(c))) < 0)
                            std::swap(indices.at(offset + 1), indices.at(offset + 2));
                    }
                }
            }
            scene["meshes"].push_back(std::move(object));
        }
    }

    void transform() {
        auto matrix = values();
        require(matrix.size() == 16 && matrix[3] == 0 && matrix[7] == 0 && matrix[11] == 0 &&
                    matrix[15] == 1,
                "Expected affine transform");
        if (!world) {
            scene["camera"] = cameraFromMatrix(matrix);
            return;
        }
        state.matrix = matrix;
    }

    Vec3 readVector() {
        Vec3 value;
        require(bool(input >> value.x >> value.y >> value.z), "Expected three coordinates");
        return value;
    }

    void directives(int depth) {
        require(depth < 32, "PBRT include nesting too deep");
        while (peek() != EOF) {
            std::string command;
            require(bool(input >> command), "Invalid directive");
            if (command == "WorldBegin")
                world = true;
            else if (command == "AttributeBegin")
                stack.push_back(state);
            else if (command == "AttributeEnd") {
                require(!stack.empty(), "Unbalanced AttributeEnd");
                state = stack.back();
                stack.pop_back();
            } else if (command == "Transform")
                transform();
            else if (command == "MakeNamedMaterial")
                material(true);
            else if (command == "Material")
                material(false);
            else if (command == "Texture")
                texture();
            else if (command == "Include") {
                auto file = root / quoted();
                std::ifstream included(file);
                require(bool(included), "Cannot read " + file.string());
                auto *previous = input.rdbuf(included.rdbuf());
                try {
                    directives(depth + 1);
                } catch (const std::exception &e) {
                    input.rdbuf(previous);
                    throw std::runtime_error(file.string() + ": " + e.what());
                }
                input.rdbuf(previous);
            } else if (command == "ObjectBegin") {
                require(objectName.empty(), "Nested objects unsupported");
                objectName = quoted();
                prototypes[objectName].clear();
                stack.push_back(state);
            } else if (command == "ObjectEnd") {
                require(!objectName.empty() && !stack.empty(), "Missing ObjectBegin");
                objectName.clear();
                state = stack.back();
                stack.pop_back();
            } else if (command == "ObjectInstance") {
                auto name = quoted();
                require(objectName.empty(), "Nested instances unsupported");
                auto placement = state.matrix.is_null()
                                     ? Json::array({1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1})
                                     : state.matrix;
                for (auto index : prototypes.at(name))
                    scene["meshes"][index]["instances"].push_back(placement);
            } else if (command == "Scale") {
                auto scale = readVector();
                require(!world && scale.x == -1 && scale.y == 1 && scale.z == 1,
                        "Unsupported Scale");
                scene["camera"]["flipX"] = true;
            } else if (command == "LookAt") {
                for (auto key : {"origin", "target", "up"})
                    scene["camera"][key] = triple(readVector());
            } else if (command == "Rotate") {
                require(bool(input >> state.rotation), "Missing angle");
                Vec3 axis = readVector();
                require(axis.x == 0 && axis.y == 0 && axis.z == 1, "Only Z rotation supported");
            } else if (command == "LightSource") {
                auto kind = quoted();
                if (kind == "distant") {
                    auto params = parameters({"rgb L", "point3 from", "point3 to"});
                    require(state.matrix.is_null(), "Transformed distant light unsupported");
                    auto from = vector3(params.at("point3 from")),
                         to = vector3(params.at("point3 to"));
                    scene["distantLights"].push_back(
                        {{"direction", triple(from - to)}, {"intensity", params.at("rgb L")}});
                } else {
                    require(kind == "infinite", "Unsupported light " + kind);
                    auto params = parameters({"float scale", "string filename"});
                    scene["environment"] = {{"file", asset(params.at("string filename"))},
                                            {"scale", params.value("float scale", 1.f)},
                                            {"rotateZ", state.rotation}};
                }
            } else if (command == "NamedMaterial")
                state.material = quoted();
            else if (command == "Shape")
                shape();
            else if (command == "AreaLightSource") {
                require(quoted() == "diffuse", "Unsupported area emitter");
                auto params = parameters({"rgb L", "float scale"});
                state.emission = params.at("rgb L");
                for (auto &c : state.emission)
                    c = c.get<double>() * params.value("float scale", 1.);
            } else if (command == "Camera") {
                require(quoted() == "perspective", "Expected perspective camera");
                auto camera = parameters({"float fov", "float lensradius", "float focaldistance",
                                          "float shutteropen", "float shutterclose"});
                scene["camera"]["fov"] = camera.at("float fov");
                if (camera.contains("float lensradius"))
                    scene["camera"]["radius"] = camera.at("float lensradius");
                if (camera.contains("float focaldistance"))
                    scene["camera"]["focus"] = camera.at("float focaldistance");
            } else if (command == "Film") {
                require(quoted() == "rgb", "Expected RGB film");
                auto film = parameters({"integer xresolution", "integer yresolution",
                                        "string filename", "float cropwindow"});
                if (film.contains("float cropwindow"))
                    warnings.insert("Rendering full film instead of crop");
                scene["resolution"] = {film.at("integer xresolution").get<int>(),
                                       film.at("integer yresolution").get<int>()};
                std::filesystem::path file = film.value("string filename", "render.exr");
                scene["output"] = file.replace_extension(".exr").string();
            } else if (command == "PixelFilter") {
                auto filter = quoted();
                require(filter == "triangle" || filter == "box", "Unsupported filter");
                scene["filter"] = filter;
                auto radii = parameters({"float xradius", "float yradius"});
                float expected = filter == "triangle" ? 1.f : .5f;
                require(radii.value("float xradius", expected) == expected &&
                            radii.value("float yradius", expected) == expected,
                        "Unsupported filter radius");
            } else if (command == "Integrator") {
                auto kind = quoted();
                require(kind == "path" || kind == "volpath", "Unsupported integrator");
                scene["depth"] = parameters({"integer maxdepth"}).value("integer maxdepth", 5);
            } else if (command == "Sampler") {
                scene["sampler"] = quoted();
                scene["spp"] =
                    parameters({"integer pixelsamples"}).value("integer pixelsamples", 16);
            } else
                throw std::runtime_error("Unsupported PBRT directive " + command);
        }
    }

  public:
    PbrtReader(std::istream &input, const std::string &source, const std::string &output)
        : input(input), root(std::filesystem::absolute(source).parent_path()),
          destination(std::filesystem::absolute(output).parent_path()) {}

    Json read() {
        directives(0);
        for (auto &warning : warnings)
            std::cerr << "Warning: " << warning << "\n";
        require(world && stack.empty() && scene.at("camera").contains("origin") &&
                    scene.contains("resolution"),
                "Incomplete PBRT scene");
        return std::move(scene);
    }
};

std::string arrayText(const Json &data) {
    std::ostringstream result;
    result << "[ ";
    for (auto &value : data) {
        if (value.is_array()) {
            for (auto &component : value)
                result << component << " ";
        } else
            result << value << " ";
    }
    return result.str() + "]";
}

void bakeInlineMeshTransform(Json &object) {
    if (!object.contains("translate") && !object.contains("scale") && !object.contains("rotateY") &&
        !object.contains("matrix"))
        return;

    const auto transform = readMeshTransform(object);
    auto &positions = object.at("positions");
    require(positions.size() % 3 == 0, "Expected xyz position triples");
    for (size_t i = 0; i < positions.size(); i += 3) {
        const auto p = transform.point(Point{} + vector3(positions, i));
        positions[i] = p.x;
        positions[i + 1] = p.y;
        positions[i + 2] = p.z;
    }

    if (object.contains("normals")) {
        // A reflection flips the baked triangle winding. Keep shading normals on
        // the same side as Lux's world-space geometric normals.
        const float orientation = dot(transform.x, cross(transform.y, transform.z)) < 0 ? -1 : 1;
        for (auto &normal : object.at("normals"))
            normal = triple(transform.normal(vector3(normal)) * orientation);
    }
}

double inlineMeshArea(const Json &object) {
    const auto &positions = object.at("positions");
    const auto &indices = object.at("indices");
    require(indices.size() % 3 == 0, "Expected triangle triples");
    double area = 0;
    for (size_t i = 0; i < indices.size(); i += 3) {
        const auto corner = vector3(positions, 3 * indices.at(i).get<size_t>());
        const auto b = vector3(positions, 3 * indices.at(i + 1).get<size_t>());
        const auto c = vector3(positions, 3 * indices.at(i + 2).get<size_t>());
        area += .5f * length(cross(b - corner, c - corner));
    }
    return area;
}

} // namespace

Json readPbrt(std::istream &input, const std::string &source, const std::string &destination) {
    return PbrtReader(input, source, destination).read();
}

void writePbrt(Json scene, std::ostream &out) {
    normalizeSceneList(scene);
    const auto &camera = scene.at("camera");
    Vec3 origin = vector3(camera.at("origin"));
    Vec3 forward = unit(vector3(camera.at("target")) - origin);
    Vec3 right = unit(cross(vector3(camera.at("up")), forward)), up = cross(forward, right);
    if (camera.value("flipX", false))
        right = -right;
    out << std::setprecision(9) << "Integrator \"path\" \"integer maxdepth\" ["
        << scene.value("depth", 8) << "]\n";
    out << "Transform "
        << arrayText({right.x, up.x, forward.x, 0, right.y, up.y, forward.y, 0, right.z, up.z,
                      forward.z, 0, -dot(right, origin), -dot(up, origin), -dot(forward, origin),
                      1})
        << "\n";
    out << "Sampler " << std::quoted(scene.value("sampler", "independent"))
        << " \"integer pixelsamples\" [" << scene.value("spp", 64) << "]\n";
    auto filter = scene.value("filter", "box");
    out << "PixelFilter " << std::quoted(filter);
    if (filter == "triangle")
        out << " \"float xradius\" [1] \"float yradius\" [1]";
    auto resolution = scene.at("resolution");
    out << "\nFilm \"rgb\" \"string filename\" ["
        << std::quoted(scene.value("output", "render.exr")) << "] \"integer xresolution\" ["
        << resolution.at(0) << "] \"integer yresolution\" [" << resolution.at(1) << "]\n";
    out << "Camera \"perspective\" \"float fov\" [" << camera.at("fov")
        << "] \"float lensradius\" [" << camera.value("radius", 0.f)
        << "] \"float focaldistance\" [" << camera.value("focus", 1.f) << "]\nWorldBegin\n";
    require(!scene.contains("environment"), "Only area lighting supported for export");
    auto rgb = [](Json c) { return arrayText(c.is_number() ? Json::array({c, c, c}) : c); };
    for (auto &[name, m] : scene.at("materials").items()) {
        require(!m.contains("texture"), "Textured material export unsupported");
        out << "MakeNamedMaterial " << std::quoted(name) << " \"string type\" ["
            << (m.at("type") == "mirror" ? Json("conductor") : m.at("type")) << "] ";
        if (m.at("type") == "diffuse")
            out << "\"rgb reflectance\" " << rgb(m.value("reflectance", Json(1)));
        else if (m.at("type") == "mirror")
            out << "\"rgb reflectance\" " << rgb(m.value("reflectance", Json(1)))
                << " \"float roughness\" [0]";
        else if (m.at("type") == "dielectric")
            out << "\"float eta\" [" << m.value("eta", 1.5f) << "]";
        else if (m.at("type") == "conductor") {
            if (m.value("smithMasking", "correlated") == "separable")
                std::cerr << "Warning: PBRT export uses correlated Smith masking for " << name
                          << "\n";
            out << "\"rgb eta\" " << rgb(m.at("eta")) << " \"rgb k\" " << rgb(m.at("k"))
                << " \"float uroughness\" [" << m.at("roughness") << "] \"float vroughness\" ["
                << m.at("roughness") << "] \"bool remaproughness\" [false]";
        } else
            throw std::runtime_error("Unsupported material " + name);
        out << "\n";
    }
    for (auto &object : scene.at("scene")) {
        const auto &type = object.at("type").get_ref<const std::string &>();
        require(type == "mesh" || type == "sphere",
                "Unsupported scene object type for PBRT export: " + type);
        require(!object.contains("file") && !object.contains("instances") &&
                    !object.contains("alpha"),
                "PBRT export requires inline geometry without instances or alpha masks");
        if (type == "mesh")
            bakeInlineMeshTransform(object);
        out << "AttributeBegin\nNamedMaterial " << object.at("material") << "\n";
        if (auto power = readAreaLightPower(object)) {
            const double area =
                type == "sphere" ? sphereSurfaceArea(object.at("radius")) : inlineMeshArea(object);
            auto [r, g, b] = areaLightRadiance(*power, area);
            out << "AreaLightSource \"diffuse\" \"rgb L\" " << rgb({r, g, b}) << "\n";
        } else if (object.contains("emission")) {
            out << "AreaLightSource \"diffuse\" \"rgb L\" " << rgb(object.at("emission")) << "\n";
        }
        if (type == "sphere") {
            const auto &t = object.at("center");
            out << "Transform "
                << arrayText({1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, t.at(0), t.at(1), t.at(2), 1})
                << "\n";
        }
        if (type == "sphere")
            out << "Shape \"sphere\" \"float radius\" [" << object.at("radius") << "]";
        else {
            out << "Shape \"trianglemesh\" \"point3 P\" " << arrayText(object.at("positions"))
                << " \"integer indices\" " << arrayText(object.at("indices"));
            if (object.contains("normals"))
                out << " \"normal N\" " << arrayText(object.at("normals"));
            if (object.contains("uv"))
                out << " \"point2 uv\" " << arrayText(object.at("uv"));
        }
        out << "\nAttributeEnd\n";
    }
}
