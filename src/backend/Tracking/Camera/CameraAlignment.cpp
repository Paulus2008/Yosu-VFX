#include "CameraAlignment.h"

#include "CameraGeometry.h"
#include "EpipolarGeometry.h"

#include <QCoreApplication>

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>

namespace {

using namespace CameraGeometry;

QString tr(const char* text) {
    return QCoreApplication::translate("CameraAlignment", text);
}

struct Plane {
    V3 point;
    V3 normal;
};

double median(std::vector<double> values) {
    if (values.empty()) {
        return 0.0;
    }
    std::nth_element(values.begin(), values.begin() + static_cast<long>(values.size() / 2), values.end());
    return values[values.size() / 2];
}

// Least-squares plane of `points` (smallest eigenvector of the covariance).
std::optional<Plane> fitPlane(const std::vector<V3>& points) {
    if (points.size() < 3) {
        return std::nullopt;
    }
    V3 centroid;
    for (const V3& p : points) {
        centroid = centroid + p;
    }
    centroid = centroid * (1.0 / static_cast<double>(points.size()));
    std::vector<double> covariance(9, 0.0);
    for (const V3& p : points) {
        const V3 d = p - centroid;
        for (int a = 0; a < 3; ++a) {
            for (int b = 0; b < 3; ++b) {
                covariance[static_cast<std::size_t>(a * 3 + b)] += d[a] * d[b];
            }
        }
    }
    std::vector<double> values;
    std::vector<double> vectors;
    symmetricEigen(3, covariance, &values, &vectors);
    // A line or a point is no plane.
    if (!(values[1] > 1e-9 * std::max(1e-300, values[2]))) {
        return std::nullopt;
    }
    return Plane{centroid, normalized(V3{vectors[0], vectors[1], vectors[2]})};
}

std::optional<Plane> dominantPlane(const std::vector<V3>& points, double threshold, const V3& up) {
    const int n = static_cast<int>(points.size());
    if (n < 8) {
        return std::nullopt;
    }
    // RANSAC; a plane facing the camera's up (a floor, not a wall) counts
    // four times, so "ground" is the dominant roughly horizontal plane.
    EpipolarGeometry::Random random(0x5EEDULL + static_cast<std::uint64_t>(n));
    double bestScore = 0.0;
    int bestCount = 0;
    Plane best;
    for (int iteration = 0; iteration < 400; ++iteration) {
        const V3& a = points[static_cast<std::size_t>(random.below(n))];
        const V3& b = points[static_cast<std::size_t>(random.below(n))];
        const V3& c = points[static_cast<std::size_t>(random.below(n))];
        const V3 normal = cross(b - a, c - a);
        if (norm(normal) < 1e-12) {
            continue;
        }
        const Plane plane{a, normalized(normal)};
        int count = 0;
        for (const V3& p : points) {
            count += std::abs(dot(p - plane.point, plane.normal)) < threshold ? 1 : 0;
        }
        const double score = count * (std::abs(dot(plane.normal, up)) > 0.6 ? 4.0 : 1.0);
        if (score > bestScore) {
            bestScore = score;
            bestCount = count;
            best = plane;
        }
    }
    if (bestCount < std::max(8, n / 10)) {
        return std::nullopt;
    }
    // Least squares on the inliers, tightening the band.
    std::optional<Plane> plane = best;
    for (const double band : {1.0, 0.5, 0.35}) {
        std::vector<V3> inliers;
        for (const V3& p : points) {
            if (std::abs(dot(p - plane->point, plane->normal)) < band * threshold) {
                inliers.push_back(p);
            }
        }
        const std::optional<Plane> refit = fitPlane(inliers);
        if (!refit || inliers.size() < 8) {
            break;
        }
        plane = refit;
    }
    return plane;
}

// The median of each coordinate: a few stray points do not move it.
V3 middleOf(const std::vector<V3>& points) {
    std::array<std::vector<double>, 3> axes;
    for (const V3& p : points) {
        for (int axis = 0; axis < 3; ++axis) {
            axes[static_cast<std::size_t>(axis)].push_back(p[axis]);
        }
    }
    return {median(std::move(axes[0])), median(std::move(axes[1])), median(std::move(axes[2]))};
}

V3 positionOf(const CameraTrackPoint& point) {
    return {point.position[0], point.position[1], point.position[2]};
}

} // namespace

