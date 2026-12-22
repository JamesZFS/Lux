#include "scene.hpp"
#include <embree4/rtcore.h>
#include <fstream>
#include <map>
#include <nlohmann/json.hpp>
using Json = nlohmann::json;

namespace vr {

struct Scene::Backend {
    RTCDevice device = rtcNewDevice(nullptr);
    RTCScene scene = device ? rtcNewScene(device) : nullptr;

    ~Backend() {
        if (scene)
            rtcReleaseScene(scene);
        if (device)
            rtcReleaseDevice(device);
    }

    void add(const Mesh &mesh, unsigned id) {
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
        rtcCommitGeometry(g);
        rtcAttachGeometryByID(scene, g, id);
        rtcReleaseGeometry(g);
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

static Mesh readMesh(const Json &j, Material m) {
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
    std::map<std::string, Material> materials;
    for (auto &[name, a] : j.at("materials").items()) {
        RGB r = color(a.value("reflectance", Json(1)));
        if (a.at("type") == "conductor") {
            materials[name] = std::make_shared<ConductorBSDF>(color(a.at("eta")), color(a.at("k")),
                                                              a.at("roughness").get<float>());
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
        else if (type == "diffuse")
            materials[name] = std::make_shared<DiffuseBSDF>(r);
        else
            throw std::invalid_argument("Unknown material " + name);
    }
    environment = color(j.value("environment", Json(0)));
    if (environment.maxChannel() > 0)
        lights.push_back({Light::Environment, environment});
    for (auto &a : j["points"]) {
        RGB intensity = color(a.at("intensity"));
        lights.push_back({Light::PointSource, intensity, point(a.at("position"))});
    }
    for (auto &a : j.at("meshes")) {
        auto mesh = readMesh(a, materials.at(a.at("material").get<std::string>()));
        for (auto p : mesh.positions)
            bounds.extend(p);
        if (mesh.emission.maxChannel() > 0)
            for (auto [i, k, l] : mesh.triangles) {
                Point p = mesh.positions[i];
                auto e1 = mesh.positions[k] - p, e2 = mesh.positions[l] - p, n = cross(e1, e2);
                lights.push_back({Light::Area, mesh.emission, p, e1, e2, unit(n), length(n) * .5f});
            }
        backend->add(mesh, meshes.size());
        meshes.push_back(std::move(mesh));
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
    rtcCommitScene(backend->scene);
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

bool Scene::intersect(Ray r, Hit &out) const {
    RTCRayHit query{};
    query.ray = convert(r);
    auto &h = query.hit;
    h.geomID = RTC_INVALID_GEOMETRY_ID;
    rtcIntersect1(backend->scene, &query);
    if (h.geomID == RTC_INVALID_GEOMETRY_ID)
        return false;
    const auto &mesh = meshes[h.geomID];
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
        auto s = unit(a[i] * w + a[j] * u + a[k] * v);
        out.shadingNormal = dot(s, n) < 0 ? -s : s;
    }
    if (!mesh.uv.empty()) {
        auto &a = mesh.uv;
        out.uv = {w * a[i].x + u * a[j].x + v * a[k].x, w * a[i].y + u * a[j].y + v * a[k].y};
    }
    return true;
}

} // namespace vr
