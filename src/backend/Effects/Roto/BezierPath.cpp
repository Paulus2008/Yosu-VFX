#include "BezierPath.h"

#include <QJsonObject>

#include <algorithm>
#include <cmath>

namespace {

using Vertex = BezierPath::Vertex;

constexpr int MaximumDepth = 10; // at most 1024 edges per segment

Vertex middle(const Vertex& a, const Vertex& b) {
    return {(a[0] + b[0]) * 0.5F, (a[1] + b[1]) * 0.5F};
}

Vertex lerp(const Vertex& a, const Vertex& b, float t) {
    return {a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t};
}

// Distance of `p` from the segment a-b, in pixels.
float distanceTo(const Vertex& p, const Vertex& a, const Vertex& b, float w, float h) {
    const float ex = (b[0] - a[0]) * w;
    const float ey = (b[1] - a[1]) * h;
    const float px = (p[0] - a[0]) * w;
    const float py = (p[1] - a[1]) * h;
    const float t = std::clamp((px * ex + py * ey) / std::max(ex * ex + ey * ey, 1e-12F), 0.0F, 1.0F);
    return std::hypot(px - ex * t, py - ey * t);
}

// De Casteljau: the control points hug the curve, so once both lie within
// the tolerance of the chord, the chord does as well.
void subdivide(const std::array<Vertex, 4>& c, float w, float h, float tolerance, int depth,
               std::vector<Vertex>* out) {
    if (depth >= MaximumDepth || (distanceTo(c[1], c[0], c[3], w, h) <= tolerance &&
                                  distanceTo(c[2], c[0], c[3], w, h) <= tolerance)) {
        out->push_back(c[3]);
        return;
    }
    const Vertex ab = middle(c[0], c[1]);
    const Vertex bc = middle(c[1], c[2]);
    const Vertex cd = middle(c[2], c[3]);
    const Vertex abc = middle(ab, bc);
    const Vertex bcd = middle(bc, cd);
    const Vertex centre = middle(abc, bcd);
    subdivide({c[0], ab, abc, centre}, w, h, tolerance, depth + 1, out);
    subdivide({centre, bcd, cd, c[3]}, w, h, tolerance, depth + 1, out);
}

} // namespace

BezierPath BezierPath::ellipse(float cx, float cy, float rx, float ry) {
    constexpr float K = 0.5522847498F; // handle length of a quarter circle
    BezierShape shape;
    shape.points = {{cx, cy - ry, -K * rx, 0.0F, K * rx, 0.0F},
                    {cx + rx, cy, 0.0F, -K * ry, 0.0F, K * ry},
                    {cx, cy + ry, K * rx, 0.0F, -K * rx, 0.0F},
                    {cx - rx, cy, 0.0F, K * ry, 0.0F, -K * ry}};
    BezierPath path;
    path.shapes.push_back(std::move(shape));
    return path;
}

std::array<Vertex, 4> BezierPath::controls(const BezierShape& shape, int segment) const {
    const std::size_t n = shape.points.size();
    const BezierPoint& a = shape.points[static_cast<std::size_t>(segment) % n];
    const BezierPoint& b = shape.points[(static_cast<std::size_t>(segment) + 1) % n];
    return {Vertex{a.x, a.y}, Vertex{a.x + a.outX, a.y + a.outY}, Vertex{b.x + b.inX, b.y + b.inY},
            Vertex{b.x, b.y}};
}

std::vector<Vertex> BezierPath::flatten(std::size_t shape, const QSize& size, float tolerance, std::vector<float>* feather) const {
    std::vector<Vertex> vertices;
    if (shape >= shapes.size() || shapes[shape].segmentCount() == 0) {
        return vertices;
    }
    const BezierShape& source = shapes[shape];
    vertices.push_back({source.points.front().x, source.points.front().y});
    if (feather) {
        feather->assign(1, source.points.front().feather);
    }
    const auto w = static_cast<float>(std::max(1, size.width()));
    const auto h = static_cast<float>(std::max(1, size.height()));
    for (int segment = 0; segment < source.segmentCount(); ++segment) {
        const std::size_t first = vertices.size();
        subdivide(controls(source, segment), w, h, std::max(tolerance, 1e-3F), 0, &vertices);
        if (!feather) {
            continue;
        }
        // From one point to the next by the way along the curve.
        const float from = source.points[static_cast<std::size_t>(segment)].feather;
        const float to = source.points[(static_cast<std::size_t>(segment) + 1) % source.points.size()].feather;
        std::vector<float> ways;
        float way = 0.0F;
        for (std::size_t i = first; i < vertices.size(); ++i) {
            way += std::hypot((vertices[i][0] - vertices[i - 1][0]) * w, (vertices[i][1] - vertices[i - 1][1]) * h);
            ways.push_back(way);
        }
        for (const float at : ways) {
            feather->push_back(way > 0.0F ? from + (to - from) * at / way : to);
        }
    }
    return vertices;
}

