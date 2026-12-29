#pragma once

#include <QJsonArray>
#include <QSize>

#include <array>
#include <cstddef>
#include <vector>

// Shapes of one moment: any number of closed or open cubic Bézier curves with
// any number of points. Pure data; positions are 0..1 of the picture (y down),
// handles are offsets from their point. Over time: RotoShape.
struct BezierPoint {
    float x = 0.0F;
    float y = 0.0F;
    float inX = 0.0F;
    float inY = 0.0F;
    float outX = 0.0F;
    float outY = 0.0F;
    // Broken: the two handles move independently. Else they stay in line.
    bool broken = false;
    // How far the edge runs out here beyond the feather of the node, share of
    // the picture's height.
    float feather = 0.0F;
    bool follow = false; // bound to the tracker of the node

    bool operator==(const BezierPoint& other) const {
        return x == other.x && y == other.y && inX == other.inX && inY == other.inY &&
               outX == other.outX && outY == other.outY && broken == other.broken && feather == other.feather &&
               follow == other.follow;
    }
};

// How a shape combines with the shapes before it.
enum class ShapeCombine : int { Add = 0, Subtract = 1, Intersect = 2 };

struct BezierShape {
    std::vector<BezierPoint> points;
    bool closed = true; // open: a stroke of the node's Open Path Width
    ShapeCombine combine = ShapeCombine::Add;

    int segmentCount() const noexcept {
        const int n = static_cast<int>(points.size());
        return n < 2 ? 0 : closed ? n : n - 1;
    }
    bool operator==(const BezierShape& other) const {
        return points == other.points && closed == other.closed && combine == other.combine;
    }
};

class BezierPath final {
public:
    using Vertex = std::array<float, 2>;

    std::vector<BezierShape> shapes;

    // One closed four-point circle-like shape (the default of a new node).
    static BezierPath ellipse(float cx = 0.5F, float cy = 0.5F, float rx = 0.3F, float ry = 0.3F);

    // The curve of `shape` as a polyline (0..1), subdivided until it is
    // within `tolerance` px of the curve on a picture of `size`. A closed
    // shape repeats its first vertex at the end. `feather`: that of every
    // vertex.
    std::vector<Vertex> flatten(std::size_t shape, const QSize& size, float tolerance = 0.1F,
                                std::vector<float>* feather = nullptr) const;

    // Position on segment `segment` of `shape` at t = 0..1.
    Vertex pointAt(std::size_t shape, int segment, float t) const;
    // Splits a segment without changing the curve; returns the new point's
    // index, or -1.
    int insertPoint(std::size_t shape, int segment, float t);
    // Removes a point; a shape with fewer than two points goes with it.
    bool removePoint(std::size_t shape, std::size_t point);
    // Sets a handle (offset from the point). Unless the point is broken the
    // other handle follows the direction and keeps its length, measured in
    // pixels of `size`.
    bool setHandle(std::size_t shape, std::size_t point, bool out, float dx, float dy,
                   const QSize& size);

    // [[x, y, inX, inY, outX, outY, broken, feather, follow], ...]
    static QJsonArray pointsToJson(const std::vector<BezierPoint>& points);
    // Empty if a value is no number.
    static std::vector<BezierPoint> pointsFromJson(const QJsonArray& array);
    // Projects before the Roto node: [{"closed", "combine", "points"}, ...]
    static BezierPath fromJson(const QJsonArray& array);

    bool operator==(const BezierPath& other) const { return shapes == other.shapes; }
    bool operator!=(const BezierPath& other) const { return !(*this == other); }

private:
    std::array<Vertex, 4> controls(const BezierShape& shape, int segment) const;
};
