#include "blackbody.hpp"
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
        return std::lerp(double(activeVoxelValue(accessor, base + nanovdb::Coord(0, y, z))),
                         double(activeVoxelValue(accessor, base + nanovdb::Coord(1, y, z))),
                         fraction[0]);
    };
    return std::lerp(std::lerp(alongX(0, 0), alongX(1, 0), fraction[1]),
                     std::lerp(alongX(0, 1), alongX(1, 1), fraction[1]), fraction[2]);
}

class DDAIterator {
    const int cellWidth;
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
        nanovdb::Coord cell;
    };

    DDAIterator(const nanovdb::FloatGrid &grid, const Ray &ray, float limit, nanovdb::Vec3d lower,
                nanovdb::Vec3d upper, nanovdb::Coord firstCell, nanovdb::Coord lastCell,
                int cellWidth)
        : cellWidth(cellWidth),
          origin(grid.worldToIndex(nanovdb::Vec3d(ray.origin.x, ray.origin.y, ray.origin.z))),
          direction(grid.worldToIndexDir(
              nanovdb::Vec3d(ray.direction.x, ray.direction.y, ray.direction.z))),
          current(ray.minimum), last(limit) {
        for (int axis = 0; axis < 3; ++axis) {
            if (direction[axis] == 0) {
                if (origin[axis] < lower[axis] || origin[axis] > upper[axis]) {
                    last = current;
                    return;
                }
                continue;
            }
            const double a = (lower[axis] - origin[axis]) / direction[axis];
            const double b = (upper[axis] - origin[axis]) / direction[axis];
            current = std::max(current, std::min(a, b));
            last = std::min(last, std::max(a, b));
        }
        if (current >= last)
            return;

        const auto relative = nanovdb::Coord::Floor(indexPosition(current)) - firstCell;
        cell = firstCell + (relative & ~(cellWidth - 1));
        for (int axis = 0; axis < 3; ++axis) {
            // Rounding at the clipped entry point can put it just outside the grid.
            cell[axis] = std::clamp(cell[axis], firstCell[axis], lastCell[axis]);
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
                return Segment{begin, end, segmentCell};
        }
        return std::nullopt;
    }
};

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
                                    activeVoxelValue(accessor, origin + nanovdb::Coord(dx, dy, dz));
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
        : handle(loadFloatGrid(file, name)), density(handle.grid<float>()) {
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

    void track(const Ray &ray, float limit, double majorantPerDensity, Sampler &rng,
               const std::function<bool(double t, double density, double majorant)> &visit,
               const std::function<void(double, double)> &visitLine = {}) const {
        if ((majorantPerDensity == 0 && !visitLine) || limit <= 0 || maximum == 0)
            return;

        const auto lastCell = firstCell + ((cellCount - nanovdb::Coord(1)) << cellLogWidth);
        DDAIterator segments(*density, ray, limit, lower, upper, firstCell, lastCell, cellWidth);
        const auto accessor = density->getAccessor();
        while (const auto segment = segments.next()) {
            const double bound = cellMaximum[cellIndex(segment->cell)];
            if (bound == 0)
                continue;
            const double majorant = majorantPerDensity * bound;
            if (majorant == 0) {
                visitLine(segment->begin, segment->end);
                continue;
            }
            double previous = segment->begin;
            for (double t = previous + sampleTrackingDistance(majorant, rng); t < segment->end;
                 t += sampleTrackingDistance(majorant, rng)) {
                if (visitLine && t > previous)
                    visitLine(previous, t);
                const double localDensity = interpolateDensity(accessor, segments.indexPosition(t));
                if (!visit(t, localDensity, majorant))
                    return;
                previous = t;
            }
            if (visitLine && previous < segment->end)
                visitLine(previous, segment->end);
        }
    }
};

struct VdbMedium::TemperatureGrid {
    nanovdb::GridHandle<> handle;
    const nanovdb::FloatGrid *grid;
    TemperatureEmission settings;
    static constexpr int cellLogWidth = 2;
    static constexpr int cellWidth = 1 << cellLogWidth;
    nanovdb::Coord lower, upper, cellCount;
    std::vector<double> cumulativeMass;
    double cellVolume = 0;

    size_t cellIndex(nanovdb::Coord coord) const {
        const auto cell = (coord - lower) >> cellLogWidth;
        return (size_t(cell[2]) * cellCount[1] + cell[1]) * cellCount[0] + cell[0];
    }

