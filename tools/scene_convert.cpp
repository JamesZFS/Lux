#include "math.hpp"
#include <CLI/CLI.hpp>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iomanip>
#include <iostream>
#include <nlohmann/json.hpp>
#include <sstream>
#include <string_view>
#include <vector>

using Json = nlohmann::json;
using namespace vr;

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
        Json translation;
    } state;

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

    void material() {
        auto name = quoted();
        auto params = parameters({"string type", "rgb reflectance", "rgb eta", "rgb k",
                                  "float uroughness", "float vroughness", "bool remaproughness"});
        auto type = params.at("string type");
        Json result = {{"type", type}};
        if (type == "diffuse")
            result["reflectance"] = params.at("rgb reflectance");
        else if (type == "conductor") {
            require(params.at("float uroughness") == params.at("float vroughness") &&
                        params.at("bool remaproughness") == false,
                    "Only isotropic, unremapped conductors are supported");
            result["roughness"] = params.at("float uroughness");
            result["eta"] = params.at("rgb eta");
            result["k"] = params.at("rgb k");
        } else
            throw std::runtime_error("Unsupported material " + name);
        scene["materials"][name] = result;
    }

    void shape() {
        auto type = quoted();
        auto params =
            parameters({"point3 P", "integer indices", "point2 uv", "normal N", "float radius"});
        Json object = {{"material", state.material}};
        if (!state.emission.is_null())
            object["emission"] = state.emission;
        if (type == "sphere") {
            require(params.size() == 1, "Only complete spheres are supported");
            object["center"] =
                state.translation.is_null() ? Json::array({0, 0, 0}) : state.translation;
            object["radius"] = params.at("float radius");
            scene["spheres"].push_back(object);
        } else if (type == "trianglemesh") {
            if (!state.translation.is_null())
                object["translate"] = state.translation;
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
            scene["meshes"].push_back(object);
        } else
            throw std::runtime_error("Unsupported shape " + type);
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
        for (int i = 0; i < 12; i++)
            require(matrix.at(i) == (i % 5 == 0 ? 1 : 0),
                    "Only translations supported for geometry");
        state.translation = triple(vector3(matrix, 12));
    }

  public:
    explicit PbrtReader(std::istream &input) : input(input) {}

    Json read() {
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
                material();
            else if (command == "NamedMaterial")
                state.material = quoted();
            else if (command == "Shape")
                shape();
            else if (command == "AreaLightSource") {
                require(quoted() == "diffuse", "Unsupported area emitter");
                state.emission = parameters({"rgb L"}).at("rgb L");
            } else if (command == "Camera") {
                require(quoted() == "perspective", "Expected perspective camera");
                auto camera = parameters({"float fov", "float lensradius", "float focaldistance"});
                scene["camera"]["fov"] = camera.at("float fov");
                if (camera.contains("float lensradius"))
                    scene["camera"]["radius"] = camera.at("float lensradius");
                if (camera.contains("float focaldistance"))
                    scene["camera"]["focus"] = camera.at("float focaldistance");
            } else if (command == "Film") {
                require(quoted() == "rgb", "Expected RGB film");
                auto film =
                    parameters({"integer xresolution", "integer yresolution", "string filename"});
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
                require(quoted() == "path", "Expected path integrator");
                scene["depth"] = parameters({"integer maxdepth"}).value("integer maxdepth", 5);
            } else if (command == "Sampler") {
                scene["sampler"] = quoted();
                scene["spp"] =
                    parameters({"integer pixelsamples"}).value("integer pixelsamples", 16);
            } else
                throw std::runtime_error("Unsupported PBRT directive " + command);
        }
        require(world && stack.empty() && scene.at("camera").contains("origin") &&
                    scene.contains("resolution"),
                "Incomplete PBRT scene");
        return scene;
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

void writePbrt(const Json &scene, std::ostream &out) {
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
    require(!scene.contains("environment") && !scene.contains("points"),
            "Only area lighting supported for export");
    auto rgb = [](Json c) { return arrayText(c.is_number() ? Json::array({c, c, c}) : c); };
    for (auto &[name, m] : scene.at("materials").items()) {
        out << "MakeNamedMaterial " << std::quoted(name) << " \"string type\" [" << m.at("type")
            << "] ";
        if (m.at("type") == "diffuse")
            out << "\"rgb reflectance\" " << rgb(m.value("reflectance", Json(1)));
        else if (m.at("type") == "conductor")
            out << "\"rgb eta\" " << rgb(m.at("eta")) << " \"rgb k\" " << rgb(m.at("k"))
                << " \"float uroughness\" [" << m.at("roughness") << "] \"float vroughness\" ["
                << m.at("roughness") << "] \"bool remaproughness\" [false]";
        else
            throw std::runtime_error("Unsupported material " + name);
        out << "\n";
    }
    for (auto key : {"meshes", "spheres"}) {
        if (!scene.contains(key))
            continue;
        for (auto &object : scene.at(key)) {
            require(!object.contains("scale") && !object.contains("rotateY"),
                    "Bake rotation and scale before export");
            out << "AttributeBegin\nNamedMaterial " << object.at("material") << "\n";
            if (object.contains("emission"))
                out << "AreaLightSource \"diffuse\" \"rgb L\" " << rgb(object.at("emission"))
                    << "\n";
            if (object.contains("center") || object.contains("translate")) {
                auto t = object.at(object.contains("center") ? "center" : "translate");
                out << "Transform "
                    << arrayText({1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, t.at(0), t.at(1), t.at(2), 1})
                    << "\n";
            }
            if (object.contains("radius"))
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
}

} // namespace

int main(int argc, char **argv) try {
    CLI::App app{"Convert supported PBRT v4 and JSON scenes"};
    std::string source, destination;
    app.add_option("source", source)->required()->check(CLI::ExistingFile);
    app.add_option("destination", destination)->required();
    CLI11_PARSE(app, argc, argv);
    std::ifstream input(source);
    require(bool(input), "Cannot open " + source);
    std::ostringstream converted;
    if (source.ends_with(".pbrt") && destination.ends_with(".json"))
        converted << PbrtReader(input).read().dump(2) << "\n";
    else if (source.ends_with(".json") && destination.ends_with(".pbrt"))
        writePbrt(Json::parse(input), converted);
    else
        throw std::runtime_error("Expected .pbrt to .json or .json to .pbrt");
    std::ofstream output(destination);
    output.exceptions(std::ios::badbit | std::ios::failbit);
    output << converted.str();
    output.close();
} catch (const std::exception &error) {
    std::cerr << "scene_convert: " << error.what() << "\n";
    return 1;
}
