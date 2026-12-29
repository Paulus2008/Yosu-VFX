#include "GradeWindow.h"

#include "backend/Effects/Catalog/MaskValues.h"
#include "backend/Effects/Roto/RotoParameters.h"
#include "backend/Geometry/Transform2D.h"

#include <algorithm>
#include <cmath>

namespace {

double aspectOf(const GradeFrame& frame) {
    const QSize& size = frame.context.pictureSize;
    return !size.isEmpty()                         ? static_cast<double>(size.width()) / size.height()
           : frame.context.pictureAspect > 0.0F ? static_cast<double>(frame.context.pictureAspect)
                                                : 16.0 / 9.0;
}

// How a tracker moves, turns and scales what is around a place (shares of the
// picture): the parts of its motion a box or a circle can follow.
struct LocalMotion {
    BezierPath::Vertex at{};
    double degrees = 0.0;
    double scale = 1.0;

    static LocalMotion of(const MotionMatrix& motion, const BezierPath::Vertex& p, double aspect) {
        const RotoMotion moves = RotoMotion::at(motion, aspect);
        LocalMotion result;
        result.at = moves.moved(p);
        constexpr float Step = 0.01F; // of the height
        const BezierPath::Vertex beside = moves.moved(BezierPath::Vertex{p[0] + Step / static_cast<float>(aspect), p[1]});
        result.degrees = Turn2D::degreesOf((beside[0] - result.at[0]) * aspect, beside[1] - result.at[1]);
        result.scale = static_cast<double>(moves.scaleAt(p));
        return result;
    }
};

float turned(double degrees) { return static_cast<float>(std::remainder(degrees, 360.0)); }

// The outline of a box or a circle, for a motion that takes it out of shape.
BezierPath outlineOf(GradeWindow::Kind kind, const std::vector<float>& v, double aspect) {
    using namespace MaskValues;
    const float x = v[CenterX];
    const float y = v[CenterY];
    const float halfWidth = 0.5F * v[Width];
    const float halfHeight = 0.5F * v[Height];
    BezierPath path;
    if (kind == GradeWindow::Kind::Circle) {
        path = BezierPath::ellipse(x, y, halfWidth, halfHeight);
    } else {
        BezierShape box;
        for (const auto& [right, down] : {std::pair(-1.0F, -1.0F), std::pair(1.0F, -1.0F), std::pair(1.0F, 1.0F), std::pair(-1.0F, 1.0F)}) {
            BezierPoint corner;
            corner.x = x + right * halfWidth;
            corner.y = y + down * halfHeight;
            corner.broken = true;
            box.points.push_back(corner);
        }
        path.shapes.push_back(std::move(box));
    }
    // Turned in pixels, not in shares of a picture that is not square.
    const Turn2D turn = Turn2D::ofDegrees(v[Rotation]);
    const auto rotate = [&](float* px, float* py) {
        const double dx = *px * aspect;
        const double dy = *py;
        *px = static_cast<float>((turn.c * dx - turn.s * dy) / aspect);
        *py = static_cast<float>(turn.s * dx + turn.c * dy);
    };
    for (BezierPoint& point : path.shapes.front().points) {
        point.x -= x;
        point.y -= y;
        rotate(&point.x, &point.y);
        point.x += x;
        point.y += y;
        rotate(&point.inX, &point.inY);
        rotate(&point.outX, &point.outY);
    }
    return path;
}

} // namespace

QString GradeWindow::effectOf(Kind kind) {
    switch (kind) {
    case Kind::Circle: return MaskValues::Ellipse;
    case Kind::Rectangle: return MaskValues::Rectangle;
    case Kind::Path: return RotoValues::Shapes;
    case Kind::Gradient: return MaskValues::Gradient;
    case Kind::None: break;
    }
    return {};
}

GradeWindow GradeWindow::of(Kind kind) {
    GradeWindow window;
    if (kind != Kind::None) {
        EffectInstance node = EffectStack::instanceOf(effectOf(kind));
        const int feather = kind == Kind::Path ? static_cast<int>(RotoValues::Feather) : MaskValues::featherOf(node.effectId);
        node.values[static_cast<std::size_t>(feather)] = kind == Kind::Gradient ? 300.0F : 80.0F;
        window.shape.append(std::move(node));
    }
    return window;
}

GradeWindow::Kind GradeWindow::kind() const {
    if (const EffectInstance* shown = node()) {
        for (const Kind kind : {Kind::Circle, Kind::Rectangle, Kind::Path, Kind::Gradient}) {
            if (shown->effectId == effectOf(kind)) {
                return kind;
            }
        }
    }
    return Kind::None;
}