    TemperatureGrid(const std::filesystem::path &file, TemperatureEmission config,
                    const Grid &density, RGB mu_e)
        : handle(loadFloatGrid(file, config.grid)), grid(handle.grid<float>()),
          settings(std::move(config)) {
        if (!grid || grid->tree().background() != 0 || !grid->hasMinMax() ||
            grid->activeVoxelCount() == 0)
            throw std::invalid_argument(
                "Expected a float temperature grid with zero background and statistics");
        if (!std::isfinite(settings.scale) || settings.scale <= 0 ||
            !std::isfinite(settings.offset) || settings.offset < 0 ||
            !std::isfinite(settings.radianceScale) || settings.radianceScale < 0)
            throw std::invalid_argument(
                "Invalid volume temperature scale, offset or radiance scale");
        float minimum, maximum;
        grid->tree().extrema(minimum, maximum);
        if (!std::isfinite(minimum) || !std::isfinite(maximum) ||
            !std::isfinite((maximum - settings.offset) * settings.scale))
            throw std::invalid_argument("Expected finite volume temperatures");

        const auto bounds = grid->indexBBox();
        lower = bounds.min() - nanovdb::Coord(1);
        cellCount =
            ((bounds.max() + nanovdb::Coord(1) - lower) >> cellLogWidth) + nanovdb::Coord(1);
        upper = lower + (cellCount << cellLogWidth);
        // An affine grid has the same world volume for every cell, even with shear.
        const auto &map = grid->map();
        const auto dx = map.applyJacobian(nanovdb::Vec3d(cellWidth, 0, 0));
        const auto dy = map.applyJacobian(nanovdb::Vec3d(0, cellWidth, 0));
        const auto dz = map.applyJacobian(nanovdb::Vec3d(0, 0, cellWidth));
        cellVolume = std::abs(dx.dot(dy.cross(dz)));
        if (!std::isfinite(cellVolume) || cellVolume <= 0)
            throw std::invalid_argument("Expected an invertible temperature grid transform");
        const auto accessor = grid->getAccessor();
        double total = 0;
        for (int z = lower[2]; z < upper[2]; z += cellWidth)
            for (int y = lower[1]; y < upper[1]; y += cellWidth)
                for (int x = lower[0]; x < upper[0]; x += cellWidth) {
                    const nanovdb::Coord origin(x, y, z);
                    float hottest = 0;
                    for (int k = 0; k <= cellWidth; ++k)
                        for (int j = 0; j <= cellWidth; ++j)
                            for (int i = 0; i <= cellWidth; ++i)
                                hottest = std::max(
                                    hottest,
                                    activeVoxelValue(accessor, origin + nanovdb::Coord(i, j, k)));
                    const double peakKelvin = (hottest - settings.offset) * settings.scale;
                    if (peakKelvin > 100 && mu_e.maxChannel() > 0) {
                        // Average eight source samples for the piecewise-constant proposal.
                        double importance = 0;
                        for (double dz : {1., 3.})
                            for (double dy : {1., 3.})
                                for (double dx : {1., 3.}) {
                                    const auto index =
                                        origin.asVec3d() + nanovdb::Vec3d(dx, dy, dz);
                                    const auto world = grid->indexToWorld(index);
                                    const Point point{float(world[0]), float(world[1]),
                                                      float(world[2])};
                                    const auto [localDensity, bound] = density.valueAndBound(point);
                                    const double temp = interpolateDensity(accessor, index);
                                    const RGB blackbody =
                                        blackbodyRGB((temp - settings.offset) * settings.scale);
                                    importance += localDensity *
                                                  std::max(0.f, (blackbody * mu_e).maxChannel());
                                }
                        // A hot corner can lie between the samples. Keep support there.
                        const double peak = blackbodyRGB(peakKelvin).maxChannel();
                        const double floor = 1e-3 * peak * mu_e.maxChannel() * density.maximum;
                        total += std::max({1e-12, importance / 8, floor});
                    }
                    cumulativeMass.push_back(total);
                }
    }

    bool emits() const { return cumulativeMass.back() > 0 && settings.radianceScale > 0; }

