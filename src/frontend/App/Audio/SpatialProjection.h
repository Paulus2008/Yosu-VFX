#pragma once

#include "backend/Audio/Spatial/SpatialTrack.h"

#include <QPointF>
#include <QSizeF>

#include <algorithm>
#include <cmath>
#include <optional>

// Room coordinates (SpatialPosition) to widget pixels and back, for both
// views of the SpatialViewport. Plain data and math: the widget draws and the
// tests aim with the same functions.
struct SpatialProjection {
    static constexpr double Pi = 3.14159265358979323846;
    // Middle of the room the camera looks at, and how far it stands away.
    static constexpr double TargetHeight = 0.3;
    static constexpr double MinimumPitch = 8.0;
    static constexpr double MaximumPitch = 89.0;

    QSizeF size;
    bool perspective = false; // false: from above, front up
    double yaw = 25.0;        // degrees around the vertical axis
    double pitch = 32.0;      // degrees above the floor
    double distance = 4.2;    // of the camera, in room units

    struct Point {
        QPointF pixel;
        double scale = 1.0; // pixels per room unit there
        double depth = 0.0; // larger = further away
    };

    // Pixels per room unit at the target.
    double unit() const {
        return std::max(1.0, std::min(size.width(), size.height()) * (perspective ? 0.5 : 0.42));
    }

    Point project(double x, double y, double z) const {
        const QPointF centre(size.width() / 2.0, size.height() / 2.0);
        if (!perspective) {
            return {centre + QPointF(x, -y) * unit(), unit(), -z};
        }
        const double turn = yaw * Pi / 180.0;
        const double tilt = pitch * Pi / 180.0;
        const double side = x * std::cos(turn) - y * std::sin(turn);
        const double ahead = x * std::sin(turn) + y * std::cos(turn);
        const double height = z - TargetHeight;
        const double up = height * std::cos(tilt) + ahead * std::sin(tilt);
        const double depth =
            std::max(0.1, distance + ahead * std::cos(tilt) - height * std::sin(tilt));
        const double scale = unit() * ReferenceDistance / depth;
        return {centre + QPointF(side, -up) * scale, scale, depth};
    }
    Point project(const SpatialPosition& position) const {
        return project(position.x, position.y, position.z);
    }

    // The point of the horizontal plane at height `z` under `pixel` (x and y
    // of the result); none where the view ray misses it.
    std::optional<QPointF> floorPoint(const QPointF& pixel, double z) const {
        const QPointF offset = pixel - QPointF(size.width() / 2.0, size.height() / 2.0);
        if (!perspective) {
            return QPointF(offset.x(), -offset.y()) / unit();
        }
        const double turn = yaw * Pi / 180.0;
        const double tilt = pitch * Pi / 180.0;
        const double right = offset.x() / (unit() * ReferenceDistance);
        const double up = -offset.y() / (unit() * ReferenceDistance);
        const double fall = up * std::cos(tilt) - std::sin(tilt);
        if (fall > -1e-3) {
            return std::nullopt; // at or above the horizon
        }
        const double depth = (z - TargetHeight - distance * std::sin(tilt)) / fall;
        if (depth <= 0.0) {
            return std::nullopt;
        }
        const double side = right * depth;
        const double ahead = up * depth * std::sin(tilt) + (depth - distance) * std::cos(tilt);
        return QPointF(side * std::cos(turn) + ahead * std::sin(turn),
                       ahead * std::cos(turn) - side * std::sin(turn));
    }

    // Height gained by moving `pixels` up on screen at `position`.
    double heightFor(double pixels, const SpatialPosition& position) const {
        return pixels / (project(position).scale * std::max(0.2, std::cos(pitch * Pi / 180.0)));
    }

    void orbit(double yawDelta, double pitchDelta) {
        yaw = std::remainder(yaw + yawDelta, 360.0);
        pitch = std::clamp(pitch + pitchDelta, MinimumPitch, MaximumPitch);
    }
    void zoom(double steps) { distance = std::clamp(distance * std::pow(0.9, steps), 2.0, 12.0); }

private:
    static constexpr double ReferenceDistance = 3.6;
};
