#pragma once
#include "bsdf.hpp"
#include "camera.hpp"
#include <memory>
#include <string>
#include <vector>

namespace vr {

using Material = std::shared_ptr<const BSDF>;

struct Triangle {
    unsigned a, b, c;
};

struct Mesh {
    Material material;
    Texture alpha;
    Point center{};
    float radius = 0;
    RGB emission{};
    std::vector<Point> positions;
    std::vector<Vec3> normals;
    std::vector<Vec2> uv;
    std::vector<Triangle> triangles;
};

struct Light {
    enum Kind { Area, PointSource, Environment, Sphere, Distant } kind;

    RGB intensity;
    Point position{};
    Vec3 edge1{}, edge2{}, normal{};
    float area = 0;
    float radius = 0;
    size_t geometryIndex = 0;
};

struct Hit {
    float distance;
    Point position;
    Vec3 geometricNormal, shadingNormal;
    Vec2 uv;
    const Mesh *mesh;
    float area = 0;
};

class Scene {
    struct Backend;
    std::unique_ptr<Backend> backend;
    std::vector<Mesh> meshes;

  public:
    int width, height, depth, spp;
    std::string output;
    bool triangleFilter;
    std::unique_ptr<Camera> camera;
    std::vector<Light> lights;
    RGB environment{};
    std::unique_ptr<EnvironmentMap> environmentMap;

    RGB sky(Vec3 direction) const {
        return environmentMap ? environmentMap->evaluate(direction) : environment;
    }

    float skyPdf(Vec3 direction) const {
        return environmentMap ? environmentMap->pdf(direction) : 1 / (4 * pi);
    }

    Bounds bounds;
    explicit Scene(const std::string &path);
    ~Scene();
    bool intersect(Ray ray, Hit &hit) const;
    bool visibleSphere(Ray ray, size_t geometryIndex) const;
    bool occluded(Ray ray) const;
};

} // namespace vr
