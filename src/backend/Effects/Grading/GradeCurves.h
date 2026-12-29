#pragma once

#include <QJsonObject>

#include <array>
#include <cstddef>
#include <vector>

// In the order the kernel applies and stores them (Kernels/GradeKernels.h).
enum class GradeCurveKind : int { Luma, Red, Green, Blue, HueHue, HueSaturation, HueLuma, LumaSaturation, SaturationSaturation };
inline constexpr int GradeCurveKinds = 9;

// The curves of a grade stage. Points lie in 0..1 of both axes, sorted, each a
// smallest step from the next; between them a monotone cubic, which never
// overshoots its points.
//
//   Luma, Red, Green, Blue     out over in, code values (ACEScct in a linear space)
//   Hue vs Hue                 0.5 = as it is, 0 and 1 = half a turn back and on
//   Hue vs Sat, Lum vs Sat,
//   Sat vs Sat                 0.5 = as it is, 0 = grey, 1 = twice as much
//   Hue vs Lum                 0.5 = as it is, 0 and 1 = a quarter of the scale
// Hue runs in a circle: its curves join at both ends.
class GradeCurves final {
public:
    struct Point {
        float x = 0.0F;
        float y = 0.0F;
        bool operator==(const Point& o) const { return x == o.x && y == o.y; }
    };
    using Points = std::vector<Point>;

    static constexpr float SmallestStep = 1.0F / 256.0F;
    static constexpr std::size_t MaximumPoints = 32;

    static constexpr bool isTone(GradeCurveKind kind) { return kind <= GradeCurveKind::Blue; }
    static constexpr bool isPeriodic(GradeCurveKind kind) { return kind >= GradeCurveKind::HueHue && kind <= GradeCurveKind::HueLuma; }
    // What a curve without points is: the diagonal, or a level line at 0.5.
    static constexpr float neutral(GradeCurveKind kind, float x) { return isTone(kind) ? x : 0.5F; }

    // Never empty: a curve nobody touched has its two neutral end points (a
    // periodic one six, one per main colour).
    const Points& points(GradeCurveKind kind) const { return curves_[index(kind)]; }
    // Sorted, limited and set apart; too few points become the neutral ones.
    void setPoints(GradeCurveKind kind, Points points);
    void reset(GradeCurveKind kind);
    // The index of the point, -1 if there is one already or there are too many.
    int insert(GradeCurveKind kind, const Point& point);
    // Between its neighbours. The ends of a curve that is not periodic keep to
    // their side.
    void move(GradeCurveKind kind, int point, const Point& to);
    // The last two points stay.
    bool remove(GradeCurveKind kind, int point);

    float valueAt(GradeCurveKind kind, float x) const;
    // `count` places evenly over 0..1, for drawing.
    Points sampled(GradeCurveKind kind, int count) const;
    bool isNeutral(GradeCurveKind kind) const;
    bool isIdentity() const;
    // Parameters of the kernel GradeCurves; `linear`: the working space is.
    std::vector<float> program(bool linear) const;

    // All points as numbers, for a key; and the curves between two such keys:
    // `mix` of a number of each. Points of curves with as many wander; else
    // the curves themselves are mixed.
    std::vector<float> values() const;
    static GradeCurves fromValues(const std::vector<float>& values);
    static GradeCurves between(const GradeCurves& a, const GradeCurves& b, float share);

    // Only the curves that do something.
    QJsonObject toJson() const;
    static GradeCurves fromJson(const QJsonObject& object);

    GradeCurves();
    bool operator==(const GradeCurves& o) const { return curves_ == o.curves_; }
    bool operator!=(const GradeCurves& o) const { return !(*this == o); }

private:
    static std::size_t index(GradeCurveKind kind) { return static_cast<std::size_t>(kind); }
    std::array<Points, GradeCurveKinds> curves_;
};