CameraTrackData alignCameraTrack(const CameraTrackData& raw, const CameraAlignSettings& settings, QStringList* notes) {
    CameraTrackData aligned = raw;
    const auto note = [notes](const QString& text) {
        if (notes && !notes->contains(text)) {
            notes->append(text);
        }
    };
    for (const CameraTrackSegment& segment : raw.segments) {
        if (!segment.solved) {
            continue;
        }
        // The segment's first solved camera and its points.
        const CameraTrackFrame* first = nullptr;
        for (std::int64_t f = segment.first; f <= segment.last && !first; ++f) {
            first = raw.solvedAt(f);
        }
        if (!first) {
            continue;
        }
        const std::int32_t id = first->segment;
        std::vector<V3> points;
        for (const CameraTrackPoint& point : raw.points) {
            if (point.segment == id) {
                points.push_back(positionOf(point));
            }
        }
        const auto marked = [&](std::int32_t pointId) -> std::optional<V3> {
            if (pointId < 0) {
                return std::nullopt;
            }
            const CameraTrackPoint* point = raw.point(pointId);
            if (!point || point->segment != id) {
                note(tr("Point %1 is not part of the segment at frame %2.").arg(pointId).arg(segment.first));
                return std::nullopt;
            }
            return positionOf(*point);
        };
        const M3 r0 = rotationOf(*first);
        const V3 c0 = CameraGeometry::positionOf(*first);
        std::vector<double> depths;
        for (const V3& p : points) {
            depths.push_back(norm(p - c0));
        }
        const double depth = median(depths);

        // Up and the ground plane.
        std::optional<Plane> ground;
        if (!segment.nodal && settings.ground == CameraGroundMode::Auto) {
            ground = dominantPlane(points, 0.01 * std::max(depth, 1e-9), r0.column(1));
            if (!ground) {
                note(tr("No dominant ground plane in the segment at frame %1: its camera keeps its own up.")
                         .arg(segment.first));
            }
        } else if (!segment.nodal && settings.ground == CameraGroundMode::Points) {
            const auto a = marked(settings.groundPoints[0]);
            const auto b = marked(settings.groundPoints[1]);
            const auto c = marked(settings.groundPoints[2]);
            if (a && b && c && norm(cross(*b - *a, *c - *a)) > 1e-12) {
                ground = Plane{*a, normalized(cross(*b - *a, *c - *a))};
            } else {
                note(tr("Ground points A, B and C must be three different points of one segment."));
            }
        }
        V3 up = r0.column(1);
        if (ground) {
            if (dot(ground->normal, c0 - ground->point) < 0.0) {
                ground->normal = -ground->normal;
            }
            up = ground->normal;
        }
        const double height = ground ? dot(c0 - ground->point, up) : 0.0;
        const auto foot = [&](const V3& p) { return ground ? p - up * dot(p - ground->point, up) : p; };

        // Origin.
        V3 origin = ground ? foot(c0) : c0;
        if (settings.object) {
            origin = middleOf(points);
        } else if (segment.nodal) {
            origin = c0 - up * settings.cameraHeight;
        }
        if (const auto point = marked(settings.origin)) {
            origin = foot(*point);
        }
        // Axis.
        V3 axis = r0.column(0);
        if (const auto point = marked(settings.axis)) {
            axis = *point - origin;
        }
        axis = axis - up * dot(axis, up);
        if (norm(axis) < 1e-9) {
            axis = std::abs(up.x) < 0.9 ? cross(up, V3{1, 0, 0}) : cross(up, V3{0, 1, 0});
            axis = cross(axis, up);
        }
        const V3 x = normalized(axis);
        const V3 y = normalized(up);
        const V3 z = cross(x, y);
        M3 world;
        world.m = {x.x, x.y, x.z, y.x, y.y, y.z, z.x, z.y, z.z};
        // Scale.
        double scale = 1.0;
        const auto a = marked(settings.scaleA);
        const auto b = marked(settings.scaleB);
        if (a && b && norm(*a - *b) > 1e-12) {
            scale = settings.scaleDistance / norm(*a - *b);
        } else if (settings.object) {
            const double distance = norm(origin - c0);
            scale = distance > 1e-12 ? settings.objectDistance / distance : 1.0;
        } else if (segment.nodal) {
            scale = 1.0;
        } else if (ground && height > 1e-9) {
            scale = settings.cameraHeight / height;
        } else if (depth > 1e-12) {
            scale = 10.0 / depth;
        }
        // Apply.
        for (CameraTrackFrame& frame : aligned.frames) {
            if (frame.frame < segment.first || frame.frame > segment.last || !frame.solved()) {
                continue;
            }
            const V3 position = world * (CameraGeometry::positionOf(frame) - origin) * scale;
            frame.position = {position.x, position.y, position.z};
            frame.rotation = (world * rotationOf(frame)).m;
        }
        for (CameraTrackPoint& point : aligned.points) {
            if (point.segment == id) {
                const V3 position = world * (positionOf(point) - origin) * scale;
                point.position = {position.x, position.y, position.z};
            }
        }
    }
    return aligned;
}
