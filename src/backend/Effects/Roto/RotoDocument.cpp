#include "RotoDocument.h"

#include <QJsonArray>

#include <algorithm>

namespace {

template <typename Map>
void mapStroke(RotoStroke* stroke, Map&& map) {
    if (stroke->points.empty()) {
        return;
    }
    // The place it clones from goes along with its first point.
    const RotoStroke::Point first = stroke->points.front();
    const BezierPath::Vertex source = map(BezierPath::Vertex{first.x + stroke->offsetX, first.y + stroke->offsetY});
    for (RotoStroke::Point& p : stroke->points) {
        const BezierPath::Vertex at = map(BezierPath::Vertex{p.x, p.y});
        p.x = at[0];
        p.y = at[1];
    }
    stroke->offsetX = source[0] - stroke->points.front().x;
    stroke->offsetY = source[1] - stroke->points.front().y;
}

} // namespace

RotoDocument RotoDocument::ofPath(const BezierPath& path) {
    RotoDocument document;
    for (const BezierShape& shape : path.shapes) {
        document.shapes.emplace_back(shape);
    }
    return document;
}

BezierShape RotoDocument::shownShape(const RotoShape& shape, std::int64_t frame, const RotoMotion& motion, float t) const {
    BezierShape shown = shape.shapeAt(static_cast<double>(frame) + static_cast<double>(t));
    if (motion.moves()) {
        for (BezierPoint& point : shown.points) {
            if (follows(shape, point)) {
                point = motion.moved(point, t);
            }
        }
    }
    return shown;
}

BezierPath RotoDocument::shown(std::int64_t frame, const RotoMotion& motion, float t) const {
    BezierPath path;
    for (const RotoShape& shape : shapes) {
        path.shapes.push_back(shownShape(shape, frame, motion, t));
    }
    return path;
}

BezierPath RotoDocument::rendered(std::int64_t frame, const RotoMotion& motion, float t) const {
    BezierPath path;
    for (const RotoShape& shape : shapes) {
        if (shape.visible && layerOf(shape.layer).visible) {
            path.shapes.push_back(shownShape(shape, frame, motion, t));
        }
    }
    return path;
}

RotoStroke RotoDocument::shownStroke(std::size_t index, const RotoMotion& motion) const {
    RotoStroke stroke = strokes[index];
    if (motion.moves() && follows(stroke)) {
        for (RotoStroke::Point& p : stroke.points) {
            p.pressure *= motion.scaleAt({p.x, p.y});
        }
        mapStroke(&stroke, [&motion](const BezierPath::Vertex& p) { return motion.moved(p); });
    }
    return stroke;
}

std::vector<RotoStroke> RotoDocument::strokesAt(std::int64_t frame, const RotoMotion& motion) const {
    std::vector<RotoStroke> result;
    for (std::size_t i = 0; i < strokes.size(); ++i) {
        if (strokes[i].isShownAt(frame) && layerOf(strokes[i].layer).visible) {
            result.push_back(shownStroke(i, motion));
            result.back().follow = follows(strokes[i]); // by itself or with its layer
        }
    }
    return result;
}

void RotoDocument::setShown(int index, const RotoShape::Points& points, std::int64_t frame, const RotoMotion& motion,
                            RotoShape::Edit edit) {
    if (index < 0 || static_cast<std::size_t>(index) >= shapes.size()) {
        return;
    }
    RotoShape& shape = shapes[static_cast<std::size_t>(index)];
    RotoShape::Points own = points;
    if (motion.moves()) {
        for (BezierPoint& point : own) {
            if (follows(shape, point)) {
                point = motion.back(point);
            }
        }
    }
    shape.set(own, frame, edit);
}

void RotoDocument::apply(const ShapeEdit& edit, std::int64_t frame, const RotoMotion& motion, RotoShape::Edit mode) {
    if (edit.shape < 0 || static_cast<std::size_t>(edit.shape) >= shapes.size()) {
        return;
    }
    RotoShape& shape = shapes[static_cast<std::size_t>(edit.shape)];
    switch (edit.kind) {
    case ShapeEdit::Kind::Move: setShown(edit.shape, edit.points, frame, motion, mode); break;
    case ShapeEdit::Kind::Insert: shape.insertPoint(edit.point, edit.t); break;
    case ShapeEdit::Kind::Remove:
        if (!shape.removePoint(edit.point) && shapes.size() > 1) {
            shapes.erase(shapes.begin() + edit.shape);
        }
        break;
    case ShapeEdit::Kind::Append:
        for (const BezierPoint& point : edit.points) {
            shape.appendPoint(motion.moves() && follows(shape, point) ? motion.back(point) : point);
        }
        break;
    }
}

void RotoDocument::appendShown(RotoStroke stroke, const RotoMotion& motion) {
    if (motion.moves() && follows(stroke)) {
        mapStroke(&stroke, [&motion](const BezierPath::Vertex& p) { return motion.back(p); });
        for (RotoStroke::Point& p : stroke.points) {
            p.pressure /= std::max(motion.scaleAt({p.x, p.y}), 1e-3F);
        }
    }
    strokes.push_back(std::move(stroke));
}

void RotoDocument::moveShown(std::size_t stroke, float dx, float dy, const RotoMotion& motion) {
    const bool tracked = motion.moves() && follows(strokes[stroke]);
    mapStroke(&strokes[stroke], [&](const BezierPath::Vertex& p) {
        const BezierPath::Vertex at = tracked ? motion.moved(p) : p;
        const BezierPath::Vertex there{at[0] + dx, at[1] + dy};
        return tracked ? motion.back(there) : there;
    });
}

