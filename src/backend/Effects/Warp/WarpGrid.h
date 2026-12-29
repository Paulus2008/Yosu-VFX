#pragma once

#include "WarpMesh.h"

#include <QJsonObject>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

// What a GridWarp node holds: the grid on the picture as it is and the grid
// it is pulled to, with keys over time. Immutable once in a node
// (EffectInstance::grid): an edit makes a new one, so undo and the compiled
// chains share it.
class WarpGrid final {
public:
    struct Key {
        std::int64_t frame = 0; // as the keys of EffectAnimation
        std::vector<WarpPoint> points;

        bool operator==(const Key& o) const { return frame == o.frame && points == o.points; }
    };

    WarpGrid(int columns, int rows);

    int columns() const noexcept { return source_.columns; }
    int rows() const noexcept { return source_.rows; }
    const WarpMesh& source() const noexcept { return source_; }
    // The destination at `frame`: between two keys the points move smoothly.
    WarpMesh destination(std::int64_t frame) const;
    const std::vector<Key>& keys() const noexcept { return keys_; }
    bool isAnimated() const noexcept { return keys_.size() > 1; }
    bool hasKey(std::int64_t frame) const noexcept;

    // Both take a mesh of the same number of points; others are ignored.
    void setSource(const WarpMesh& mesh);
    // Changes the key at `frame`; without keys over time the one there is.
    void setDestination(const WarpMesh& mesh, std::int64_t frame);
    // Sets a key with the present shape, or takes the one there away.
    void toggleKey(std::int64_t frame);
    void resize(int columns, int rows);
    WarpGrid withKeysMoved(const std::function<std::int64_t(std::int64_t)>& place) const;

    QJsonObject toJson() const;
    // Nothing for data that is no grid.
    static std::shared_ptr<const WarpGrid> fromJson(const QJsonObject& object);

    bool operator==(const WarpGrid& o) const { return source_ == o.source_ && keys_ == o.keys_ && timed_ == o.timed_; }

private:
    WarpMesh source_;
    std::vector<Key> keys_; // ascending, never empty
    bool timed_ = false;    // the keys were set by hand: the shape has a time
};