    Point samplePosition(Sampler &rng) const {
        const auto entry = std::upper_bound(cumulativeMass.begin(), cumulativeMass.end(),
                                            double(rng.next()) * cumulativeMass.back());
        const size_t index = size_t(entry - cumulativeMass.begin());
        const size_t xy = size_t(cellCount[0]) * cellCount[1];
        const nanovdb::Coord cell(int(index % cellCount[0]),
                                  int(index / cellCount[0] % cellCount[1]), int(index / xy));
        const auto corner = (lower + (cell << cellLogWidth)).asVec3d();
        const nanovdb::Vec3d jitter(rng.next(), rng.next(), rng.next());
        const auto position = grid->indexToWorld(corner + cellWidth * jitter);
        return {float(position[0]), float(position[1]), float(position[2])};
    }

    double cellPdf(nanovdb::Coord coord) const {
        const size_t cell = cellIndex(coord);
        const double mass = cumulativeMass[cell] - (cell > 0 ? cumulativeMass[cell - 1] : 0);
        return mass / (cumulativeMass.back() * cellVolume);
    }

    double positionPdf(Point p) const {
        const auto index = grid->worldToIndex(nanovdb::Vec3d(p.x, p.y, p.z));
        for (int axis = 0; axis < 3; ++axis)
            if (index[axis] < lower[axis] || index[axis] >= upper[axis])
                return 0;
        return cellPdf(nanovdb::Coord::Floor(index));
    }

    std::optional<std::pair<double, double>> interval(const Ray &ray) const {
        const auto origin =
            grid->worldToIndex(nanovdb::Vec3d(ray.origin.x, ray.origin.y, ray.origin.z));
        const auto direction = grid->map().applyInverseJacobian(
            nanovdb::Vec3d(ray.direction.x, ray.direction.y, ray.direction.z));
        double near = ray.minimum, far = ray.limit;
        for (int axis = 0; axis < 3; ++axis) {
            if (direction[axis] == 0) {
                if (origin[axis] < lower[axis] || origin[axis] >= upper[axis])
                    return std::nullopt;
                continue;
            }
            const double a = (lower[axis] - origin[axis]) / direction[axis];
            const double b = (upper[axis] - origin[axis]) / direction[axis];
            near = std::max(near, std::min(a, b));
            far = std::min(far, std::max(a, b));
        }
        if (near >= far)
            return std::nullopt;
        return std::pair{near, far};
    }

    double directionPdf(const Ray &ray) const {
        DDAIterator cells(*grid, ray, ray.limit, lower.asVec3d(), upper.asVec3d(), lower,
                          upper - nanovdb::Coord(cellWidth), cellWidth);
        double pdf = 0;
        while (const auto cell = cells.next()) {
            const auto [begin, end, coord] = *cell;
            // Each cell has constant volume PDF. Integrate the r² Jacobian exactly.
            pdf += cellPdf(coord) * (end - begin) * (end * end + end * begin + begin * begin) / 3;
        }
        return pdf;
    }

    RGB radiance(Point p) const {
        const auto index = grid->worldToIndex(nanovdb::Vec3d(p.x, p.y, p.z));
        if (!grid->indexBBox().expandBy(1).isInside(nanovdb::Coord::Floor(index)))
            return {};
        const double value = interpolateDensity(grid->getAccessor(), index);
        return blackbodyRGB((value - settings.offset) * settings.scale) * settings.radianceScale;
    }
};

VdbMedium::VdbMedium(const std::filesystem::path &file, const std::string &gridName, RGB mu_t,
                     RGB albedo, std::shared_ptr<const PhaseFunction> phase, double majorantScale,
                     std::optional<TemperatureEmission> temperature)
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
    if (temperature) {
        emissionCoefficient =
            temperature->mu_e.value_or(baseCoefficients.mu_t - baseCoefficients.mu_s);
        if (!emissionCoefficient.finite() || emissionCoefficient.minChannel() < 0 ||
            double(emissionCoefficient.maxChannel()) * densityGrid->maximum >
                std::numeric_limits<float>::max())
            throw std::invalid_argument("Expected nonnegative finite mu_e");
        temperatureGrid = std::make_unique<TemperatureGrid>(file, std::move(*temperature),
                                                            *densityGrid, emissionCoefficient);
    }
}

VdbMedium::~VdbMedium() = default;

bool VdbMedium::emits() const {
    return temperatureGrid && temperatureGrid->emits() && emissionCoefficient.maxChannel() > 0 &&
           densityGrid->maximum > 0;
}

