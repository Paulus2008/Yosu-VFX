#include "WarpGrid.h"

#include <QJsonArray>

#include <algorithm>
#include <cmath>

namespace {

QJsonArray toArray(const std::vector<WarpPoint>& points) {
    QJsonArray array;
    for (const WarpPoint& point : points) {
        for (const float value : {point.x, point.y, point.ux, point.uy, point.vx, point.vy}) {
            array.append(static_cast<double>(value));
        }
    }
    return array;
}

bool readPoints(const QJsonArray& array, std::vector<WarpPoint>* points) {
    if (array.size() != static_cast<qsizetype>(points->size()) * WarpPointFloats) {
        return false;
    }
    qsizetype next = 0;
    for (WarpPoint& point : *points) {
        for (float* value : {&point.x, &point.y, &point.ux, &point.uy, &point.vx, &point.vy}) {
            const double number = array.at(next++).toDouble();
            if (!std::isfinite(number)) {
                return false;
            }
            *value = static_cast<float>(number);
        }
    }
    return true;
}

} // namespace

WarpGrid::WarpGrid(int columns, int rows) : source_(WarpMesh::regular(columns, rows)), keys_{{0, source_.points}} {}

WarpMesh WarpGrid::destination(std::int64_t frame) const {
    const auto after = std::upper_bound(keys_.begin(), keys_.end(), frame,
                                        [](std::int64_t at, const Key& key) { return at < key.frame; });
    WarpMesh mesh{source_.columns, source_.rows, after == keys_.begin() ? keys_.front().points : (after - 1)->points};
    if (after == keys_.begin() || after == keys_.end()) {
        return mesh;
    }
    // Hermite curves whose slope at a key is the harmonic mean of those to its
    // neighbours (0 at a turning point): smooth, and never beyond the keys.
    const auto before = after - 1;
    const auto length = static_cast<float>(after->frame - before->frame);
    const float t = static_cast<float>(frame - before->frame) / length;
    const float lengthBefore = before == keys_.begin() ? 0.0F : static_cast<float>(before->frame - (before - 1)->frame);
    const float lengthAfter = after + 1 == keys_.end() ? 0.0F : static_cast<float>((after + 1)->frame - after->frame);
    const float* a = &before->points.front().x;
    const float* b = &after->points.front().x;
    const float* earlier = lengthBefore > 0.0F ? &(before - 1)->points.front().x : nullptr;
    const float* later = lengthAfter > 0.0F ? &(after + 1)->points.front().x : nullptr;
    const auto joined = [](float one, float other) { return one * other <= 0.0F ? 0.0F : 2.0F * one * other / (one + other); };
    float* to = &mesh.points.front().x;
    for (std::size_t i = 0; i < mesh.points.size() * WarpPointFloats; ++i) {
        const float slope = (b[i] - a[i]) / length;
        const float in = earlier ? joined((a[i] - earlier[i]) / lengthBefore, slope) : slope;
        const float out = later ? joined(slope, (later[i] - b[i]) / lengthAfter) : slope;
        const float c = (3.0F * slope - 2.0F * in - out) / length;
        const float d = (in + out - 2.0F * slope) / (length * length);
        const float x = t * length;
        to[i] = a[i] + x * (in + x * (c + x * d));
    }
    return mesh;
}

bool WarpGrid::hasKey(std::int64_t frame) const noexcept {
    return timed_ && std::any_of(keys_.begin(), keys_.end(), [frame](const Key& key) { return key.frame == frame; });
}

void WarpGrid::setSource(const WarpMesh& mesh) {
    if (mesh.isValid() && mesh.columns == source_.columns && mesh.rows == source_.rows) {
        source_ = mesh;
    }
}

void WarpGrid::setDestination(const WarpMesh& mesh, std::int64_t frame) {
    if (!mesh.isValid() || mesh.columns != source_.columns || mesh.rows != source_.rows) {
        return;
    }
    if (!timed_) {
        keys_.front().points = mesh.points;
        return;
    }
    const auto place = std::lower_bound(keys_.begin(), keys_.end(), frame,
                                        [](const Key& key, std::int64_t at) { return key.frame < at; });
    if (place != keys_.end() && place->frame == frame) {
        place->points = mesh.points;
    } else {
        keys_.insert(place, {frame, mesh.points});
    }
}

