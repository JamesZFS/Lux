#include "scene.hpp"
#include <array>
#include <embree4/rtcore.h>
#include <filesystem>
#include <fstream>
#include <map>
#include <miniply.h>
#include <nlohmann/json.hpp>
#include <tiny_obj_loader.h>
using Json = nlohmann::json;

namespace vr {

static Transform affine(const Json &matrix) {
    if (matrix.size() != 16 || matrix.at(3) != 0 || matrix.at(7) != 0 || matrix.at(11) != 0 ||
        matrix.at(15) != 1)
        throw std::invalid_argument("Expected column-major affine matrix");
    auto column = [&](int i) -> Vec3 { return {matrix.at(i), matrix.at(i + 1), matrix.at(i + 2)}; };
    Transform result{column(0), column(4), column(8), column(12)};
    if (dot(result.x, cross(result.y, result.z)) == 0)
        throw std::invalid_argument("Singular transform");
    return result;
}

static Vec2 interpolateUV(const Mesh &mesh, unsigned triangle, float u, float v) {
    if (mesh.uv.empty())
        return {u, v};
    auto [i, j, k] = mesh.triangles[triangle];
    const auto &a = mesh.uv;
    float w = 1 - u - v;
    return {w * a[i].x + u * a[j].x + v * a[k].x, w * a[i].y + u * a[j].y + v * a[k].y};
}

// Identical binary cutouts for visibility and closest-hit queries.
static void filterAlpha(const RTCFilterFunctionNArguments *args) {
    const auto &mesh = *static_cast<const Mesh *>(args->geometryUserPtr);
    for (unsigned i = 0; i < args->N; ++i) {
        if (!args->valid[i])
            continue;
        Vec2 uv = interpolateUV(mesh, RTCHitN_primID(args->hit, args->N, i),
                                RTCHitN_u(args->hit, args->N, i), RTCHitN_v(args->hit, args->N, i));
        if (mesh.alpha.lookup(uv).r < .5f)
            args->valid[i] = 0;
    }
}

struct Scene::Backend {
    unsigned firstInstance = 0;
    std::vector<Transform> transforms;
    std::vector<unsigned> instanceMeshes;
    RTCDevice device = rtcNewDevice(nullptr);
    RTCScene scene = device ? rtcNewScene(device) : nullptr;

    ~Backend() {
        if (scene)
            rtcReleaseScene(scene);
        if (device)
            rtcReleaseDevice(device);
    }