RGB VdbMedium::emission(Point position) const {
    if (!temperatureGrid)
        return {};
    const auto [density, bound] = densityGrid->valueAndBound(position);
    return temperatureGrid->radiance(position) * emissionCoefficient * float(density);
}

Point VdbMedium::sampleEmissionPosition(Sampler &rng) const {
    return emits() ? temperatureGrid->samplePosition(rng) : Point{};
}

double VdbMedium::emissionPositionPdf(Point position) const {
    return emits() ? temperatureGrid->positionPdf(position) : 0;
}

std::optional<std::pair<double, double>> VdbMedium::emissionInterval(const Ray &ray) const {
    return emits() ? temperatureGrid->interval(ray) : std::nullopt;
}

double VdbMedium::emissionDirectionPdf(const Ray &ray) const {
    return emits() ? temperatureGrid->directionPdf(ray) : 0;
}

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

FreeFlightRecord VdbMedium::sampleFreeFlight(const Ray &ray, float limit, Sampler &rng,
                                             FlightEmission emissionMethod) const {
    FreeFlightRecord flight{limit, RGB::gray(1), false};
    const auto extinction = baseCoefficients.mu_t.cast<double>();
    const auto scattering = baseCoefficients.mu_s.cast<double>();
    const double meanExtinction = extinction.mean();
    const auto sourceCoefficient = emissionCoefficient.cast<double>();
    const bool accumulatePoint = emissionMethod == FlightEmission::Point && emits();
    const double trackingRate =
        accumulatePoint ? std::max(majorantPerDensity, double(emissionCoefficient.maxChannel()))
                        : majorantPerDensity;
    std::function<void(double, double)> integrateLine;
    double splitDistance = infinity;
    if (emissionMethod == FlightEmission::Line && emits()) {
        const auto bounds = temperatureGrid->interval({ray.origin, ray.direction, limit});
        if (bounds) {
            // Simon et al., Eq. 14: split emission into a line term weighted by T and a
            // collision term weighted by 1 - T. An independent flight supplies a binary
            // estimate of T and allows the line term to stop as soon as either flight ends.
            densityGrid->track(ray, float(bounds->second), majorantPerDensity, rng,
                               [&](double t, double density, double majorant) {
                                   if (rng.next() >= meanExtinction * density / majorant)
                                       return true;
                                   splitDistance = t;
                                   return false;
                               });
            const auto [near, far] = *bounds;
            integrateLine = [&, near, far](double begin, double end) {
                begin = std::max(begin, near);
                end = std::min({end, splitDistance, far});
                if (begin >= end)
                    return;

                const float distance = float(std::lerp(begin, end, double(rng.next())));
                flight.emission += flight.weight * emission(ray.at(distance)) * float(end - begin);
            };
        }
    }
    densityGrid->track(
        ray, limit, trackingRate, rng,
        [&](double t, double density, double majorant) {
            const double densityOverMajorant = density / majorant;
            if (densityOverMajorant == 0)
                return true;
            // A Poisson candidate represents a line-integral sample with weight 1 / majorant.
            // Its source contribution uses the throughput before the real/null event decision.
            if (accumulatePoint) {
                const RGB radiance = temperatureGrid->radiance(ray.at(float(t)));
                flight.emission += flight.weight * radiance *
                                   (sourceCoefficient * densityOverMajorant).cast<float>();
            }
            const double realProbability = meanExtinction * densityOverMajorant;
            // Sample a shared real/null event and weight each RGB coefficient by its proposal.
            // For gray extinction the real branch reduces to albedo and the null weight is one.
            if (rng.next() < realProbability) {
                const double weight = densityOverMajorant / realProbability;
                if (t >= splitDistance) {
                    const auto radiance = temperatureGrid->radiance(ray.at(float(t)));
                    flight.emission +=
                        flight.weight * radiance * (sourceCoefficient * weight).cast<float>();
                }
                flight.weight *= (scattering * weight).cast<float>();
                flight.distance = float(t);
                flight.scattered = true;
                return false;
            }
            const double nullProbability = 1 - realProbability;
            flight.weight *=
                ((1.0 - extinction * densityOverMajorant) / nullProbability).cast<float>();
            return flight.weight.maxChannel() > 0;
        },
        integrateLine);
    return flight;
}

} // namespace lux