void RotoDocument::setShownSource(std::size_t stroke, const BezierPath::Vertex& source, const RotoMotion& motion) {
    RotoStroke& changed = strokes[stroke];
    const BezierPath::Vertex own = motion.moves() && follows(changed) ? motion.back(source) : source;
    changed.offsetX = own[0] - changed.points.front().x;
    changed.offsetY = own[1] - changed.points.front().y;
}

void RotoDocument::bind(const std::function<void(RotoDocument&)>& change, const RotoMotion& motion) {
    const RotoDocument before = *this;
    change(*this);
    if (!motion.moves()) {
        return;
    }
    for (std::size_t s = 0; s < std::min(shapes.size(), before.shapes.size()); ++s) {
        RotoShape& shape = shapes[s];
        const RotoShape& old = before.shapes[s];
        if (shape.pointCount() != old.pointCount()) {
            continue;
        }
        const RotoShape::Points& flags = old.poses().front();
        shape.change([&](RotoShape::Points& points) {
            for (std::size_t p = 0; p < points.size(); ++p) {
                const bool was = before.follows(old, flags[p]);
                const bool is = follows(shape, points[p]);
                if (was != is) {
                    points[p] = is ? motion.back(points[p]) : motion.moved(points[p]);
                }
            }
        });
    }
    for (std::size_t s = 0; s < std::min(strokes.size(), before.strokes.size()); ++s) {
        const bool was = before.follows(before.strokes[s]);
        const bool is = follows(strokes[s]);
        if (was != is) {
            mapStroke(&strokes[s], [&](const BezierPath::Vertex& p) { return is ? motion.back(p) : motion.moved(p); });
        }
    }
}

void RotoDocument::removeLayer(int index) {
    if (index < 0 || static_cast<std::size_t>(index) >= layers.size() || layers.size() < 2) {
        return;
    }
    layers.erase(layers.begin() + index);
    const auto place = [index](int* layer) { *layer = *layer == index ? 0 : *layer > index ? *layer - 1 : *layer; };
    for (RotoShape& shape : shapes) {
        place(&shape.layer);
    }
    for (RotoStroke& stroke : strokes) {
        place(&stroke.layer);
    }
}

bool RotoDocument::isAnimated() const {
    return std::any_of(shapes.begin(), shapes.end(), [](const RotoShape& shape) { return shape.isAnimated(); }) ||
           std::any_of(strokes.begin(), strokes.end(), [](const RotoStroke& stroke) {
               return stroke.range != RotoStroke::Range::All || stroke.effectiveOffset() != 0;
           });
}

std::vector<std::int64_t> RotoDocument::keyFrames() const {
    std::vector<std::int64_t> frames;
    for (const RotoShape& shape : shapes) {
        for (const Keyframe& key : shape.timing().keys()) {
            frames.push_back(key.frame);
        }
    }
    std::sort(frames.begin(), frames.end());
    frames.erase(std::unique(frames.begin(), frames.end()), frames.end());
    return frames;
}

RotoDocument RotoDocument::withKeysMoved(const std::function<std::int64_t(std::int64_t)>& place) const {
    RotoDocument moved = *this;
    for (RotoShape& shape : moved.shapes) {
        shape.placeKeys(place);
    }
    for (RotoStroke& stroke : moved.strokes) {
        const std::int64_t first = place(stroke.first);
        const std::int64_t last = place(stroke.last);
        stroke.first = std::min(first, last); // time may run backwards now
        stroke.last = std::max(first, last);
    }
    return moved;
}

QJsonObject RotoDocument::toJson() const {
    QJsonArray layerArray;
    for (const RotoLayer& layer : layers) {
        layerArray.append(QJsonObject{{QStringLiteral("name"), layer.name}, {QStringLiteral("visible"), layer.visible}, {QStringLiteral("follow"), layer.follow}});
    }
    QJsonObject object{{QStringLiteral("layers"), layerArray}};
    QJsonArray shapeArray;
    for (const RotoShape& shape : shapes) {
        shapeArray.append(shape.toJson());
    }
    QJsonArray strokeArray;
    for (const RotoStroke& stroke : strokes) {
        strokeArray.append(stroke.toJson());
    }
    object.insert(QStringLiteral("shapes"), shapeArray);
    object.insert(QStringLiteral("strokes"), strokeArray);
    return object;
}

std::shared_ptr<const RotoDocument> RotoDocument::fromJson(const QJsonObject& object) {
    auto document = std::make_shared<RotoDocument>();
    document->layers.clear();
    for (const QJsonValue& value : object.value(QStringLiteral("layers")).toArray()) {
        const QJsonObject layer = value.toObject();
        document->layers.push_back({layer.value(QStringLiteral("name")).toString(), layer.value(QStringLiteral("visible")).toBool(true),
                                    layer.value(QStringLiteral("follow")).toBool()});
    }
    if (document->layers.empty()) {
        document->layers.emplace_back();
    }
    const auto last = static_cast<int>(document->layers.size()) - 1;
    for (const QJsonValue& value : object.value(QStringLiteral("shapes")).toArray()) {
        if (std::optional<RotoShape> shape = RotoShape::fromJson(value.toObject())) {
            shape->layer = std::min(shape->layer, last);
            document->shapes.push_back(std::move(*shape));
        }
    }
    for (const QJsonValue& value : object.value(QStringLiteral("strokes")).toArray()) {
        if (std::optional<RotoStroke> stroke = RotoStroke::fromJson(value.toObject())) {
            stroke->layer = std::min(stroke->layer, last);
            document->strokes.push_back(std::move(*stroke));
        }
    }
    return document;
}
