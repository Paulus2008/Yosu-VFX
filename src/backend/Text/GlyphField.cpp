#include "GlyphField.h"

#include "backend/Concurrency/Parallel.h"

#include <QTransform>

#include <algorithm>
#include <cmath>
#include <limits>

namespace {

struct Point {
    double x = 0.0;
    double y = 0.0;
};
Point operator-(Point a, Point b) { return {a.x - b.x, a.y - b.y}; }
double cross(Point a, Point b) { return a.x * b.y - a.y * b.x; }
double dot(Point a, Point b) { return a.x * b.x + a.y * b.y; }

constexpr int CurveSteps = 20;
// simplified() flattens with a tolerance of its own in path units, so the
// outline is large while it runs.
constexpr double OutlineScale = 8192.0;
constexpr double CornerSine = 0.14; // about 8 degrees
constexpr double Tolerance = 0.004;  // texels between a curve and its lines
enum Channel : unsigned { Red = 1, Green = 2, Blue = 4, All = 7 };

// A piece of outline, flattened. The first and the last of a run between two
// corners go on as straight lines for the coloured channels.
struct Segment {
    Point a;
    Point b;
    unsigned channels = All;
    bool runStart = false;
    bool runEnd = false;
};

// One closed line: its points, and where the drawn elements start (only there
// can be corners).
struct Contour {
    std::vector<Point> points;
    std::vector<char> joint;

