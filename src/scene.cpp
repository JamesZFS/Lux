#include "scene.hpp"
#include "light.hpp"
#include "scene_format.hpp"
#include <array>
#include <embree4/rtcore.h>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <miniply.h>
#include <nlohmann/json.hpp>
#include <tiny_obj_loader.h>
using Json = nlohmann::json;

namespace lux {

// TODO: move this namespace to mesh.hpp/cpp
namespace {

struct Triangle {
    unsigned a, b, c;
};

class TriangleMesh final : public Mesh {
    struct EmitterTriangle {
        double cumulativeArea;
        Point corner;
        Vec3 edge1, edge2, normal;
    };

    std::vector<EmitterTriangle> emitterTriangles;
    double emitterArea = 0;

  public:
    std::vector<Point> positions;
    std::vector<Vec3> normals;
    std::vector<Vec2> uv;
    std::vector<Triangle> triangles;

    double prepareEmitter();

    bool hasSampleableArea() const { return emitterArea > 0; }

    Vec2 interpolateUV(unsigned primitive, Vec2 barycentrics) const;
    Bounds bounds() const override;
    void surfaceHit(const Ray &ray, const Intersection &intersection, Hit &hit) const override;
    std::optional<EmitterRecord> sample(const LightReference &reference, Vec2 u) const override;
    float pdf(Point origin, const Hit &lightHit) const override;
};

class SphereMesh final : public Mesh {
  public:
    Point center;
    float radius;

    SphereMesh(Point center, float radius) : center(center), radius(radius) {}

