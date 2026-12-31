#include "medium.hpp"
#include "volume_grid.hpp"
#include <functional>
#include <optional>
#include <vector>

namespace lux {
namespace {

double sampleTrackingDistance(double rate, Sampler &rng) {
    return -std::log1p(-double(rng.next())) / rate;
}

// Trilinear interpolation is bounded by the maximum active voxel value. Inactive voxels
// are vacuum, including the one-voxel interpolation margin outside the active bounds.
double interpolateDensity(const auto &accessor, const nanovdb::Vec3d &position) {
    const auto base = nanovdb::Coord::Floor(position);
    const auto fraction = position - base.asVec3d();
    const auto alongX = [&](int y, int z) {
        return std::lerp(double(activeDensity(accessor, base + nanovdb::Coord(0, y, z))),
                         double(activeDensity(accessor, base + nanovdb::Coord(1, y, z))),
                         fraction[0]);
    };
    return std::lerp(std::lerp(alongX(0, 0), alongX(1, 0), fraction[1]),
                     std::lerp(alongX(0, 1), alongX(1, 1), fraction[1]), fraction[2]);
}

} // namespace

struct VdbMedium::Grid {
    nanovdb::GridHandle<> handle;
    const nanovdb::FloatGrid *density;
    nanovdb::Vec3d lower, upper;
    float maximum;
    static constexpr int cellLogWidth = 3;
    static constexpr int cellWidth = 1 << cellLogWidth;
    nanovdb::Coord firstCell, cellCount;
    std::vector<float> cellMaximum;

    size_t cellIndex(nanovdb::Coord origin) const {
        const auto relative = (origin - firstCell) >> cellLogWidth;
        return (size_t(relative[2]) * cellCount[1] + relative[1]) * cellCount[0] + relative[0];
    }

    void buildMajorantGrid(nanovdb::Coord lo, nanovdb::Coord hi) {
        firstCell = lo & ~(cellWidth - 1);
        const auto lastCell = hi & ~(cellWidth - 1);
        cellCount = ((lastCell - firstCell) >> cellLogWidth) + nanovdb::Coord(1);
        cellMaximum.resize(size_t(cellCount[0]) * cellCount[1] * cellCount[2]);
        const auto accessor = density->getAccessor();
        for (int z = firstCell[2]; z <= lastCell[2]; z += cellWidth) {
            for (int y = firstCell[1]; y <= lastCell[1]; y += cellWidth) {
                for (int x = firstCell[0]; x <= lastCell[0]; x += cellWidth) {
                    const nanovdb::Coord origin(x, y, z);
                    float &maxDensity = cellMaximum[cellIndex(origin)];
                    // Bounding trilinear interpolation requires the vertices of the upper faces.
                    for (int dz = 0; dz <= cellWidth; ++dz)
                        for (int dy = 0; dy <= cellWidth; ++dy)
                            for (int dx = 0; dx <= cellWidth; ++dx) {
                                const auto value =
                                    activeDensity(accessor, origin + nanovdb::Coord(dx, dy, dz));
                                if (!std::isfinite(value) || value < 0 || value > maximum)
                                    throw std::invalid_argument(
                                        "VDB density contradicts its min/max statistics");
                                maxDensity = std::max(maxDensity, value);
                            }
                }
            }
        }
    }

    Grid(const std::filesystem::path &file, const std::string &name)
        : handle(loadDensityGrid(file, name)), density(handle.grid<float>()) {
        if (!density || density->tree().background() != 0 || density->activeVoxelCount() == 0 ||
            !density->hasMinMax())
            throw std::invalid_argument("Expected a nonempty float density grid with zero "
                                        "background and min/max statistics");
        float minimum;
        density->tree().extrema(minimum, maximum);
        if (!std::isfinite(minimum) || !std::isfinite(maximum) || minimum < 0 || maximum < minimum)
            throw std::invalid_argument("Expected finite, nonnegative VDB density values");
        const auto &bounds = density->tree().root().bbox();
        lower = bounds.min().asVec3d() - nanovdb::Vec3d(1);
        upper = bounds.max().asVec3d() + nanovdb::Vec3d(1);
        buildMajorantGrid(bounds.min() - nanovdb::Coord(1), bounds.max() + nanovdb::Coord(1));
    }

