#include "FieldBrush.h"

#include "backend/Simulation/SimulationRecipe.h"

#include <QColor>
#include <QPainter>

#include <algorithm>
#include <cmath>

namespace {

constexpr int DotsAlong = 18; // the longest edge of what is painted
constexpr float LeastWay = 0.2F; // between two points of a stroke, of its radius

const QColor Paint(255, 176, 64);
const QColor Eraser(150, 200, 255);

bool same(const Vec3& a, const Vec3& b) { return a.x == b.x && a.y == b.y && a.z == b.z; }

} // namespace

bool FieldBrush::Setup::operator==(const Setup& o) const {
    return node == o.node && container == o.container && text == o.text && brush.radius == o.brush.radius && brush.strength == o.brush.strength &&
           brush.softness == o.brush.softness && brush.erases == o.brush.erases && same(centre, o.centre) && same(size, o.size) && vectors == o.vectors;
}

bool FieldBrush::set(const std::optional<Setup>& setup) {
    if (setup == setup_) {
        return false;
    }
    const bool painted = setup && (!setup_ || setup->text != setup_->text || setup->vectors != setup_->vectors || !same(setup->centre, setup_->centre) || !same(setup->size, setup_->size));
    if (!setup || (setup_ && setup->node != setup_->node)) {
        cancel();
        pointer_.reset();
    }
    setup_ = setup;
    if (!setup_) {
        strokes_ = {};
        dots_.clear();
    } else if (painted) {
        strokes_ = FieldStrokes::parse(setup_->text);
        sample();
    }
    return true;
}

void FieldBrush::sample() {
    dots_.clear();
    const Vec3 half = setup_->size * 0.5F;
    Vec3 low{1e30F, 1e30F, 1e30F};
    Vec3 high = low * -1.0F;
    for (const FieldStroke& stroke : strokes_.strokes) {
        for (const Vec3& p : stroke.points) {
            low = {std::min(low.x, p.x - stroke.radius), std::min(low.y, p.y - stroke.radius), std::min(low.z, p.z - stroke.radius)};
            high = {std::max(high.x, p.x + stroke.radius), std::max(high.y, p.y + stroke.radius), std::max(high.z, p.z + stroke.radius)};
        }
    }
    const Vec3 size = high - low;
    const float cell = std::max({size.x, size.y, size.z}) / static_cast<float>(DotsAlong);
    const PaintedField field = strokes_.painted(setup_->centre - half, setup_->centre + half, cell, setup_->vectors);
    if (field.isEmpty()) {
        return;
    }
    const std::size_t samples = field.values.size() / static_cast<std::size_t>(field.parts);
    const auto valueAt = [&](std::size_t i) {
        return field.parts == 3 ? Vec3{field.values[i], field.values[samples + i], field.values[2 * samples + i]} : Vec3{field.values[i], 0.0F, 0.0F};
    };
    float most = 0.0F;
    for (std::size_t i = 0; i < samples; ++i) {
        most = std::max(most, length(valueAt(i)));
    }
    std::size_t i = 0;
    for (std::int32_t z = 0; z < field.size[2]; ++z) {
        for (std::int32_t y = 0; y < field.size[1]; ++y) {
            for (std::int32_t x = 0; x < field.size[0]; ++x, ++i) {
                const Vec3 value = valueAt(i);
                const float share = length(value) / std::max(most, 1e-12F);
                if (share > 0.08F) {
                    dots_.push_back({field.origin + Vec3{static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)} * field.cell,
                                     field.parts == 3 ? value * (1.6F * field.cell / most) : Vec3{}, share});
                }
            }
        }
    }
}

Mat4 FieldBrush::toWorld(const World& world) const {
    const Scene3D* scene = world.scene;
    for (std::size_t i = 0; scene && i < scene->nodeCount() && i < world.places->size(); ++i) {
        if (scene->kind[i] == SceneNodeKind::Simulation) {
            const SceneSimulation& simulation = scene->simulations[static_cast<std::size_t>(std::max(scene->payload[i], 0))];
            if (simulation.recipe && simulation.recipe->node == setup_->container) {
                return (*world.places)[i];
            }
        }
    }
    return Mat4::identity();
}

std::optional<Vec3> FieldBrush::placeAt(const World& world, const QPointF& at) const {
    const ViewRay ray = viewRay(world.view, static_cast<float>(at.x()), static_cast<float>(at.y()));
    const Mat4 place = toWorld(world);
    std::optional<float> depth = world.scene ? surfaceAlong(*world.scene, *world.places, ray) : std::nullopt;
    if (!depth) { // in the air: the plane before the camera through the last point
        const Vec3 through = transformPoint(place, stroke_.points.empty() ? setup_->centre : stroke_.points.back());
        const ViewRay middle = viewRay(world.view, 0.5F * static_cast<float>(world.view.width), 0.5F * static_cast<float>(world.view.height));
        const float ahead = dot(ray.direction, middle.direction);
        const float distance = dot(through - ray.origin, middle.direction) / std::max(ahead, 1e-3F);
        if (!(distance > 0.0F)) {
            return std::nullopt;
        }
        depth = distance;
    }
    return transformPoint(inverted(place), ray.origin + ray.direction * *depth);
}

void FieldBrush::hover(const World& world, const QPointF& at) { pointer_ = setup_ ? placeAt(world, at) : std::nullopt; }