Vertex BezierPath::pointAt(std::size_t shape, int segment, float t) const {
    if (shape >= shapes.size() || segment < 0 || segment >= shapes[shape].segmentCount()) {
        return {};
    }
    const std::array<Vertex, 4> c = controls(shapes[shape], segment);
    const Vertex abc = lerp(lerp(c[0], c[1], t), lerp(c[1], c[2], t), t);
    const Vertex bcd = lerp(lerp(c[1], c[2], t), lerp(c[2], c[3], t), t);
    return lerp(abc, bcd, t);
}

int BezierPath::insertPoint(std::size_t shape, int segment, float t) {
    if (shape >= shapes.size() || segment < 0 || segment >= shapes[shape].segmentCount() ||
        !(t > 0.0F && t < 1.0F)) {
        return -1;
    }
    std::vector<BezierPoint>& points = shapes[shape].points;
    const std::array<Vertex, 4> c = controls(shapes[shape], segment);
    const Vertex ab = lerp(c[0], c[1], t);
    const Vertex bc = lerp(c[1], c[2], t);
    const Vertex cd = lerp(c[2], c[3], t);
    const Vertex abc = lerp(ab, bc, t);
    const Vertex bcd = lerp(bc, cd, t);
    const Vertex centre = lerp(abc, bcd, t);
    BezierPoint& a = points[static_cast<std::size_t>(segment)];
    BezierPoint& b = points[(static_cast<std::size_t>(segment) + 1) % points.size()];
    a.outX = ab[0] - a.x;
    a.outY = ab[1] - a.y;
    b.inX = cd[0] - b.x;
    b.inY = cd[1] - b.y;
    const BezierPoint added{centre[0],           centre[1],           abc[0] - centre[0],
                            abc[1] - centre[1], bcd[0] - centre[0], bcd[1] - centre[1],
                            false,              a.feather + (b.feather - a.feather) * t, a.follow && b.follow};
    points.insert(points.begin() + segment + 1, added);
    return segment + 1;
}

bool BezierPath::removePoint(std::size_t shape, std::size_t point) {
    if (shape >= shapes.size() || point >= shapes[shape].points.size()) {
        return false;
    }
    std::vector<BezierPoint>& points = shapes[shape].points;
    points.erase(points.begin() + static_cast<std::ptrdiff_t>(point));
    if (points.size() < 2) {
        shapes.erase(shapes.begin() + static_cast<std::ptrdiff_t>(shape));
    }
    return true;
}

bool BezierPath::setHandle(std::size_t shape, std::size_t point, bool out, float dx, float dy,
                           const QSize& size) {
    if (shape >= shapes.size() || point >= shapes[shape].points.size()) {
        return false;
    }
    BezierPoint& p = shapes[shape].points[point];
    (out ? p.outX : p.inX) = dx;
    (out ? p.outY : p.inY) = dy;
    if (p.broken) {
        return true;
    }
    const float w = static_cast<float>(std::max(1, size.width()));
    const float h = static_cast<float>(std::max(1, size.height()));
    float& otherX = out ? p.inX : p.outX;
    float& otherY = out ? p.inY : p.outY;
    const float length = std::hypot(dx * w, dy * h);
    const float other = std::hypot(otherX * w, otherY * h);
    if (length > 1e-6F) {
        otherX = -dx * other / length;
        otherY = -dy * other / length;
    }
    return true;
}

QJsonArray BezierPath::pointsToJson(const std::vector<BezierPoint>& points) {
    QJsonArray array;
    for (const BezierPoint& p : points) {
        array.append(QJsonArray{static_cast<double>(p.x), static_cast<double>(p.y),
                                static_cast<double>(p.inX), static_cast<double>(p.inY),
                                static_cast<double>(p.outX), static_cast<double>(p.outY),
                                p.broken, static_cast<double>(p.feather), p.follow});
    }
    return array;
}

std::vector<BezierPoint> BezierPath::pointsFromJson(const QJsonArray& array) {
    std::vector<BezierPoint> points;
    for (const QJsonValue& value : array) {
        const QJsonArray p = value.toArray();
        const auto at = [&p](int i) { return static_cast<float>(p.at(i).toDouble()); };
        const BezierPoint point{at(0), at(1), at(2), at(3), at(4), at(5), p.at(6).toBool(), std::max(at(7), 0.0F), p.at(8).toBool()};
        if (p.size() < 6 || !std::isfinite(point.x + point.y + point.inX + point.inY + point.outX + point.outY + point.feather)) {
            return {};
        }
        points.push_back(point);
    }
    return points;
}

BezierPath BezierPath::fromJson(const QJsonArray& array) {
    BezierPath path;
    for (const QJsonValue& entry : array) {
        const QJsonObject object = entry.toObject();
        BezierShape shape;
        shape.closed = object.value(QStringLiteral("closed")).toBool(true);
        shape.combine = static_cast<ShapeCombine>(
            std::clamp(object.value(QStringLiteral("combine")).toInt(0), 0, 2));
        shape.points = pointsFromJson(object.value(QStringLiteral("points")).toArray());
        if (shape.points.size() >= 2) {
            path.shapes.push_back(std::move(shape));
        }
    }
    return path;
}
