#pragma once
#include "math.hpp"

namespace lux {

class Camera {
    Point eye;
    Vec3 forward, right, up;
    float slope, radius, focus;

  public:
    Camera(Point eye, Point target, Vec3 vertical, float fov, float radius = 0, float focus = 1,
           bool flipX = false)
        : eye(eye), forward(unit(target - eye)), right(unit(cross(vertical, forward))),
          up(cross(forward, right)), slope(std::tan(fov * pi / 360)), radius(radius), focus(focus) {
        if (flipX)
            right = -right;
        if (!(fov > 0 && fov < 180 && radius >= 0 && focus > 0))
            throw std::invalid_argument("Invalid lens");
    }

    // PBRT convention: horizontal raster axis along up x forward, FOV on short axis.
    Ray generate(float x, float y, int width, int height, Vec2 lens) const {
        float scale = slope / std::min(width, height);
        auto d = forward + right * ((2 * x - width) * scale) + up * ((height - 2 * y) * scale);
        if (!radius)
            return {eye, unit(d)};
        auto p = disk(lens.x, lens.y);
        auto offset = (right * p.x + up * p.y) * radius;
        return {eye + offset, unit(d * focus - offset)};
    }
};

} // namespace lux