std::optional<MotionMatrix> GradeWindow::motion(const GradeFrame& frame) const {
    return frame.graph && tracker != 0 ? frame.graph->motionOf(tracker, frame.context) : std::nullopt;
}

void GradeWindow::append(EffectChain* chain, const GradeFrame& frame) const {
    const EffectInstance* source = node();
    if (!source) {
        return;
    }
    const std::optional<MotionMatrix> moved = motion(frame);
    const Kind shapeKind = kind();
    if (!moved || shapeKind == Kind::Gradient) {
        EffectInstance shown = *source;
        shown.values = shownValues(frame);
        shown.animation = {};
        EffectStack::appendNode(shown, frame.context, chain);
        return;
    }
    EffectContext context = frame.context;
    context.motion = moved;
    EffectInstance path = *source;
    if (shapeKind != Kind::Path) {
        const std::vector<float> v = source->valuesAt(context.sourceFrame);
        path = EffectStack::instanceOf(RotoValues::Shapes);
        path.values[RotoValues::Feather] = v[MaskValues::Feather];
        path.values[RotoValues::Invert] = v[MaskValues::Invert];
        path.values[RotoValues::Opacity] = v[MaskValues::Opacity];
        path.values[RotoValues::Offset] = v[static_cast<std::size_t>(MaskValues::offsetOf(source->effectId))];
        path.roto = std::make_shared<const RotoDocument>(RotoDocument::ofPath(outlineOf(shapeKind, v, aspectOf(frame))));
    }
    // Everything of the window follows, whatever its layers say.
    auto bound = std::make_shared<RotoDocument>(path.roto ? *path.roto : RotoDocument::ellipse());
    for (RotoLayer& layer : bound->layers) {
        layer.follow = true;
    }
    path.roto = std::move(bound);
    context.neighbours = {};
    EffectStack::appendNode(path, context, chain);
}

std::vector<float> GradeWindow::shownValues(const GradeFrame& frame) const {
    const EffectInstance* source = node();
    if (!source) {
        return {};
    }
    std::vector<float> values = source->valuesAt(frame.context.sourceFrame);
    const std::optional<MotionMatrix> moved = motion(frame);
    if (moved && kind() != Kind::Path) {
        const LocalMotion local = LocalMotion::of(*moved, {values[MaskValues::CenterX], values[MaskValues::CenterY]}, aspectOf(frame));
        values[MaskValues::CenterX] = local.at[0];
        values[MaskValues::CenterY] = local.at[1];
        float& rotation = values[static_cast<std::size_t>(MaskValues::rotationOf(source->effectId))];
        rotation = turned(rotation + local.degrees);
        if (kind() != Kind::Gradient) {
            values[MaskValues::Width] *= static_cast<float>(local.scale);
            values[MaskValues::Height] *= static_cast<float>(local.scale);
        }
    }
    return values;
}

std::vector<std::pair<int, float>> GradeWindow::ownValues(const std::vector<std::pair<int, float>>& shown, const GradeFrame& frame) const {
    const EffectInstance* source = node();
    const std::optional<MotionMatrix> moved = motion(frame);
    if (!source || !moved || kind() == Kind::Path) {
        return shown;
    }
    std::vector<float> now = shownValues(frame);
    for (const auto& [index, value] : shown) {
        if (index >= 0 && index < static_cast<int>(now.size())) {
            now[static_cast<std::size_t>(index)] = value;
        }
    }
    const double aspect = aspectOf(frame);
    const BezierPath::Vertex at = RotoMotion::at(moved, aspect).back(BezierPath::Vertex{now[MaskValues::CenterX], now[MaskValues::CenterY]});
    const LocalMotion local = LocalMotion::of(*moved, at, aspect);
    std::vector<std::pair<int, float>> own;
    bool center = false;
    for (const auto& [index, value] : shown) {
        if (index == MaskValues::CenterX || index == MaskValues::CenterY) {
            center = true;
        } else if (index == MaskValues::rotationOf(source->effectId)) {
            own.emplace_back(index, turned(value - local.degrees));
        } else if (kind() != Kind::Gradient && (index == MaskValues::Width || index == MaskValues::Height) && local.scale > 0.0) {
            own.emplace_back(index, static_cast<float>(value / local.scale));
        } else {
            own.emplace_back(index, value);
        }
    }
    if (center) { // a turned picture moves both
        own.emplace_back(MaskValues::CenterX, at[0]);
        own.emplace_back(MaskValues::CenterY, at[1]);
    }
    return own;
}

void GradeWindow::edit(const std::vector<std::pair<int, float>>& changes, std::int64_t frame) {
    if (const EffectInstance* source = node()) {
        EffectInstance changed = *source;
        for (const auto& [index, value] : changes) {
            changed.editValue(index, value, frame, true);
        }
        shape = {};
        shape.append(std::move(changed));
    }
}