    double area() const {
        double sum = 0.0;
        for (std::size_t i = 0; i < points.size(); ++i) {
            sum += cross(points[i], points[(i + 1) % points.size()]);
        }
        return sum / 2.0;
    }
    bool contains(Point p) const {
        bool inside = false;
        for (std::size_t i = 0, j = points.size() - 1; i < points.size(); j = i++) {
            const Point a = points[i];
            const Point b = points[j];
            if ((a.y > p.y) != (b.y > p.y) && p.x < (b.x - a.x) * (p.y - a.y) / (b.y - a.y) + a.x) {
                inside = !inside;
            }
        }
        return inside;
    }
};

std::vector<Contour> contoursOf(const QPainterPath& outline) {
    // Overlapping parts (variable fonts) become one outline.
    const QPainterPath path = QTransform::fromScale(OutlineScale, OutlineScale).map(outline).simplified();
    std::vector<Contour> contours;
    const auto scaled = [](const QPainterPath::Element& e) {
        constexpr double Scale = GlyphField::TexelsPerEm / OutlineScale;
        return Point{e.x * Scale, e.y * Scale};
    };
    const auto add = [&contours](Point p, bool joint) {
        Contour& contour = contours.back();
        if (!contour.points.empty()) {
            const Point d = p - contour.points.back();
            if (dot(d, d) < 1e-8) {
                contour.joint.back() = static_cast<char>(contour.joint.back() || joint);
                return;
            }
        }
        contour.points.push_back(p);
        contour.joint.push_back(joint ? 1 : 0);
    };
    for (int i = 0; i < path.elementCount(); ++i) {
        const QPainterPath::Element element = path.elementAt(i);
        if (element.isMoveTo()) {
            contours.emplace_back();
            add(scaled(element), true);
        } else if (element.isLineTo()) {
            add(scaled(element), true);
        } else if (element.isCurveTo() && i + 2 < path.elementCount()) {
            const Point p0 = contours.back().points.back();
            const Point p1 = scaled(element);
            const Point p2 = scaled(path.elementAt(++i));
            const Point p3 = scaled(path.elementAt(++i));
            for (int step = 1; step <= CurveSteps; ++step) {
                const double t = static_cast<double>(step) / CurveSteps;
                const double u = 1.0 - t;
                const double w[4]{u * u * u, 3.0 * u * u * t, 3.0 * u * t * t, t * t * t};
                add({w[0] * p0.x + w[1] * p1.x + w[2] * p2.x + w[3] * p3.x,
                     w[0] * p0.y + w[1] * p1.y + w[2] * p2.y + w[3] * p3.y},
                    step == CurveSteps);
            }
        }
    }
    for (Contour& contour : contours) {
        const Point d = contour.points.back() - contour.points.front();
        if (contour.points.size() > 1 && dot(d, d) < 1e-8) {
            contour.points.pop_back(); // closed by itself
            contour.joint.pop_back();
        }
    }
    contours.erase(std::remove_if(contours.begin(), contours.end(),
                                  [](const Contour& each) {
                                      return each.points.size() < 3 || std::abs(each.area()) < 1e-3;
                                  }),
                   contours.end());
    // The inside lies on the same side of every line: outlines run one way,
    // holes the other, whatever the font does.
    std::vector<char> reversed;
    for (const Contour& contour : contours) {
        const auto depth = std::count_if(contours.begin(), contours.end(), [&contour](const Contour& other) {
            return &other != &contour && other.contains(contour.points.front());
        });
        reversed.push_back((contour.area() > 0.0) != (depth % 2 == 0));
    }
    for (std::size_t i = 0; i < contours.size(); ++i) {
        if (reversed[i]) {
            std::reverse(contours[i].points.begin(), contours[i].points.end());
            std::reverse(contours[i].joint.begin(), contours[i].joint.end());
        }
    }
    return contours;
}

// As few lines as the tolerance allows; what was a corner stays one.
Contour thinned(const Contour& contour, const std::vector<std::size_t>& corners) {
    const std::size_t count = contour.points.size();
    std::vector<char> corner(count, 0);
    for (const std::size_t each : corners) {
        corner[each] = 1;
    }
    const std::size_t first = corners.empty() ? 0 : corners.front();
    const auto point = [&](std::size_t step) { return contour.points[(first + step) % count]; };
    const auto near = [&](std::size_t from, std::size_t to) {
        const Point d = point(to) - point(from);
        const double length = dot(d, d);
        for (std::size_t step = from + 1; step < to; ++step) {
            const Point w = point(step) - point(from);
            const double off = cross(d, w);
            const double along = dot(d, w);
            if (off * off > Tolerance * Tolerance * length || along < 0.0 || along > length) {
                return false;
            }
        }
        return true;
    };
    Contour result;
    std::size_t from = 0;
    while (from < count) {
        result.points.push_back(point(from));
        result.joint.push_back(corner[(first + from) % count]);
        std::size_t to = from + 1;
        while (to < count && !corner[(first + to) % count] && near(from, to + 1)) {
            ++to;
        }
        from = to;
    }
    return result;
}

std::vector<std::size_t> cornersOf(const Contour& contour) {
    const std::size_t count = contour.points.size();
    const auto direction = [&contour, count](std::size_t i) {
        const Point d = contour.points[(i + 1) % count] - contour.points[i % count];
        const double length = std::sqrt(dot(d, d));
        return Point{d.x / length, d.y / length};
    };
    std::vector<std::size_t> corners;
    for (std::size_t i = 0; i < count; ++i) {
        if (contour.joint[i]) {
            const Point in = direction(i + count - 1);
            const Point out = direction(i);
            if (dot(in, out) <= 0.0 || std::abs(cross(in, out)) > CornerSine) {
                corners.push_back(i);
            }
        }
    }
    return corners;
}

void addSegments(const Contour& drawn, std::vector<Segment>* segments) {
    const Contour contour = thinned(drawn, cornersOf(drawn));
    const std::size_t count = contour.points.size();
    std::vector<std::size_t> corners;
    for (std::size_t i = 0; i < count; ++i) {
        if (contour.joint[i]) {
            corners.push_back(i);
        }
    }
    static constexpr unsigned Colours[3]{Green | Blue, Red | Blue, Red | Green};
    const std::size_t first = corners.empty() ? 0 : corners.front();
    std::size_t run = 0;
    for (std::size_t step = 0; step < count; ++step) {
        const std::size_t i = (first + step) % count;
        if (step > 0 && run + 1 < corners.size() && corners[run + 1] == i) {
            ++run;
        }
        Segment segment{contour.points[i], contour.points[(i + 1) % count]};
        if (corners.size() == 1) {
            // A drop: one corner, so its two sides are told apart in the middle.
            const std::size_t third = std::min<std::size_t>(2, 3 * step / count);
            segment.channels = third == 1 ? static_cast<unsigned>(All) : Colours[third == 0 ? 1 : 2];
            segment.runStart = step == 0;
            segment.runEnd = step + 1 == count;
        } else if (corners.size() > 1) {
            const bool last = run + 1 == corners.size();
            segment.channels = Colours[last && corners.size() % 3 == 1 ? 1 : run % 3];
            segment.runStart = i == corners[run];
            segment.runEnd = (i + 1) % count == corners[last ? 0 : run + 1];
        }
        segments->push_back(segment);
    }
}

// The nearest segment so far of one channel.
struct Nearest {
    double squared = std::numeric_limits<double>::max();
    double facing = -1.0; // how square the point lies to it: decides at joints
    double distance = 1e6;
};

} // namespace