    std::pair<double, float> valueAndBound(Point position) const {
        const auto index =
            density->worldToIndex(nanovdb::Vec3d(position.x, position.y, position.z));
        for (int axis = 0; axis < 3; ++axis)
            if (index[axis] <= lower[axis] || index[axis] >= upper[axis])
                return {};
        const auto cell = nanovdb::Coord::Floor(index) & ~(cellWidth - 1);
        return {interpolateDensity(density->getAccessor(), index), cellMaximum[cellIndex(cell)]};
    }

    class DDAIterator {
        const Grid &grid;
        const nanovdb::Vec3d origin, direction;
        double current = 0, last;
        nanovdb::Coord cell, step;
        nanovdb::Vec3d crossing{infinity};

        void updateCrossing(int axis) {
            const double face = double(cell[axis]) + (step[axis] > 0 ? cellWidth : 0);
            crossing[axis] = (face - origin[axis]) / direction[axis];
        }

      public:
        struct Segment {
            double begin, end;
            float densityMajorant;
        };

        DDAIterator(const Grid &grid, const Ray &ray, float limit)
            : grid(grid), origin(grid.density->worldToIndex(
                              nanovdb::Vec3d(ray.origin.x, ray.origin.y, ray.origin.z))),
              direction(grid.density->worldToIndexDir(
                  nanovdb::Vec3d(ray.direction.x, ray.direction.y, ray.direction.z))),
              last(limit) {
            for (int axis = 0; axis < 3; ++axis) {
                if (direction[axis] == 0) {
                    if (origin[axis] < grid.lower[axis] || origin[axis] > grid.upper[axis]) {
                        last = current;
                        return;
                    }
                    continue;
                }
                const double a = (grid.lower[axis] - origin[axis]) / direction[axis];
                const double b = (grid.upper[axis] - origin[axis]) / direction[axis];
                current = std::max(current, std::min(a, b));
                last = std::min(last, std::max(a, b));
            }
            if (current >= last)
                return;

            cell = nanovdb::Coord::Floor(indexPosition(current)) & ~(cellWidth - 1);
            const auto lastCell =
                grid.firstCell + ((grid.cellCount - nanovdb::Coord(1)) << cellLogWidth);
            for (int axis = 0; axis < 3; ++axis) {
                // Rounding at the clipped entry point can put it just outside the grid.
                cell[axis] = std::clamp(cell[axis], grid.firstCell[axis], lastCell[axis]);
                if (direction[axis] != 0) {
                    step[axis] = direction[axis] > 0 ? cellWidth : -cellWidth;
                    updateCrossing(axis);
                }
            }
        }

        // The index-space direction retains the original ray parameterization.
        nanovdb::Vec3d indexPosition(double t) const { return origin + direction * t; }

        std::optional<Segment> next() {
            while (current < last) {
                const double begin = current;
                const double end = std::min({last, crossing[0], crossing[1], crossing[2]});
                const auto segmentCell = cell;
                current = std::max(begin, end);
                if (end < last) {
                    // At edges and corners, advance all axes that cross together.
                    for (int axis = 0; axis < 3; ++axis) {
                        if (crossing[axis] == end) {
                            cell[axis] += step[axis];
                            updateCrossing(axis);
                        }
                    }
                }
                // A ray starting on a cell face can have a zero-length first interval.
                if (begin < end)
                    return Segment{begin, end, grid.cellMaximum[grid.cellIndex(segmentCell)]};
            }
            return std::nullopt;
        }
    };

