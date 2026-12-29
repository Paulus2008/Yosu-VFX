#pragma once

#include "RotoMotion.h"

#include <QJsonObject>
#include <QString>

#include <cstdint>
#include <vector>

// One brush stroke of a RotoPaint node, kept as what was drawn: everything
// about it can be changed later.
struct RotoStroke {
    enum class Tool : int {
        Paint = 0,
        Erase = 1,  // back to the picture as it came in
        Clone = 2,  // from another place, frame or picture
        Reveal = 3  // the same place of another frame or picture
    };
    enum class Source : int { Painting = 0, Input = 1, Background = 2 };
    enum class Range : int { All = 0, Single = 1, Custom = 2 };
    struct Point {
        float x = 0.0F; // 0..1 of the picture
        float y = 0.0F;
        float pressure = 1.0F; // of the size

        bool operator==(const Point& o) const { return x == o.x && y == o.y && pressure == o.pressure; }
    };

    QString name;
    int layer = 0;
    bool visible = true;
    bool follow = false; // the tracker moves it
    Tool tool = Tool::Paint;
    std::vector<Point> points;
    float size = 0.05F; // diameter, share of the picture's height
    float hardness = 0.7F;
    float opacity = 1.0F;
    std::array<float, 3> colour{1.0F, 1.0F, 1.0F}; // working space, not clamped
    int blend = 0; // MergeMode
    Range range = Range::All;
    std::int64_t first = 0; // source frames, inclusive
    std::int64_t last = 0;
    // Clone and Reveal: where from.
    Source source = Source::Painting;
    int frameOffset = 0;
    float offsetX = 0.0F; // Clone: from the stroke to its source, 0..1
    float offsetY = 0.0F;
    float rotation = 0.0F; // of the source about the first point, degrees
    float scale = 1.0F;

    bool isShownAt(std::int64_t frame) const noexcept {
        return visible && (range == Range::All || (frame >= first && (range == Range::Single ? frame == first : frame <= last)));
    }
    // The picture it takes, after what the tools imply.
    Source effectiveSource() const noexcept {
        return tool == Tool::Erase || (tool == Tool::Reveal && source == Source::Painting) ? Source::Input : source;
    }
    int effectiveOffset() const noexcept { return tool == Tool::Paint || tool == Tool::Erase || effectiveSource() == Source::Painting ? 0 : frameOffset; }

    QJsonObject toJson() const;
    static std::optional<RotoStroke> fromJson(const QJsonObject& object);
    bool operator==(const RotoStroke& o) const;
};