void FieldBrush::press(const World& world, const QPointF& at) {
    hover(world, at);
    if (pointer_) {
        stroke_ = setup_->brush;
        stroke_.points = {*pointer_};
    }
}

void FieldBrush::move(const World& world, const QPointF& at) {
    hover(world, at);
    if (isDrawing() && pointer_ && stroke_.points.size() < FieldStroke::MostPoints && length(*pointer_ - stroke_.points.back()) >= LeastWay * stroke_.radius) {
        stroke_.points.push_back(*pointer_);
    }
}

void FieldBrush::release() {
    if (!isDrawing()) {
        return;
    }
    FieldStrokes painted = strokes_;
    painted.strokes.push_back(std::move(stroke_));
    stroke_ = {};
    hand(std::move(painted));
}

void FieldBrush::removeLast() {
    if (setup_ && !isDrawing() && !strokes_.strokes.empty()) {
        FieldStrokes fewer = strokes_;
        fewer.strokes.pop_back();
        hand(std::move(fewer));
    }
}

void FieldBrush::hand(FieldStrokes strokes) {
    if (handler_ && setup_) {
        const int node = setup_->node;
        handler_(node, strokes.text()); // comes back through set()
    }
}

void FieldBrush::paint(QPainter& painter, const World& world) const {
    if (!setup_) {
        return;
    }
    const Mat4 place = toWorld(world);
    const auto onScreen = [&](const Vec3& p) -> std::optional<QPointF> {
        const std::optional<std::array<float, 2>> at = screenPoint(world.view, transformPoint(place, p));
        return at ? std::optional(QPointF(static_cast<qreal>((*at)[0]), static_cast<qreal>((*at)[1]))) : std::nullopt;
    };
    const auto line = [&](const Vec3& a, const Vec3& b) {
        const std::optional<QPointF> from = onScreen(a);
        const std::optional<QPointF> to = onScreen(b);
        if (from && to) {
            painter.drawLine(*from, *to);
        }
    };
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(QPen(QColor(176, 186, 84, 170), 1.0, Qt::DashLine)); // the box: nothing is kept outside of it
    const auto corner = [&](int c) {
        return setup_->centre + Vec3{((c & 1) ? 0.5F : -0.5F) * setup_->size.x, ((c & 2) ? 0.5F : -0.5F) * setup_->size.y, ((c & 4) ? 0.5F : -0.5F) * setup_->size.z};
    };
    for (int c = 0; c < 8; ++c) {
        for (const int bit : {1, 2, 4}) {
            if ((c & bit) == 0) {
                line(corner(c), corner(c | bit));
            }
        }
    }
    for (const Dot& dot : dots_) {
        QColor color = Paint;
        color.setAlphaF(0.25F + 0.55F * dot.share);
        if (setup_->vectors) {
            painter.setPen(QPen(color, 1.4));
            line(dot.at, dot.at + dot.way);
        } else if (const std::optional<QPointF> at = onScreen(dot.at)) {
            painter.setPen(Qt::NoPen);
            painter.setBrush(color);
            painter.drawEllipse(*at, 2.0, 2.0);
        }
    }
    painter.setBrush(Qt::NoBrush);
    const QColor own = setup_->brush.erases ? Eraser : Paint;
    // As wide on the screen as the brush is there.
    const auto radiusAt = [&](const Vec3& p) {
        const std::optional<QPointF> centre = onScreen(p);
        const ViewRay toward = viewRay(world.view, centre ? static_cast<float>(centre->x()) : 0.0F, centre ? static_cast<float>(centre->y()) : 0.0F);
        const Vec3 side = normalized(cross(toward.direction, std::abs(toward.direction.y) < 0.9F ? Vec3{0.0F, 1.0F, 0.0F} : Vec3{1.0F, 0.0F, 0.0F}));
        const Vec3 inWorld = transformPoint(place, p);
        const float scale = length(transformPoint(place, p + Vec3{1.0F, 0.0F, 0.0F}) - inWorld);
        const std::optional<std::array<float, 2>> edge = screenPoint(world.view, inWorld + side * (setup_->brush.radius * scale));
        return centre && edge ? std::hypot(static_cast<qreal>((*edge)[0]) - centre->x(), static_cast<qreal>((*edge)[1]) - centre->y()) : 0.0;
    };
    if (isDrawing()) {
        QColor wash = own;
        wash.setAlpha(90);
        painter.setPen(QPen(wash, std::max(2.0 * radiusAt(stroke_.points.back()), 2.0), Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        QPolygonF way;
        for (const Vec3& p : stroke_.points) {
            if (const std::optional<QPointF> at = onScreen(p)) {
                way << *at;
            }
        }
        way.size() > 1 ? painter.drawPolyline(way) : painter.drawPoints(way);
    }
    if (pointer_) {
        if (const std::optional<QPointF> at = onScreen(*pointer_)) {
            const qreal radius = radiusAt(*pointer_);
            painter.setPen(QPen(own, 1.6));
            painter.drawEllipse(*at, radius, radius);
            painter.setPen(QPen(own, 1.0, Qt::DotLine));
            painter.drawEllipse(*at, radius * (1.0 - static_cast<qreal>(setup_->brush.softness)), radius * (1.0 - static_cast<qreal>(setup_->brush.softness)));
        }
    }
}