std::shared_ptr<const RotoDocument> GradeWindow::path() const {
    const EffectInstance* source = node();
    return source && source->roto ? source->roto : std::make_shared<const RotoDocument>(RotoDocument::ellipse());
}

void GradeWindow::edit(const ShapeEdit& change, const GradeFrame& frame) {
    if (kind() != Kind::Path) {
        return;
    }
    auto changed = std::make_shared<RotoDocument>(*path());
    for (RotoLayer& layer : changed->layers) {
        layer.follow = true; // as it is drawn
    }
    changed->apply(change, frame.context.sourceFrame, RotoMotion::at(motion(frame), aspectOf(frame)), RotoShape::Edit::Key);
    shape.setRoto(0, std::move(changed));
}

bool GradeWindow::hasKey(std::int64_t frame) const {
    const EffectInstance* source = node();
    if (!source) {
        return false;
    }
    if (kind() == Kind::Path) {
        const std::shared_ptr<const RotoDocument> document = path();
        return std::any_of(document->shapes.begin(), document->shapes.end(), [frame](const RotoShape& s) { return s.hasKey(frame); });
    }
    return source->animation.hasKey(MaskValues::CenterX, frame);
}

void GradeWindow::toggleKey(std::int64_t frame) {
    const EffectInstance* source = node();
    if (!source) {
        return;
    }
    const bool remove = hasKey(frame);
    if (kind() == Kind::Path) {
        auto changed = std::make_shared<RotoDocument>(*path());
        for (RotoShape& s : changed->shapes) {
            if (s.hasKey(frame) == remove) {
                s.toggleKey(frame);
            }
        }
        shape.setRoto(0, std::move(changed));
        return;
    }
    EffectInstance changed = *source;
    std::vector<int> values{MaskValues::CenterX, MaskValues::CenterY, MaskValues::rotationOf(source->effectId),
                            MaskValues::featherOf(source->effectId)};
    if (kind() != Kind::Gradient) {
        values.insert(values.end(), {MaskValues::Width, MaskValues::Height});
    }
    for (const int value : values) {
        if (changed.animation.hasKey(value, frame) == remove) {
            changed.toggleKey(value, frame);
        }
    }
    shape = {};
    shape.append(std::move(changed));
}

std::vector<std::int64_t> GradeWindow::keyFrames() const {
    std::vector<std::int64_t> frames;
    if (const EffectInstance* source = node()) {
        frames = source->animation.keyFrames();
        if (kind() == Kind::Path) {
            const std::vector<std::int64_t> drawn = path()->keyFrames();
            frames.insert(frames.end(), drawn.begin(), drawn.end());
        }
    }
    std::sort(frames.begin(), frames.end());
    frames.erase(std::unique(frames.begin(), frames.end()), frames.end());
    return frames;
}

KeyframeInterpolation GradeWindow::interpolationAt(std::int64_t frame) const {
    const EffectInstance* source = node();
    const KeyframeTrack* track = source ? source->animation.track(MaskValues::CenterX) : nullptr;
    const Keyframe* key = track ? track->at(frame) : nullptr;
    return key ? key->interpolation : KeyframeInterpolation::Linear;
}

void GradeWindow::setInterpolation(std::int64_t frame, KeyframeInterpolation interpolation) {
    if (!node()) {
        return;
    }
    EffectInstance changed = *node();
    for (int value = 0; value < static_cast<int>(changed.values.size()); ++value) {
        const KeyframeTrack* track = changed.animation.track(value);
        if (const Keyframe* key = track ? track->at(frame) : nullptr) {
            KeyframeTrack next = *track;
            next.set(frame, key->value, interpolation);
            changed.animation.setTrack(value, std::move(next));
        }
    }
    shape = {};
    shape.append(std::move(changed));
}

QJsonObject GradeWindow::toJson() const {
    QJsonObject object{{QStringLiteral("shape"), shape.toJson()}};
    if (tracker != 0) {
        object.insert(QStringLiteral("tracker"), tracker);
    }
    return object;
}

GradeWindow GradeWindow::fromJson(const QJsonObject& object) {
    GradeWindow window;
    const EffectStack stack = EffectStack::fromJson(object.value(QStringLiteral("shape")).toArray());
    for (const EffectInstance& instance : stack.instances()) {
        window.shape = {};
        window.shape.append(instance);
        if (window.isActive()) {
            window.tracker = std::max(0, object.value(QStringLiteral("tracker")).toInt());
            return window;
        }
    }
    return {};
}