    void add(const Mesh &mesh, unsigned id, const Json *placements = nullptr) {
        if (mesh.radius > 0) {
            auto geometry = rtcNewGeometry(device, RTC_GEOMETRY_TYPE_SPHERE_POINT);
            if (!geometry)
                throw std::runtime_error("Cannot create sphere");
            auto vertex = static_cast<float *>(rtcSetNewGeometryBuffer(
                geometry, RTC_BUFFER_TYPE_VERTEX, 0, RTC_FORMAT_FLOAT4, 4 * sizeof(float), 1));
            if (!vertex) {
                rtcReleaseGeometry(geometry);
                throw std::bad_alloc();
            }
            vertex[0] = mesh.center.x;
            vertex[1] = mesh.center.y;
            vertex[2] = mesh.center.z;
            vertex[3] = mesh.radius;
            rtcCommitGeometry(geometry);
            rtcAttachGeometryByID(scene, geometry, id);
            rtcReleaseGeometry(geometry);
            return;
        }

        auto g = rtcNewGeometry(device, RTC_GEOMETRY_TYPE_TRIANGLE);
        if (!g)
            throw std::runtime_error("Cannot create geometry");
        auto vertices = static_cast<Point *>(rtcSetNewGeometryBuffer(
            g, RTC_BUFFER_TYPE_VERTEX, 0, RTC_FORMAT_FLOAT3, sizeof(Point), mesh.positions.size()));
        auto indices = static_cast<Triangle *>(
            rtcSetNewGeometryBuffer(g, RTC_BUFFER_TYPE_INDEX, 0, RTC_FORMAT_UINT3, sizeof(Triangle),
                                    mesh.triangles.size()));
        if (!vertices || !indices) {
            rtcReleaseGeometry(g);
            throw std::bad_alloc();
        }
        std::copy(mesh.positions.begin(), mesh.positions.end(), vertices);
        std::copy(mesh.triangles.begin(), mesh.triangles.end(), indices);
        if (mesh.alpha.image) {
            rtcSetGeometryUserData(g, const_cast<Mesh *>(&mesh));
            rtcSetGeometryIntersectFilterFunction(g, filterAlpha);
            rtcSetGeometryOccludedFilterFunction(g, filterAlpha);
        }
        rtcCommitGeometry(g);
        if (!placements) {
            rtcAttachGeometryByID(scene, g, id);
            rtcReleaseGeometry(g);
            return;
        }
        auto child = rtcNewScene(device);
        if (!child) {
            rtcReleaseGeometry(g);
            throw std::runtime_error("Cannot create instance scene");
        }
        // Keep the child alive until the instances have retained it.
        std::unique_ptr<RTCSceneTy, decltype(&rtcReleaseScene)> owner(child, rtcReleaseScene);
        rtcAttachGeometryByID(child, g, 0);
        rtcReleaseGeometry(g);
        rtcCommitScene(child);
        for (const auto &matrix : *placements) {
            auto transform = affine(matrix);
            auto instance = rtcNewGeometry(device, RTC_GEOMETRY_TYPE_INSTANCE);
            if (!instance)
                throw std::runtime_error("Cannot create instance");
            rtcSetGeometryInstancedScene(instance, child);
            static_assert(sizeof(Transform) == 12 * sizeof(float));
            rtcSetGeometryTransform(instance, 0, RTC_FORMAT_FLOAT3X4_COLUMN_MAJOR, &transform);
            rtcCommitGeometry(instance);
            rtcAttachGeometryByID(scene, instance, firstInstance + transforms.size());
            rtcReleaseGeometry(instance);
            transforms.push_back(transform);
            instanceMeshes.push_back(id);
        }
    }
};

Scene::~Scene() = default;

static Point point(const Json &a) {
    return {a.at(0), a.at(1), a.at(2)};
}

static Vec3 vec(const Json &a) {
    return point(a) - Point{};
}

// A number remains a convenient shorthand for a neutral RGB triple.
static RGB color(const Json &value) {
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

// OBJ indexes position, texture and normal independently. Split at seams.
static void loadObj(Mesh &mesh, const std::string &filename) {
    tinyobj::ObjReader reader;
    if (!reader.ParseFromFile(filename))
        throw std::runtime_error(filename + ": " + reader.Error());
    const auto &data = reader.GetAttrib();
    std::map<std::array<int, 3>, unsigned> vertices;
    auto vertex = [&](tinyobj::index_t index) {
        auto [p, t, n] = std::array{index.vertex_index, index.texcoord_index, index.normal_index};
        auto [entry, added] = vertices.try_emplace({p, t, n}, mesh.positions.size());
        if (added) {
            const auto &v = data.vertices;
            const auto &normal = data.normals;
            const auto &uv = data.texcoords;
            mesh.positions.push_back({v.at(3 * p), v.at(3 * p + 1), v.at(3 * p + 2)});
            if (n >= 0)
                mesh.normals.push_back(
                    {normal.at(3 * n), normal.at(3 * n + 1), normal.at(3 * n + 2)});
            if (t >= 0)
                mesh.uv.push_back({uv.at(2 * t), uv.at(2 * t + 1)});
        }
        return entry->second;
    };
    for (const auto &shape : reader.GetShapes()) {
        const auto &indices = shape.mesh.indices;
        for (size_t i = 0; i < indices.size(); i += 3)
            mesh.triangles.push_back(
                {vertex(indices[i]), vertex(indices.at(i + 1)), vertex(indices.at(i + 2))});
    }
    if (mesh.triangles.empty())
        throw std::runtime_error("Empty OBJ " + filename);
}

static void loadPly(Mesh &mesh, const std::string &filename) {
    using Type = miniply::PLYPropertyType;
    miniply::PLYReader reader(filename.c_str());
    auto check = [&](bool success) {
        if (!success)
            throw std::runtime_error("Invalid PLY data in " + filename);
    };
    static_assert(sizeof(Point) == 12 && sizeof(Vec3) == 12 && sizeof(Vec2) == 8 &&
                  sizeof(Triangle) == 12);
    while (reader.has_element()) {
        uint32_t fields[3];
        if (reader.element_is("vertex")) {
            check(reader.load_element() && reader.find_pos(fields));
            mesh.positions.resize(reader.num_rows());
            check(reader.extract_properties(fields, 3, Type::Float, mesh.positions.data()));
            if (reader.find_normal(fields)) {
                mesh.normals.resize(reader.num_rows());
                check(reader.extract_properties(fields, 3, Type::Float, mesh.normals.data()));
            }
            if (reader.find_texcoord(fields)) {
                mesh.uv.resize(reader.num_rows());
                check(reader.extract_properties(fields, 2, Type::Float, mesh.uv.data()));
            }
        } else if (reader.element_is("face")) {
            check(!mesh.positions.empty() && reader.load_element() && reader.find_indices(fields));
            mesh.triangles.resize(reader.num_triangles(fields[0]));
            check(reader.extract_triangles(fields[0], &mesh.positions.front().x,
                                           mesh.positions.size(), Type::UInt,
                                           mesh.triangles.data()));
        }
        reader.next_element();
    }
    check(!mesh.triangles.empty());
    for (auto [a, b, c] : mesh.triangles)
        check(std::max({a, b, c}) < mesh.positions.size());
}

static Mesh readMesh(const Json &j, Material m, const std::filesystem::path &root) {
    Mesh mesh;
    mesh.material = m;
    mesh.emission = color(j.value("emission", Json(0)));
    auto t = Transform::rotateY(j.value("rotateY", 0.f));
    if (j.contains("translate"))
        t.translation = vec(j.at("translate"));
    if (j.contains("scale")) {
        auto s = vec(j.at("scale"));
        t.x = t.x * s.x;
        t.y = t.y * s.y;
        t.z = t.z * s.z;
    }
    if (j.contains("matrix"))
        t = affine(j.at("matrix"));
    if (j.contains("file")) {
        auto filename = root / j.at("file").get<std::string>();
        if (filename.extension() == ".obj")
            loadObj(mesh, filename.string());
        else if (filename.extension() == ".ply")
            loadPly(mesh, filename.string());
        else
            throw std::invalid_argument("Unknown mesh format " + filename.string());
        if (j.value("flipV", false))
            for (auto &uv : mesh.uv)
                uv.y = 1 - uv.y;
        if (j.value("faceNormals", false))
            mesh.normals.clear();
        for (auto &position : mesh.positions)
            position = t.point(position);
        for (auto &normal : mesh.normals)
            if (dot(normal, normal) > 0)
                normal = t.normal(normal);
    } else {
        auto p = j.at("positions").get<std::vector<float>>();
        auto idx = j.at("indices").get<std::vector<unsigned>>();
        if (p.empty() || p.size() % 3 || idx.empty() || idx.size() % 3)
            throw std::invalid_argument("Expected xyz and triangle triples");
        for (size_t i = 0; i < p.size(); i += 3)
            mesh.positions.push_back(t.point({p[i], p[i + 1], p[i + 2]}));
        for (unsigned i : idx)
            if (i >= mesh.positions.size())
                throw std::invalid_argument("Invalid triangle index");
        for (size_t i = 0; i < idx.size(); i += 3)
            mesh.triangles.push_back({idx[i], idx[i + 1], idx[i + 2]});
        if (j.contains("normals"))
            for (auto &n : j.at("normals"))
                mesh.normals.push_back(t.normal(vec(n)));
        if (j.contains("uv"))
            for (auto &uv : j.at("uv"))
                mesh.uv.push_back({uv.at(0), uv.at(1)});
    }
    for (auto count : {mesh.normals.size(), mesh.uv.size()})
        if (count && count != mesh.positions.size())
            throw std::invalid_argument("Invalid vertex attribute count");
    return mesh;
}

Scene::Scene(const std::string &path) : backend(std::make_unique<Backend>()) {
    if (!backend->scene)
        throw std::runtime_error("Embree initialization failed");
    std::ifstream input(path);
    if (!input)
        throw std::runtime_error("Cannot open " + path);
    Json j = Json::parse(input);
    const auto sampleCount = j.value("spp", Json(64));
    if (!sampleCount.is_number_integer() || sampleCount <= 0 ||
        sampleCount > std::numeric_limits<int>::max())
        throw std::invalid_argument("Expected a positive integer scene spp");
    spp = sampleCount.get<int>();
    output = j.value("output", "render.exr");
    if (output.empty())
        throw std::invalid_argument("Empty output filename");
    width = j.at("resolution").at(0);
    height = j.at("resolution").at(1);
    depth = j.value("depth", 8);
    if (depth < 0)
        throw std::invalid_argument("Negative depth");
    auto filter = j.value("filter", "box");
    if (filter != "box" && filter != "triangle")
        throw std::invalid_argument("Unknown filter");
    triangleFilter = filter == "triangle";
    auto &c = j.at("camera");
    camera = std::make_unique<Camera>(point(c.at("origin")), point(c.at("target")), vec(c.at("up")),
                                      c.at("fov").get<float>(), c.value("radius", 0.f),
                                      c.value("focus", 1.f), c.value("flipX", false));
    auto root = std::filesystem::path(path).parent_path();
    std::map<std::string, std::shared_ptr<Image>> images;
    auto texture = [&](const Json &params, const std::string &key) {
        Texture result;
        if (!params.contains(key))
            return result;
        auto &map = params.at(key);
        auto file = (root / map.at("file").get<std::string>()).string();
        auto &image = images[file];
        if (!image)
            image = std::make_shared<Image>(file);
        result.image = image;
        result.multiplier = map.value("scale", 1.f);
        result.linear = map.value("linear", false);
        if (map.contains("uvScale"))
            result.scale = {map.at("uvScale").at(0), map.at("uvScale").at(1)};
        if (map.contains("uvOffset"))
            result.offset = {map.at("uvOffset").at(0), map.at("uvOffset").at(1)};
        return result;
    };
    std::map<std::string, Material> materials;
    for (auto &[name, a] : j.at("materials").items()) {
        RGB r = color(a.value("reflectance", Json(1)));
        if (a.at("type") == "conductor") {
            auto masking = a.value("smithMasking", "correlated");
            if (masking != "correlated" && masking != "separable")
                throw std::invalid_argument("Invalid Smith masking mode for " + name);
            materials[name] = std::make_shared<ConductorBSDF>(
                color(a.at("eta")), color(a.at("k")), a.at("roughness").get<float>(),
                masking == "separable" ? SmithMasking::Separable : SmithMasking::Correlated,
                color(a.value("reflectance", Json(1))));
            continue;
        }
        float eta = a.value("eta", 1.5f);
        if (r.maxChannel() > 1 || eta <= 0)
            throw std::invalid_argument("Invalid material " + name);
        auto type = a.at("type");
        if (type == "mirror")
            materials[name] = std::make_shared<MirrorBSDF>(r);
        else if (type == "dielectric")
            materials[name] = std::make_shared<DielectricBSDF>(r, eta);
        else if (type == "thinDielectric")
            materials[name] = std::make_shared<ThinDielectricBSDF>(eta);
        else if (type == "plastic")
            materials[name] = std::make_shared<PlasticBSDF>(
                r, texture(a, "texture"), eta, a.at("roughness").get<float>(),
                a.at("transmission").get<std::vector<float>>(), a.at("diffuseScale").get<float>(),
                a.at("internalReflectance").get<float>(), a.value("nonlinear", false));
        else if (type == "diffuse")
            materials[name] = std::make_shared<DiffuseBSDF>(r, texture(a, "texture"));
        else if (type == "coateddiffuse")
            materials[name] = std::make_shared<CoatedDiffuseBSDF>(r, a.at("roughness").get<float>(),
                                                                  texture(a, "texture"));
        else if (type == "diffusetransmission") {
            float scale = a.value("scale", 1.f);
            materials[name] = std::make_shared<DiffuseTransmissionBSDF>(
                r * scale, color(a.at("transmittance")) * scale, texture(a, "texture"),
                texture(a, "transmissionTexture"));
        } else
            throw std::invalid_argument("Unknown material " + name);
    }
    if (j.contains("environment") && j.at("environment").is_object()) {
        const auto &map = j.at("environment");
        environmentMap =
            std::make_unique<EnvironmentMap>((root / map.at("file").get<std::string>()).string(),
                                             map.value("scale", 1.f), map.value("rotateZ", 0.f));
    } else
        environment = color(j.value("environment", Json(0)));
    if (environmentMap || environment.maxChannel() > 0)
        lights.push_back({Light::Environment, environment});
    for (const auto &light : j["distantLights"]) {
        Light distant{Light::Distant, color(light.at("intensity"))};
        distant.normal = unit(vec(light.at("direction")));
        lights.push_back(distant);
    }
    for (auto &a : j["points"]) {
        RGB intensity = color(a.at("intensity"));
        lights.push_back({Light::PointSource, intensity, point(a.at("position"))});
    }
    // Stable addresses for Embree alpha filter callbacks.
    backend->firstInstance = j.at("meshes").size() + j["spheres"].size();
    meshes.reserve(backend->firstInstance);
    for (auto &a : j.at("meshes")) {
        meshes.push_back(readMesh(a, materials.at(a.at("material").get<std::string>()), root));
        auto &mesh = meshes.back();
        mesh.alpha = texture(a, "alpha");
        mesh.opacity = texture(a, "opacity");
        hasOpacity |= bool(mesh.opacity.image);
        mesh.absorption = color(a.value("absorption", Json(0)));
        if ((a.contains("instances") || mesh.alpha.image || mesh.opacity.image) &&
            mesh.emission.maxChannel() > 0)
            throw std::invalid_argument("Emissive instances and masked emitters unsupported");
        if (mesh.emission.maxChannel() > 0) {
            const size_t firstLight = lights.size();
            for (auto [i, k, l] : mesh.triangles) {
                Point p = mesh.positions[i];
                auto e1 = mesh.positions[k] - p, e2 = mesh.positions[l] - p, n = cross(e1, e2);
                float area = length(n) * .5f;
                if (area <= 0)
                    continue;
                lights.push_back({Light::Area, mesh.emission, p, e1, e2, unit(n), area});
                mesh.emitterArea += area;
            }
            // Give each mesh emitter one entry's worth of probability, independent of tessellation.
            for (size_t i = firstLight; i < lights.size(); ++i)
                lights[i].selectionWeight = lights[i].area / mesh.emitterArea;
        }
        backend->add(mesh, meshes.size() - 1,
                     a.contains("instances") ? &a.at("instances") : nullptr);
    }
    for (const auto &sphere : j["spheres"]) {
        Mesh geometry;
        geometry.material = materials.at(sphere.at("material").get<std::string>());
        geometry.center = point(sphere.at("center"));
        geometry.radius = sphere.at("radius");
        if (!(geometry.radius > 0 && std::isfinite(geometry.radius)))
            throw std::invalid_argument("Invalid sphere radius");
        geometry.emission = color(sphere.value("emission", Json(0)));
        Vec3 extent{geometry.radius, geometry.radius, geometry.radius};
        bounds.extend(geometry.center + extent);
        bounds.extend(geometry.center + (-extent));
        if (geometry.emission.maxChannel() > 0)
            lights.push_back({Light::Sphere,
                              geometry.emission,
                              geometry.center,
                              {},
                              {},
                              {},
                              0,
                              geometry.radius,
                              meshes.size()});
        backend->add(geometry, meshes.size());
        meshes.push_back(std::move(geometry));
    }
    double total = 0;
    for (const auto &light : lights) {
        total += light.selectionWeight;
        lightCDF.push_back(total);
    }
    rtcCommitScene(backend->scene);
    RTCBounds extent;
    rtcGetSceneBounds(backend->scene, &extent);
    bounds = {{extent.lower_x, extent.lower_y, extent.lower_z},
              {extent.upper_x, extent.upper_y, extent.upper_z}};
    if (rtcGetDeviceError(backend->device) != RTC_ERROR_NONE)
        throw std::runtime_error("Embree scene error");
}

static RTCRay convert(Ray r) {
    auto [x, y, z] = r.origin;
    auto [a, b, c] = r.direction;
    return {x, y, z, 0, a, b, c, 0, r.limit, ~0u, 0, 0};
}

bool Scene::visibleSphere(Ray ray, size_t geometryIndex) const {
    Hit hit;
    return intersect(ray, hit) && hit.mesh == &meshes.at(geometryIndex);
}

bool Scene::occluded(Ray r) const {
    auto ray = convert(r);
    rtcOccluded1(backend->scene, &ray);
    return ray.tfar < 0;
}

float Scene::visibility(Ray ray) const {
    if (!hasOpacity)
        return occluded(ray) ? 0.f : 1.f;
    float transmittance = 1;
    Hit hit;
    while (intersect(ray, hit)) {
        transmittance *= 1 - hit.opacity();
        if (transmittance == 0)
            return 0;
        // Move forward along the same segment and keep its endpoint fixed.
        const float distance = hit.distance + 1e-5f / length(ray.direction);
        if (distance >= ray.limit)
            break;
        ray.origin = ray.at(distance);
        ray.limit -= distance;
    }
    return transmittance;
}

bool Scene::intersect(Ray r, Hit &out) const {
    RTCRayHit query{};
    query.ray = convert(r);
    auto &h = query.hit;
    h.geomID = RTC_INVALID_GEOMETRY_ID;
    rtcIntersect1(backend->scene, &query);
    if (h.geomID == RTC_INVALID_GEOMETRY_ID)
        return false;
    const bool instanced = h.instID[0] != RTC_INVALID_GEOMETRY_ID;
    unsigned instance = h.instID[0] - backend->firstInstance;
    const auto &mesh = meshes[instanced ? backend->instanceMeshes[instance] : h.geomID];
    if (mesh.radius > 0) {
        Point position = r.at(query.ray.tfar);
        Vec3 normal = unit(position - mesh.center);
        out = {query.ray.tfar, position, normal, normal, {}, &mesh};
        return true;
    }
    auto [i, j, k] = mesh.triangles[h.primID];
    float u = h.u, v = h.v, w = 1 - u - v;
    Vec3 n = unit({h.Ng_x, h.Ng_y, h.Ng_z});
    out = {query.ray.tfar, r.at(query.ray.tfar), n, n, {u, v}, &mesh};
    if (mesh.emission.maxChannel() > 0)
        out.area = .5f * length({h.Ng_x, h.Ng_y, h.Ng_z});
    if (!mesh.normals.empty()) {
        auto &a = mesh.normals;
        auto interpolated = a[i] * w + a[j] * u + a[k] * v;
        auto s = dot(interpolated, interpolated) > 0 ? unit(interpolated) : n;
        out.shadingNormal = dot(s, n) < 0 ? -s : s;
    }
    if (instanced) {
        const auto &transform = backend->transforms[instance];
        out.geometricNormal = transform.normal(n);
        out.shadingNormal = transform.normal(out.shadingNormal);
        if (dot(out.geometricNormal, out.shadingNormal) < 0)
            out.shadingNormal = -out.shadingNormal;
    }
    out.uv = interpolateUV(mesh, h.primID, u, v);
    return true;
}

} // namespace vr