GlyphField GlyphField::of(const QPainterPath& outline) {
    GlyphField field;
    // Broken or missing fonts give outlines of any size: their fields would take all memory.
    const QRectF bounds = outline.controlPointRect();
    if (!(std::abs(bounds.left()) + std::abs(bounds.right()) < LargestOutline) ||
        !(std::abs(bounds.top()) + std::abs(bounds.bottom()) < LargestOutline)) {
        return field;
    }
    std::vector<Segment> segments;
    for (const Contour& contour : contoursOf(outline)) {
        addSegments(contour, &segments);
    }
    if (segments.empty()) {
        return field;
    }
    Point low{1e9, 1e9};
    Point high{-1e9, -1e9};
    for (const Segment& each : segments) {
        low = {std::min(low.x, each.a.x), std::min(low.y, each.a.y)};
        high = {std::max(high.x, each.a.x), std::max(high.y, each.a.y)};
    }
    field.origin = QPointF(std::floor(low.x) - Margin, std::floor(low.y) - Margin);
    field.size = QSize(static_cast<int>(std::ceil(high.x) + Margin - field.origin.x()),
                       static_cast<int>(std::ceil(high.y) + Margin - field.origin.y()));
    field.texels.resize(static_cast<std::size_t>(field.size.width()) * static_cast<std::size_t>(field.size.height()) * 4);
    parallelFor(field.size.height(), [&field, &segments](int begin, int end) {
        float* texel = field.texels.data() + static_cast<std::ptrdiff_t>(begin) * field.size.width() * 4;
        for (int y = begin; y < end; ++y) {
            for (int x = 0; x < field.size.width(); ++x, texel += 4) {
                const Point p{field.origin.x() + x + 0.5, field.origin.y() + y + 0.5};
                Nearest nearest[4]; // r, g, b, all
                for (const Segment& segment : segments) {
                    const Point d = segment.b - segment.a;
                    const Point w = p - segment.a;
                    const double squaredLength = dot(d, d);
                    const double along = dot(w, d) / squaredLength;
                    const double t = std::clamp(along, 0.0, 1.0);
                    const Point r{w.x - t * d.x, w.y - t * d.y};
                    const double squared = dot(r, r);
                    if (squared > nearest[0].squared + 1e-9 && squared > nearest[1].squared + 1e-9 &&
                        squared > nearest[2].squared + 1e-9) {
                        continue; // then it is not the nearest of all either
                    }
                    const double side = cross(d, w) / std::sqrt(squaredLength); // > 0 inside
                    const double distance = side > 0.0 ? -std::sqrt(squared) : std::sqrt(squared);
                    const double facing = squared > 1e-12 ? std::abs(side) / std::sqrt(squared) : 1.0;
                    const bool beyond = (segment.runStart && along < 0.0) || (segment.runEnd && along > 1.0);
                    for (unsigned channel = 0; channel < 4; ++channel) {
                        if (channel < 3 && (segment.channels >> channel & 1U) == 0) {
                            continue;
                        }
                        Nearest& best = nearest[channel];
                        if (squared < best.squared - 1e-9 || (squared < best.squared + 1e-9 && facing > best.facing)) {
                            best = {squared, facing, channel < 3 && beyond ? -side : distance};
                        }
                    }
                }
                for (int channel = 0; channel < 4; ++channel) {
                    texel[channel] = static_cast<float>(nearest[channel].distance);
                }
            }
        }
    }, 4);
    return field;
}