    Bounds bounds() const override;
    void surfaceHit(const Ray &ray, const Intersection &intersection, Hit &hit) const override;
    std::optional<EmitterRecord> sample(const LightReference &reference, Vec2 u) const override;
    float pdf(Point origin, const Hit &lightHit) const override;
};

Bounds TriangleMesh::bounds() const {
    Bounds result;
    for (Point position : positions)
        result.extend(position);
    return result;
}

double TriangleMesh::prepareEmitter() {
    emitterTriangles.reserve(triangles.size());
    for (auto [a, b, c] : triangles) {
        Point corner = positions[a];
        Vec3 edge1 = positions[b] - corner, edge2 = positions[c] - corner;
        Vec3 normal = cross(edge1, edge2);
        float normalLength = length(normal);
        float area = .5f * normalLength;
        if (area > 0) {
            emitterArea += area;
            emitterTriangles.push_back({emitterArea, corner, edge1, edge2, normal / normalLength});
        }
    }
    return emitterArea;
}

float areaToSolidAnglePdf(float distanceSquared, float cosine, double area) {
    return cosine > 0 && area > 0 ? float(distanceSquared / (area * cosine)) : 0;
}

std::optional<EmitterRecord> TriangleMesh::sample(const LightReference &reference, Vec2 u) const {
    if (!hasSampleableArea())
        return std::nullopt;
    // Select a triangle by area and reuse the residual as a uniform barycentric variate.
    const double choice = u.x * emitterArea;
    auto triangle = std::lower_bound(emitterTriangles.begin(), emitterTriangles.end(), choice,
                                     [](const EmitterTriangle &candidate, double value) {
                                         return candidate.cumulativeArea < value;
                                     });
    const double lower = triangle == emitterTriangles.begin() ? 0 : (triangle - 1)->cumulativeArea;
    float location = float((choice - lower) / (triangle->cumulativeArea - lower));
    if (location + u.y > 1) {
        location = 1 - location;
        u.y = 1 - u.y;
    }

    Point position = triangle->corner + triangle->edge1 * location + triangle->edge2 * u.y;
    Vec3 offset = position - reference.position;
    float distanceSquared = dot(offset, offset);
    if (distanceSquared == 0)
        return std::nullopt;
    Vec3 wi = offset / std::sqrt(distanceSquared);
    float density = areaToSolidAnglePdf(distanceSquared, dot(triangle->normal, -wi), emitterArea);
    if (!(density > 0))
        return std::nullopt;
    Point origin = reference.offsetOrigin(wi);
    return EmitterRecord{wi, emission / density, density, {origin, position - origin, 1 - 2e-6f}};
}

float TriangleMesh::pdf(Point origin, const Hit &lightHit) const {
    Vec3 offset = origin - lightHit.position;
    float distanceSquared = dot(offset, offset);
    if (distanceSquared == 0)
        return 0;
    float cosine = dot(lightHit.geometricNormal, offset) / std::sqrt(distanceSquared);
    return areaToSolidAnglePdf(distanceSquared, cosine, emitterArea);
}

Bounds SphereMesh::bounds() const {
    Vec3 extent{radius, radius, radius};
    return {center + (-extent), center + extent};
}

void SphereMesh::surfaceHit(const Ray &ray, const Intersection &intersection, Hit &hit) const {
    Point position = ray.at(intersection.distance);
    Vec3 normal = unit(position - center);
    hit = {intersection.distance, position, normal, normal, {}, this};
}

// Rationalized to avoid cancellation for distant spheres.
float sphereConeHeight(float sinSquared) {
    return sinSquared / (1 + std::sqrt(std::max(0.f, 1 - sinSquared)));
}

std::optional<EmitterRecord> SphereMesh::sample(const LightReference &reference, Vec2 u) const {
    Vec3 toCenter = center - reference.position;
    float distanceSquared = dot(toCenter, toCenter);
    if (distanceSquared <= radius * radius)
        return std::nullopt;

    float height = sphereConeHeight(radius * radius / distanceSquared);
    if (height <= 0)
        return std::nullopt;
    float offsetCos = u.x * height;
    float sine = std::sqrt(offsetCos * (2 - offsetCos));
    float azimuth = 2 * pi * u.y;
    Vec3 wi = Frame(unit(toCenter))
                  .world({sine * std::cos(azimuth), sine * std::sin(azimuth), 1 - offsetCos});
    float density = 1 / (2 * pi * height);
    // Cone sampling gives a direction. The shadow ray must reach the sphere and stop there.
    return EmitterRecord{wi, emission / density, density, {reference.offsetOrigin(wi), wi}, this};
}

float SphereMesh::pdf(Point origin, const Hit &lightHit) const {
    Vec3 toCenter = center - origin;
    float distanceSquared = dot(toCenter, toCenter);
    if (distanceSquared <= radius * radius ||
        dot(lightHit.geometricNormal, origin - lightHit.position) <= 0)
        return 0;
    float height = sphereConeHeight(radius * radius / distanceSquared);
    return height > 0 ? 1 / (2 * pi * height) : 0;
}

} // namespace

Vec2 TriangleMesh::interpolateUV(unsigned primitive, Vec2 barycentrics) const {
    if (uv.empty())
        return barycentrics;
    auto [u, v] = barycentrics;
    auto [i, j, k] = triangles[primitive];
    const auto &a = uv;
    float w = 1 - u - v;
    return {w * a[i].x + u * a[j].x + v * a[k].x, w * a[i].y + u * a[j].y + v * a[k].y};
}

// Identical binary cutouts for visibility and closest-hit queries.
static void filterAlpha(const RTCFilterFunctionNArguments *args) {
    const auto &mesh = *static_cast<const TriangleMesh *>(args->geometryUserPtr);
    for (unsigned i = 0; i < args->N; ++i) {
        if (!args->valid[i])
            continue;
        Vec2 uv = mesh.interpolateUV(
            RTCHitN_primID(args->hit, args->N, i),
            {RTCHitN_u(args->hit, args->N, i), RTCHitN_v(args->hit, args->N, i)});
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

    void add(const SphereMesh &mesh, unsigned id) {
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
    }

    void add(const TriangleMesh &mesh, unsigned id, const Json *placements) {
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
        if (mesh.hasAlpha()) {
            rtcSetGeometryUserData(g, const_cast<TriangleMesh *>(&mesh));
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
            auto transform = readAffineTransform(matrix);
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

// OBJ indexes position, texture and normal independently. Split at seams.
static void loadObj(TriangleMesh &mesh, const std::string &filename) {
    tinyobj::ObjReader reader;
    if (!reader.ParseFromFile(filename))
        throw std::runtime_error(std::format("{}: {}", filename, reader.Error()));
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
        throw std::runtime_error(std::format("Empty OBJ {}", filename));
}

static void loadPly(TriangleMesh &mesh, const std::string &filename) {
    using Type = miniply::PLYPropertyType;
    miniply::PLYReader reader(filename.c_str());
    auto check = [&](bool success) {
        if (!success)
            throw std::runtime_error(std::format("Invalid PLY data in {}", filename));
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

static TriangleMesh readMesh(const Json &j, Material m, const std::filesystem::path &root) {
    TriangleMesh mesh;
    mesh.material = m;
    const auto t = readMeshTransform(j);
    if (j.contains("file")) {
        auto filename = root / j.at("file").get<std::string>();
        if (filename.extension() == ".obj")
            loadObj(mesh, filename.string());
        else if (filename.extension() == ".ply")
            loadPly(mesh, filename.string());
        else
            throw std::invalid_argument(std::format("Unknown mesh format {}", filename.string()));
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
        throw std::runtime_error(std::format("Cannot open {}", path));
    Json j = Json::parse(input);
    normalizeSceneList(j);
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
    std::map<std::string, std::shared_ptr<const PhaseFunction>> phases;
    const auto isotropic = std::make_shared<IsotropicPhase>();
    if (j.contains("phases") && !j.at("phases").is_object())
        throw std::invalid_argument("Expected phases keyed by name");
    const auto phaseDefinitions = j.value("phases", Json::object());
    for (auto &[name, definition] : phaseDefinitions.items()) {
        auto type = definition.at("type");
        if (type == "isotropic")
            phases[name] = isotropic;
        else if (type == "hg")
            phases[name] = std::make_shared<HenyeyGreensteinPhase>(definition.at("g"));
        else
            throw std::invalid_argument("Unknown phase function " + name);
    }
    auto root = std::filesystem::path(path).parent_path();
    const auto estimator = j.value("transmittanceEstimator", "ratioTracking");
    if (estimator == "trackLength")
        transmittanceEstimator = TransmittanceEstimator::TrackLength;
    else if (estimator != "ratioTracking")
        throw std::invalid_argument("Unknown transmittance estimator " + estimator);

    std::map<std::string, const Medium *> byName;
    if (j.contains("media") && !j.at("media").is_object())
        throw std::invalid_argument("Expected media keyed by name");
    const auto mediumDefinitions = j.value("media", Json::object());
    for (auto &[name, definition] : mediumDefinitions.items()) {
        auto phase = definition.contains("phase")
                         ? phases.at(definition.at("phase").get<std::string>())
                         : isotropic;
        const auto mu_t = readSceneColor(definition.at("mu_t"));
        const auto albedo = readSceneColor(definition.at("albedo"));
        std::unique_ptr<Medium> medium;
        if (definition.at("type") == "homogeneous") {
            medium = std::make_unique<HomogeneousMedium>(mu_t, albedo, std::move(phase));
        } else if (definition.at("type") == "vdb") {
            std::optional<TemperatureEmission> temperature;
            if (definition.contains("temperature")) {
                const auto &params = definition.at("temperature");
                temperature = TemperatureEmission{
                    params.value("grid", "temperature"), params.value("scale", 1.0),
                    params.value("offset", 0.0), params.value("radianceScale", 1.f),
                    params.contains("mu_e") ? std::optional(readSceneColor(params.at("mu_e")))
                                            : std::nullopt};
            }
            medium = std::make_unique<VdbMedium>(
                root / definition.at("file").get<std::string>(),
                definition.value("grid", "density"), mu_t, albedo, std::move(phase),
                definition.value("majorantScale", 1.0), std::move(temperature));
        } else {
            throw std::invalid_argument("Unknown medium type for " + name);
        }
        byName.emplace(name, medium.get());
        if (medium->emits())
            volumeEmitters.push_back(medium.get());
        media.push_back(std::move(medium));
    }
    const auto lookupMedium = [&](const Json &params, const char *key) -> const Medium * {
        return params.contains(key) && !params.at(key).is_null()
                   ? byName.at(params.at(key).get<std::string>())
                   : nullptr;
    };
    cameraMedium = lookupMedium(c, "medium");
    integrator = j.value("integrator", media.empty() ? "path" : "volpath");
    const auto setMedia = [&](Mesh &mesh, const Json &object) {
        mesh.interior = lookupMedium(object, "interior");
        mesh.exterior = lookupMedium(object, "exterior");
        hasTransparentSurfaces |= mesh.material->straightThroughTransmittance(1).maxChannel() > 0;
        if (object.contains("absorption"))
            throw std::invalid_argument("Use an interior homogeneous medium for absorption");
    };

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
        RGB r = readSceneColor(a.value("reflectance", Json(1)));
        if (a.at("type") == "conductor") {
            auto masking = a.value("smithMasking", "correlated");
            if (masking != "correlated" && masking != "separable")
                throw std::invalid_argument(std::format("Invalid Smith masking mode for {}", name));
            materials[name] = std::make_shared<ConductorBSDF>(
                readSceneColor(a.at("eta")), readSceneColor(a.at("k")),
                a.at("roughness").get<float>(),
                masking == "separable" ? SmithMasking::Separable : SmithMasking::Correlated,
                readSceneColor(a.value("reflectance", Json(1))));
            continue;
        }
        float eta = a.value("eta", 1.5f);
        if (r.maxChannel() > 1 || eta <= 0)
            throw std::invalid_argument(std::format("Invalid material {}", name));
        auto type = a.at("type");
        if (type == "null")
            materials[name] = std::make_shared<NullBSDF>();
        else if (type == "mirror")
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
                r * scale, readSceneColor(a.at("transmittance")) * scale, texture(a, "texture"),
                texture(a, "transmissionTexture"));
        } else
            throw std::invalid_argument(std::format("Unknown material {}", name));
    }
    if (j.contains("environment") && j.at("environment").is_object()) {
        const auto &map = j.at("environment");
        lights.push_back(makeEnvironmentLight(
            std::make_unique<EnvironmentMap>((root / map.at("file").get<std::string>()).string(),
                                             map.value("scale", 1.f), map.value("rotateZ", 0.f))));
        environment = lights.back().get();
    } else {
        RGB background = readSceneColor(j.value("environment", Json(0)));
        if (background.maxChannel() > 0) {
            lights.push_back(makeEnvironmentLight(background));
            environment = lights.back().get();
        }
    }
    const auto &objects = j.at("scene");
    // Reserve ID space for direct geometry before registering any instances.
    backend->firstInstance = objects.size();
    for (const auto &object : objects) {
        const auto &type = object.at("type").get_ref<const std::string &>();
        if (type == "distantLight") {
            lights.push_back(makeDistantLight(unit(vec(object.at("direction"))),
                                              readSceneColor(object.at("intensity"))));
        } else if (type == "pointLight") {
            const bool hasPower = object.contains("power");
            if (hasPower && object.contains("intensity"))
                throw std::invalid_argument("Point lights accept either power or intensity");
            RGB intensity = hasPower ? readSceneColor(object.at("power")) / (4 * pi)
                                     : readSceneColor(object.at("intensity"));
            lights.push_back(makePointLight(point(object.at("position")), intensity));
        } else if (type == "mesh") {
            auto mesh = std::make_unique<TriangleMesh>(
                readMesh(object, materials.at(object.at("material").get<std::string>()), root));
            setMedia(*mesh, object);
            mesh->alpha = texture(object, "alpha");
            mesh->opacity = texture(object, "opacity");
            if (mesh->isMediumBoundary() && (mesh->hasAlpha() || mesh->hasOpacity()))
                throw std::invalid_argument("Masked medium boundaries are unsupported");
            hasTransparentSurfaces |= mesh->hasOpacity();
            const auto power = readAreaLightPower(object);
            mesh->emission = readSceneColor(object.value("emission", Json(0)));
            if (power ? power->maxChannel() > 0 : mesh->isEmitter()) {
                if (object.contains("instances") || mesh->hasAlpha() || mesh->hasOpacity())
                    throw std::invalid_argument(
                        "Emissive instances and masked emitters unsupported");
                const double area = mesh->prepareEmitter();
                if (power)
                    mesh->emission = areaLightRadiance(*power, area);
                if (area > 0 && mesh->isEmitter())
                    lights.push_back(makeSurfaceLight(*mesh));
            }
            backend->add(*mesh, meshes.size(),
                         object.contains("instances") ? &object.at("instances") : nullptr);
            meshes.push_back(std::move(mesh));
        } else if (type == "sphere") {
            float radius = object.at("radius");
            if (!(radius > 0 && std::isfinite(radius)))
                throw std::invalid_argument("Invalid sphere radius");
            auto mesh = std::make_unique<SphereMesh>(point(object.at("center")), radius);
            mesh->material = materials.at(object.at("material").get<std::string>());
            setMedia(*mesh, object);
            const auto power = readAreaLightPower(object);
            mesh->emission = power ? areaLightRadiance(*power, sphereSurfaceArea(radius))
                                   : readSceneColor(object.value("emission", Json(0)));
            if (mesh->isEmitter())
                lights.push_back(makeSurfaceLight(*mesh));
            backend->add(*mesh, meshes.size());
            meshes.push_back(std::move(mesh));
        } else {
            throw std::invalid_argument(std::format("Unknown scene object type {}", type));
        }
    }
    if (lights.empty() && volumeEmitters.empty())
        throw std::invalid_argument("Scene must contain at least one light");
    lightSelectionPdf = lights.empty() ? 0.f : 1.f / lights.size();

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
    return {x, y, z, r.minimum, a, b, c, 0, r.limit, ~0u, 0, 0};
}

std::pair<const Light *, float> Scene::selectLight(Sampler &rng) const {
    if (lights.empty())
        return {nullptr, 0};
    const size_t index = size_t(double(rng.next()) * lights.size());
    return {lights[index].get(), lightSelectionPdf};
}

std::pair<const Medium *, double> Scene::selectVolumeEmitter(Sampler &rng) const {
    if (volumeEmitters.empty())
        return {nullptr, 0};
    const size_t index = size_t(double(rng.next()) * volumeEmitters.size());
    return {volumeEmitters[index], 1.0 / volumeEmitters.size()};
}

double Scene::volumeDirectionPdf(const Ray &ray) const {
    if (volumeEmitters.empty())
        return 0;
    double density = 0;
    for (const Medium *emitter : volumeEmitters)
        density += emitter->emissionDirectionPdf(ray);
    return density / volumeEmitters.size();
}

RGB Scene::volumeConnection(Ray ray, const Medium *medium, const Medium &emitter,
                            Sampler &rng) const {
    return shadowTransmittance<true>(ray, nullptr, medium, &rng, &emitter);
}

RGB Scene::sky(Vec3 direction) const {
    return environment ? environment->evaluate(direction) : RGB{};
}

float Scene::skyLightPdf(Vec3 direction) const {
    return environment ? lightSelectionPdf * environment->pdf({}, direction) : 0;
}

float Scene::lightPdf(Point origin, const Hit &lightHit) const {
    return lightHit.mesh->isEmitter() ? lightSelectionPdf * lightHit.mesh->pdf(origin, lightHit)
                                      : 0;
}

float Scene::visibility(const EmitterRecord &sample) const {
    return shadowTransmittance<false>(sample.shadowRay, sample.shadowTarget, nullptr).r;
}

bool Scene::occluded(Ray r) const {
    auto ray = convert(r);
    rtcOccluded1(backend->scene, &ray);
    return ray.tfar < 0;
}

float Scene::visibility(Ray ray) const {
    return shadowTransmittance<false>(ray, nullptr, nullptr).r;
}

template <bool trackMedia>
RGB Scene::shadowTransmittance(const EmitterRecord &sample, const Medium *medium,
                               Sampler &rng) const {
    return shadowTransmittance<trackMedia>(sample.shadowRay, sample.shadowTarget, medium, &rng);
}

template <bool trackMedia>
RGB Scene::shadowTransmittance(Ray ray, const Mesh *target, const Medium *medium, Sampler *rng,
                               const Medium *endpointMedium) const {
    if (!endpointMedium && !target && (!trackMedia || !medium) && !hasTransparentSurfaces)
        return RGB::gray(occluded(ray) ? 0.f : 1.f);

    const float speed = length(ray.direction);
    const Vec3 direction = ray.direction / speed;
    RGB transmittance = RGB::gray(1);
    float previousDistance = 0;
    const auto traverseMedium = [&](float distance) {
        if (medium) {
            const Ray segment{ray.at(previousDistance), direction};
            transmittance *= medium->estimateTransmittance(
                segment, (distance - previousDistance) * speed, *rng, transmittanceEstimator);
        }
        previousDistance = distance;
    };
    Hit hit;
    while (intersect(ray, hit)) {
        if constexpr (trackMedia)
            traverseMedium(hit.distance);
        if (hit.mesh == target)
            return transmittance;

        const float cosine = std::clamp(dot(hit.facingNormal(-direction), -direction), 0.f, 1.f);
        const float opacity = hit.opacity();
        transmittance *= RGB::gray(1 - opacity) +
                         hit.mesh->material->straightThroughTransmittance(cosine) * opacity;
        if (transmittance.maxChannel() == 0)
            return {};
        if constexpr (trackMedia)
            medium = hit.mediumAfterCrossing(direction, medium);
        // Preserve the sampled ray and endpoint, including for sphere-light connections.
        ray.minimum = std::nextafter(hit.distance, infinity);
        if (ray.minimum >= ray.limit)
            break;
    }
    if (target)
        return {};
    if constexpr (trackMedia) {
        if (endpointMedium && medium != endpointMedium)
            return {};
        traverseMedium(ray.limit);
    }
    return transmittance;
}

template RGB Scene::shadowTransmittance<false>(const EmitterRecord &, const Medium *,
                                               Sampler &) const;
template RGB Scene::shadowTransmittance<true>(const EmitterRecord &, const Medium *,
                                              Sampler &) const;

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
    mesh->surfaceHit(r,
                     {query.ray.tfar,
                      h.primID,
                      {h.u, h.v},
                      {h.Ng_x, h.Ng_y, h.Ng_z},
                      instanced ? &backend->transforms[instance] : nullptr},
                     out);
    return true;
}

void TriangleMesh::surfaceHit(const Ray &ray, const Intersection &intersection, Hit &hit) const {
    auto [distance, primitive, barycentrics, geometricNormal, instance] = intersection;
    Vec3 normal = unit(geometricNormal);
    hit = {distance, ray.at(distance), normal, normal, interpolateUV(primitive, barycentrics),
           this};
    if (!normals.empty()) {
        auto [i, j, k] = triangles[primitive];
        auto [u, v] = barycentrics;
        Vec3 interpolated = normals[i] * (1 - u - v) + normals[j] * u + normals[k] * v;
        auto shading = dot(interpolated, interpolated) > 0 ? unit(interpolated) : normal;
        hit.shadingNormal = dot(shading, normal) < 0 ? -shading : shading;
    }
    if (instance) {
        hit.geometricNormal = instance->normal(normal);
        hit.shadingNormal = instance->normal(hit.shadingNormal);
        if (dot(hit.geometricNormal, hit.shadingNormal) < 0)
            hit.shadingNormal = -hit.shadingNormal;
    }
}

} // namespace lux