    void track(const Ray &ray, float limit, double majorantPerDensity, Sampler &rng,
               const std::function<bool(double t, double density, double majorant)> &visit) const {
        if (majorantPerDensity == 0 || limit <= 0 || maximum == 0)
            return;

        DDAIterator segments(*this, ray, limit);
        const auto accessor = density->getAccessor();
        while (const auto segment = segments.next()) {
            const double majorant = majorantPerDensity * segment->densityMajorant;
            if (majorant == 0)
                continue;
            for (double t = segment->begin + sampleTrackingDistance(majorant, rng);
                 t < segment->end; t += sampleTrackingDistance(majorant, rng)) {
                const double localDensity = interpolateDensity(accessor, segments.indexPosition(t));
                if (!visit(t, localDensity, majorant))
                    return;
            }
        }
    }
};

VdbMedium::VdbMedium(const std::filesystem::path &file, const std::string &gridName, RGB mu_t,
                     RGB albedo, std::shared_ptr<const PhaseFunction> phase, double majorantScale)
    : densityGrid(std::make_unique<Grid>(file, gridName)),
      baseCoefficients{mu_t, mu_t * albedo, {}}, scatteringPhase(std::move(phase)),
      majorantPerDensity(majorantScale * mu_t.maxChannel()) {
    if (!mu_t.finite() || mu_t.minChannel() < 0)
        throw std::invalid_argument("Expected nonnegative finite mu_t");
    if (!albedo.finite() || albedo.minChannel() < 0 || albedo.maxChannel() > 1)
        throw std::invalid_argument("Medium albedo must be in [0, 1]");
    if (!scatteringPhase)
        throw std::invalid_argument("A medium needs a phase function");
    if (!std::isfinite(majorantPerDensity) ||
        majorantPerDensity * densityGrid->maximum > std::numeric_limits<float>::max() ||
        majorantScale < 1)
        throw std::invalid_argument("Expected a finite VDB majorant and majorantScale >= 1");
}

VdbMedium::~VdbMedium() = default;

MediumCoefficients VdbMedium::lookup(Point position) const {
    const auto [density, bound] = densityGrid->valueAndBound(position);
    const auto mu_t = baseCoefficients.mu_t * float(density);
    const auto rate = float(majorantPerDensity * bound);
    return {mu_t, baseCoefficients.mu_s * float(density), rate - mu_t};
}

const PhaseFunction &VdbMedium::phase() const {
    return *scatteringPhase;
}

RGB VdbMedium::estimateTransmittance(const Ray &ray, float distance, Sampler &rng,
                                     TransmittanceEstimator estimator) const {
    RGB estimate = RGB::gray(1);
    const auto extinction = baseCoefficients.mu_t.cast<double>();
    densityGrid->track(
        ray, distance, majorantPerDensity, rng, [&](double, double density, double majorant) {
            const RGB64 extinctionRatio = extinction * (density / majorant);
            if (estimator == TransmittanceEstimator::TrackLength) {
                // A channel survives exactly when its first accepted collision is beyond the
                // segment.
                const double u = rng.next();
                estimate *=
                    extinctionRatio.map([u](double ratio) { return u >= ratio; }).cast<float>();
            } else {
                estimate *= (1.0 - extinctionRatio).cast<float>();
            }
            return estimate.maxChannel() > 0;
        });
    return estimate;
}

FreeFlightRecord VdbMedium::sampleFreeFlight(const Ray &ray, float limit, Sampler &rng) const {
    FreeFlightRecord flight{limit, RGB::gray(1), false};
    const auto extinction = baseCoefficients.mu_t.cast<double>();
    const auto scattering = baseCoefficients.mu_s.cast<double>();
    const double meanExtinction = extinction.mean();
    densityGrid->track(
        ray, limit, majorantPerDensity, rng, [&](double t, double density, double majorant) {
            const double densityOverMajorant = density / majorant;
            if (densityOverMajorant == 0)
                return true;
            const double realProbability = meanExtinction * densityOverMajorant;
            // Sample a shared real/null event and weight each RGB coefficient by its proposal.
            // For gray extinction the real branch reduces to albedo and the null weight is one.
            if (rng.next() < realProbability) {
                const double weight = densityOverMajorant / realProbability;
                flight.weight *= (scattering * weight).cast<float>();
                flight.distance = float(t);
                flight.scattered = true;
                return false;
            }
            const double nullProbability = 1 - realProbability;
            flight.weight *=
                ((1.0 - extinction * densityOverMajorant) / nullProbability).cast<float>();
            return flight.weight.maxChannel() > 0;
        });
    return flight;
}

} // namespace lux