void WarpGrid::toggleKey(std::int64_t frame) {
    if (!timed_) {
        timed_ = true;
        keys_.front().frame = frame;
        return;
    }
    if (!hasKey(frame)) {
        setDestination(destination(frame), frame);
    } else if (keys_.size() == 1) {
        timed_ = false;
    } else {
        keys_.erase(std::find_if(keys_.begin(), keys_.end(), [frame](const Key& key) { return key.frame == frame; }));
    }
}

void WarpGrid::resize(int columns, int rows) {
    columns = std::clamp(columns, WarpMesh::MinimumPoints, WarpMesh::MaximumPoints);
    rows = std::clamp(rows, WarpMesh::MinimumPoints, WarpMesh::MaximumPoints);
    if (columns == source_.columns && rows == source_.rows) {
        return;
    }
    for (Key& key : keys_) {
        key.points = WarpMesh{source_.columns, source_.rows, std::move(key.points)}.resampled(columns, rows).points;
    }
    source_ = source_.resampled(columns, rows);
}

WarpGrid WarpGrid::withKeysMoved(const std::function<std::int64_t(std::int64_t)>& place) const {
    WarpGrid moved = *this;
    for (Key& key : moved.keys_) {
        key.frame = place(key.frame);
    }
    // Time may run backwards now. Keys that fall on one frame: the later one
    // counts, as for other keys.
    std::stable_sort(moved.keys_.begin(), moved.keys_.end(), [](const Key& a, const Key& b) { return a.frame < b.frame; });
    std::vector<Key> kept;
    for (Key& key : moved.keys_) {
        if (!kept.empty() && kept.back().frame == key.frame) {
            kept.pop_back();
        }
        kept.push_back(std::move(key));
    }
    moved.keys_ = std::move(kept);
    return moved;
}

QJsonObject WarpGrid::toJson() const {
    QJsonObject object;
    object.insert(QStringLiteral("columns"), source_.columns);
    object.insert(QStringLiteral("rows"), source_.rows);
    object.insert(QStringLiteral("source"), toArray(source_.points));
    QJsonArray keys;
    for (const Key& key : keys_) {
        QJsonObject entry;
        entry.insert(QStringLiteral("frame"), static_cast<double>(key.frame));
        entry.insert(QStringLiteral("points"), toArray(key.points));
        keys.append(entry);
    }
    object.insert(QStringLiteral("keys"), keys);
    object.insert(QStringLiteral("timed"), timed_);
    return object;
}

std::shared_ptr<const WarpGrid> WarpGrid::fromJson(const QJsonObject& object) {
    const int columns = object.value(QStringLiteral("columns")).toInt();
    const int rows = object.value(QStringLiteral("rows")).toInt();
    const QJsonArray keys = object.value(QStringLiteral("keys")).toArray();
    if (columns < WarpMesh::MinimumPoints || columns > WarpMesh::MaximumPoints || rows < WarpMesh::MinimumPoints ||
        rows > WarpMesh::MaximumPoints || keys.isEmpty()) {
        return nullptr;
    }
    auto grid = std::make_shared<WarpGrid>(columns, rows);
    if (!readPoints(object.value(QStringLiteral("source")).toArray(), &grid->source_.points)) {
        return nullptr;
    }
    std::vector<Key> read;
    for (const QJsonValue& value : keys) {
        Key key{static_cast<std::int64_t>(value.toObject().value(QStringLiteral("frame")).toDouble()), grid->source_.points};
        if (!readPoints(value.toObject().value(QStringLiteral("points")).toArray(), &key.points) ||
            (!read.empty() && key.frame <= read.back().frame)) {
            return nullptr;
        }
        read.push_back(std::move(key));
    }
    grid->keys_ = std::move(read);
    grid->timed_ = object.value(QStringLiteral("timed")).toBool() || grid->keys_.size() > 1;
    return grid;
}
