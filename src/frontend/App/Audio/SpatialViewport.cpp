#include "SpatialViewport.h"

#include "MeterScale.h"
#include "App/Color/Controls/FineDrag.h"
#include "App/Theme/UiMetrics.h"

#include <QApplication>
#include <QHelpEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QToolTip>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <optional>
#include <utility>

namespace {

constexpr double NodeSize = 6.0;
constexpr double GrabDistance = 12.0;
constexpr double RadiusStep = 0.05; // per wheel notch
constexpr int PathStepLimit = 400;  // points of a drawn path
constexpr int TrailFrames = 24;     // how far back the way behind a node is lit
constexpr double FieldRadius = 0.55;
constexpr float AudibleShare = 0.02F; // -34 dB: quieter speakers get no line

const QColor Background(0x1b, 0x1e, 0x22);
const QColor GridColor(0x34, 0x39, 0x40);
const QColor DomeColor(0x4a, 0x52, 0x5c);
const QColor SpeakerColor(0x9a, 0xa3, 0xad);
const QColor SilentLevel(0x5c, 0x63, 0x6b); // of a speaker that is not heard

QFont speakerFont(const QFont& base) {
    QFont font = base;
    font.setPointSizeF(font.pointSizeF() * 0.85);
    return font;
}

double length(const QPointF& vector) {
    return std::hypot(vector.x(), vector.y());
}

// A circle of the room: `at(angle)` gives its points.
template<typename At>
void drawRing(QPainter& painter, At at, double from = 0.0, double to = 2.0 * SpatialProjection::Pi) {
    constexpr int Steps = 48;
    std::array<QPointF, Steps + 1> points;
    for (int step = 0; step <= Steps; ++step) {
        points[static_cast<std::size_t>(step)] = at(from + (to - from) * step / Steps);
    }
    painter.drawPolyline(points.data(), Steps + 1);
}

} // namespace

SpatialViewport::SpatialViewport(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("spatialViewport"));
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    setMouseTracking(false);
    shownDb_.fill(MeterScale::FloorDb);
    panner_ = &SpatialPanner::forLayout(speakers_);
}

void SpatialViewport::setRoute(Route route) {
    route_ = std::move(route);
    update();
}

void SpatialViewport::setSpeakerLevels(const std::array<float, MaxSpeakers>& peaks) {
    bool changed = false;
    for (std::size_t channel = 0; channel < peaks.size(); ++channel) {
        const float shown = MeterScale::next(shownDb_[channel], peaks[channel]);
        changed = changed || shown != shownDb_[channel];
        shownDb_[channel] = shown;
    }
    if (changed) {
        update();
    }
}

void SpatialViewport::hideEvent(QHideEvent* event) {
    shownDb_.fill(MeterScale::FloorDb); // nobody tells a hidden room how they fall
    QWidget::hideEvent(event);
}

void SpatialViewport::setSpeakerStates(const SpeakerStates& states) {
    states_ = states;
    update();
}

QRectF SpatialViewport::speakerBox(int channel) const {
    const Speaker& speaker = speakerLayoutInfo(speakers_).speakers[static_cast<std::size_t>(channel)];
    const QFont small = speakerFont(font());
    const QSizeF size(UiMetrics::textWidth(small, QStringLiteral("Lssm")) + 6.0, UiMetrics::lineHeight(small) + 5.0);
    if (speaker.lowFrequency) {
        return {QPointF(8.0, 8.0), size};
    }
    const double azimuth = speaker.azimuth * SpatialProjection::Pi / 180.0;
    const double elevation = speaker.elevation * SpatialProjection::Pi / 180.0;
    const QPointF pixel = projection().project(std::sin(azimuth) * std::cos(elevation),
                                               std::cos(azimuth) * std::cos(elevation), std::sin(elevation)).pixel;
    return {pixel - QPointF(size.width(), size.height()) / 2.0, size};
}

int SpatialViewport::speakerAt(const QPointF& pixel) const {
    int nearest = -1;
    double best = 1e9;
    for (int channel = 0; channel < speakerCount(speakers_); ++channel) {
        const QRectF box = speakerBox(channel);
        const double distance = length(box.center() - pixel);
        if (box.contains(pixel) && distance < best) {
            best = distance;
            nearest = channel;
        }
    }
    return nearest;
}

bool SpatialViewport::event(QEvent* event) {
    if (event->type() == QEvent::ToolTip) {
        const auto* help = static_cast<QHelpEvent*>(event);
        const int channel = speakerAt(help->pos());
        if (channel < 0) {
            QToolTip::hideText();
        } else {
            QToolTip::showText(help->globalPos(),
                               tr("%1: click sends the chosen track to this speaker alone,\n"
                                  "Shift + click adds or removes it, right click: level, solo, mute")
                                   .arg(QString::fromLatin1(speakerLayoutInfo(speakers_).speakers[static_cast<std::size_t>(channel)].label)), this);
        }
        return true;
    }
    return QWidget::event(event);
}

void SpatialViewport::setLayout(SpeakerLayout layout) {
    if (speakers_ != layout) {
        shownDb_.fill(MeterScale::FloorDb); // the channels are other speakers now
    }
    speakers_ = layout;
    panner_ = &SpatialPanner::forLayout(layout);
    invalidate();
}

void SpatialViewport::setNodes(std::vector<Node> nodes) {
    nodes_ = std::move(nodes);
    order_.clear(); // points into the old nodes
    order_.reserve(nodes_.size());
    invalidate();
}

void SpatialViewport::setSelected(int trackId) {
    selected_ = trackId;
    invalidate();
}

void SpatialViewport::setPlayhead(int frame) {
    if (playhead_ == frame) {
        return;
    }
    playhead_ = frame;
    // Nodes that stand still look the same at every frame.
    if (std::any_of(nodes_.begin(), nodes_.end(),
                    [](const Node& node) {
                        return node.source == Source::Field ? node.turn.isAnimated() : node.path.isAnimated();
                    })) {
        update();
    }
}

void SpatialViewport::setPerspective(bool perspective) {
    view_.perspective = perspective;
    invalidate();
}

SpatialProjection SpatialViewport::projection() const {
    SpatialProjection view = view_;
    view.size = QSizeF(size());
    return view;
}

QPointF SpatialViewport::radiusHandle(const SpatialProjection& view,
                                      const SpatialPosition& position) {
    const SpatialProjection::Point point = view.project(position);
    // Outside the node even at radius 0.
    return point.pixel + QPointF(NodeSize + 6.0 + position.radius * point.scale, 0.0);
}

const SpatialViewport::Node* SpatialViewport::find(int trackId) const {
    const auto found = std::find_if(nodes_.begin(), nodes_.end(),
                                    [trackId](const Node& node) {
                                        return node.trackId == trackId && node.source != Source::Field;
                                    });
    return found != nodes_.end() ? &*found : nullptr;
}

const SpatialViewport::Node* SpatialViewport::nodeAt(const QPointF& pixel) const {
    const SpatialProjection view = projection();
    const Node* nearest = nullptr;
    double best = GrabDistance;
    for (const Node& node : nodes_) {
        if (node.source == Source::Field) {
            continue;
        }
        // The selected node wins where two lie on top of each other.
        const double distance = length(view.project(positionOf(node)).pixel - pixel) -
            (node.trackId == selected_ ? 1.0 : 0.0);
        if (distance < best) {
            best = distance;
            nearest = &node;
        }
    }
    return nearest;
}

void SpatialViewport::mousePressEvent(QMouseEvent* event) {
    const int speaker = speakerAt(event->position());
    if (event->button() == Qt::RightButton && speaker >= 0 && speakerHandler_) {
        speakerHandler_(speaker, SpeakerClick::Menu, event->globalPosition().toPoint());
    }
    if (event->button() != Qt::LeftButton) {
        return;
    }
    const SpatialProjection view = projection();
    last_ = event->position();
    pressed_ = last_;
    if (speaker >= 0) {
        // The dot of another track on the box is there to be chosen.
        const Node* node = nodeAt(last_);
        if (!node || node->trackId == selected_ || length(view.project(positionOf(*node)).pixel - last_) > NodeSize) {
            drag_ = Drag::Speaker;
            pressedSpeaker_ = speaker;
            return;
        }
    }
    const Node* selected = find(selected_);
    if (selected &&
        length(radiusHandle(view, positionOf(*selected)) - last_) < NodeSize) {
        drag_ = Drag::Radius;
        return;
    }
    if (const Node* node = nodeAt(last_)) {
        drag_ = Drag::Move;
        grabOffset_ = view.project(positionOf(*node)).pixel - last_;
        const int trackId = node->trackId;
        if (trackId != selected_) {
            setSelected(trackId);
            if (selectHandler_) {
                selectHandler_(trackId);
            }
        }
        return;
    }
    drag_ = view_.perspective ? Drag::Orbit : Drag::None;
}

void SpatialViewport::mouseMoveEvent(QMouseEvent* event) {
    const QPointF mouse = event->position();
    if (drag_ == Drag::Speaker) {
        if (length(mouse - pressed_) < QApplication::startDragDistance()) {
            return;
        }
        // Not a click: what lies on the box goes with the mouse.
        const Node* const under = nodeAt(pressed_);
        drag_ = under ? Drag::Move : view_.perspective ? Drag::Orbit : Drag::None;
        if (under) {
            grabOffset_ = projection().project(positionOf(*under)).pixel - pressed_;
            if (under->trackId != selected_) {
                const int trackId = under->trackId;
                setSelected(trackId);
                if (selectHandler_) {
                    selectHandler_(trackId);
                }
            }
        }
    }
    const QPointF moved = mouse - last_;
    last_ = mouse;
    if (drag_ == Drag::Orbit) {
        view_.orbit(-moved.x() * 0.5, moved.y() * 0.5);
        invalidate();
        return;
    }
    const Node* node = find(selected_);
    if (drag_ == Drag::None || !node || !moveHandler_) {
        return;
    }
    const SpatialProjection view = projection();
    SpatialPosition position = positionOf(*node);
    if (drag_ == Drag::Radius) {
        const SpatialProjection::Point centre = view.project(position);
        position.radius = static_cast<float>(
            (length(mouse - centre.pixel) - NodeSize - 6.0) / centre.scale);
    } else if (view.perspective && event->modifiers().testFlag(Qt::ShiftModifier)) {
        position.z += static_cast<float>(view.heightFor(-moved.y(), position));
        // Letting go of Shift goes on from here instead of jumping back.
        grabOffset_ = view.project(position.clamped()).pixel - mouse;
    } else if (const auto point = view.floorPoint(mouse + grabOffset_, position.z)) {
        position.x = static_cast<float>(point->x());
        position.y = static_cast<float>(point->y());
    }
    moveHandler_(selected_, position.clamped());
}

void SpatialViewport::mouseReleaseEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton) {
        const bool clicked = drag_ == Drag::Speaker;
        drag_ = Drag::None;
        if (clicked && speakerHandler_) {
            speakerHandler_(pressedSpeaker_,
                            event->modifiers().testFlag(Qt::ShiftModifier) ? SpeakerClick::Toggle : SpeakerClick::Assign,
                            event->globalPosition().toPoint());
        }
    }
}

void SpatialViewport::wheelEvent(QWheelEvent* event) {
    // Shift turns the wheel sideways on some systems.
    const QPoint angle = event->angleDelta();
    const double notches = (angle.y() != 0 ? angle.y() : angle.x()) / 120.0;
    const Node* node = nodeAt(event->position());
    if (!node && !view_.perspective) {
        node = find(selected_);
    }
    if (node && moveHandler_) {
        SpatialPosition position = positionOf(*node);
        position.radius +=
            static_cast<float>(notches * RadiusStep * FineDrag::scale(event->modifiers()));
        moveHandler_(node->trackId, position.clamped());
    } else if (view_.perspective) {
        view_.zoom(notches);
        invalidate();
    }
    event->accept();
}

QString SpatialViewport::noticeFor(const Node& node) const {
    if (node.source == Source::Bed) {
        // It can be dragged and keyed, but nobody would hear it.
        return tr("%1 is a bed: every channel stays on its speaker, moving it is not heard.\n"
                  "Choose \"3D object\" under its mode in the mixer to move it.").arg(node.name);
    }
    if (pathHeld_) {
        return tr("The path of %1 has a key at the edge of the room and cannot move further as a whole.\n"
                  "Switch Auto-Key on to set a key here.").arg(node.name);
    }
    if (node.inRoom && speakers_ == SpeakerLayout::Stereo) {
        return tr("The project is Stereo: only left and right have a speaker.\n"
                  "Choose 5.1 to 9.1 in the master strip to play behind, beside and above.");
    }
    return {};
}

void SpatialViewport::setPathHeld(bool held) {
    if (pathHeld_ != held) {
        pathHeld_ = held;
        update();
    }
}

void SpatialViewport::paintEvent(QPaintEvent*) {
    const SpatialProjection view = projection();
    if (backdrop_.isNull() || backdrop_.deviceIndependentSize() != view.size) {
        drawBackdrop(view);
    }
    QPainter painter(this);
    painter.drawPixmap(0, 0, backdrop_);
    painter.setRenderHint(QPainter::Antialiasing);
    drawRoute(painter);
    order_.clear();
    for (const Node& node : nodes_) {
        if (node.source == Source::Field) {
            drawField(painter, view, node);
        } else {
            drawShares(painter, view, node);
            order_.emplace_back(view.project(positionOf(node)).depth, &node);
        }
        drawTrail(painter, view, node);
    }
    drawSpeakers(painter, view);
    // From back to front; at the same depth as they were given.
    std::sort(order_.begin(), order_.end(), [](const auto& a, const auto& b) {
        return a.first != b.first ? a.first > b.first : a.second < b.second;
    });
    for (const auto& [depth, node] : order_) {
        drawNode(painter, view, *node);
    }
    const Node* const chosen = find(selected_);
    if (const QString notice = chosen ? noticeFor(*chosen) : QString(); !notice.isEmpty()) {
        const QRect space = rect().adjusted(8, 8, -8, -8);
        constexpr int Flags = Qt::AlignHCenter | Qt::AlignBottom | Qt::TextWordWrap;
        const QRect box = painter.fontMetrics().boundingRect(space, Flags, notice).adjusted(-6, -4, 6, 4);
        painter.fillRect(box, QColor(0x5a, 0x3c, 0x10, 0xe6));
        painter.setPen(QColor(0xff, 0xd0, 0x70));
        painter.drawText(space, Flags, notice);
    }
    if (nodes_.empty() && !route_.active) {
        painter.setPen(SpeakerColor);
        painter.drawText(rect().adjusted(8, 8, -8, -8),
                         Qt::AlignHCenter | Qt::AlignBottom | Qt::TextWordWrap,
                         tr("Set a track to Surround (3D) in the mixer to place it here."));
    }
}

void SpatialViewport::invalidate() {
    backdrop_ = QPixmap();
    update();
}

void SpatialViewport::drawBackdrop(const SpatialProjection& view) {
    backdrop_ = QPixmap(size() * devicePixelRatio());
    backdrop_.setDevicePixelRatio(devicePixelRatio());
    backdrop_.fill(Background);
    QPainter painter(&backdrop_);
    painter.setFont(font());
    painter.setRenderHint(QPainter::Antialiasing);
    drawRoom(painter, view);
    for (const Node& node : nodes_) {
        drawPath(painter, view, node);
    }
}

void SpatialViewport::drawRoom(QPainter& painter, const SpatialProjection& view) const {
    const auto at = [&](double x, double y, double z) { return view.project(x, y, z).pixel; };
    painter.setPen(QPen(GridColor, 1.0));
    for (int line = -4; line <= 4; ++line) {
        const double offset = line / 4.0;
        painter.drawLine(at(offset, -1.0, 0.0), at(offset, 1.0, 0.0));
        painter.drawLine(at(-1.0, offset, 0.0), at(1.0, offset, 0.0));
    }
    // The circle of the speakers; in perspective the dome over it.
    painter.setPen(QPen(DomeColor, 1.0));
    drawRing(painter, [&](double a) { return at(std::sin(a), std::cos(a), 0.0); });
    if (view.perspective) {
        painter.setPen(QPen(DomeColor, 1.0, Qt::DotLine));
        for (const double elevation : {30.0, 60.0}) {
            const double angle = elevation * SpatialProjection::Pi / 180.0;
            drawRing(painter, [&](double a) {
                return at(std::sin(a) * std::cos(angle), std::cos(a) * std::cos(angle), std::sin(angle));
            });
        }
        for (const double azimuth : {0.0, 45.0, 90.0, 135.0}) {
            const double turn = azimuth * SpatialProjection::Pi / 180.0;
            drawRing(painter, [&](double a) {
                return at(std::sin(turn) * std::cos(a), std::cos(turn) * std::cos(a), std::sin(a));
            }, 0.0, SpatialProjection::Pi);
        }
    }
    // The listener, looking to the front.
    painter.setPen(QPen(SpeakerColor, 1.5));
    painter.setBrush(Qt::NoBrush);
    drawRing(painter, [&](double a) { return at(0.07 * std::sin(a), 0.07 * std::cos(a), 0.0); });
    painter.drawPolyline(QPolygonF{at(-0.03, 0.065, 0.0), at(0.0, 0.12, 0.0), at(0.03, 0.065, 0.0)});
    // Above the box of the centre speaker, which may stand there; below it where
    // the room begins at the edge.
    const QSizeF front(UiMetrics::textWidth(font(), tr("Front")) + 4.0, UiMetrics::lineHeight(font()));
    const double boxHalf = (UiMetrics::lineHeight(speakerFont(font())) + 5.0) / 2.0;
    const QPointF centre = at(0.0, 1.0, 0.0);
    const double above = centre.y() - boxHalf - 2.0 - front.height();
    painter.drawText(QRectF(QPointF(centre.x() - front.width() / 2.0, above >= 0.0 ? above : centre.y() + boxHalf + 2.0), front),
                     Qt::AlignCenter, tr("Front"));
}

void SpatialViewport::drawSpeakers(QPainter& painter, const SpatialProjection& view) const {
    const SpeakerLayoutInfo& info = speakerLayoutInfo(speakers_);
    const std::uint32_t silent = states_.silent();
    painter.save();
    painter.setFont(speakerFont(painter.font()));
    for (int index = 0; index < info.channels; ++index) {
        const auto channel = static_cast<std::size_t>(index);
        const Speaker& speaker = info.speakers[channel];
        const QRectF box = speakerBox(index);
        if (view.perspective && speaker.elevation > 0.0F) {
            const double azimuth = speaker.azimuth * SpatialProjection::Pi / 180.0;
            const double reach = std::cos(speaker.elevation * SpatialProjection::Pi / 180.0);
            painter.setPen(QPen(DomeColor, 1.0, Qt::DashLine));
            painter.drawLine(box.center(), view.project(std::sin(azimuth) * reach, std::cos(azimuth) * reach, 0.0).pixel);
        }
        const bool assigned = route_.active && route_.sends.gainDb(speaker.maskBit).has_value();
        if (assigned) {
            for (const double glow : {5.0, 3.0}) {
                QColor halo = route_.color;
                halo.setAlpha(60);
                painter.setPen(Qt::NoPen);
                painter.setBrush(halo);
                painter.drawRoundedRect(box.adjusted(-glow, -glow, glow, glow), 3.0 + glow, 3.0 + glow);
            }
        }
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(0x2f, 0x35, 0x3d));
        painter.drawRoundedRect(box, 3.0, 3.0);
        // The level fills the box from below; full at 0 dBFS. The same box again with
        // a hard edge in its colour: the fill keeps the corners.
        const float level = shownDb_[channel];
        const double filled = std::clamp(static_cast<double>(1.0F - level / MeterScale::FloorDb), 0.0, 1.0);
        if (filled > 0.0) {
            const QColor color = (silent >> index & 1U) != 0 ? SilentLevel
                                 : level > 0.0F                 ? MeterScale::Over.darker(125)
                                 : level > MeterScale::LoudDb   ? MeterScale::Loud.darker(145)
                                                                : MeterScale::Good.darker(145);
            QLinearGradient fill(box.bottomLeft(), box.topLeft());
            fill.setColorAt(0.0, color);
            fill.setColorAt(filled, color);
            if (filled < 0.999) {
                fill.setColorAt(filled + 0.001, Qt::transparent);
            }
            painter.setBrush(fill);
            painter.drawRoundedRect(box, 3.0, 3.0);
        }
        const bool muted = states_.isMuted(index);
        const bool heard = (silent >> index & 1U) == 0;
        const bool soloed = states_.isSoloed(index);
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen(soloed ? QColor(0xe0, 0xc2, 0x4a) : assigned ? route_.color.lighter(130) : SpeakerColor, assigned || soloed ? 2.0 : 1.0));
        painter.drawRoundedRect(box, 3.0, 3.0);
        painter.setPen(heard ? QColor(0xf4, 0xf6, 0xf8) : QColor(0xa6, 0xac, 0xb4));
        painter.drawText(box, Qt::AlignCenter, QString::fromLatin1(speaker.label));
        if (muted) {
            painter.setPen(QPen(QColor(0xd0, 0x3c, 0x3c), 1.5));
            painter.drawLine(box.bottomLeft() + QPointF(2.0, -2.0), box.topRight() + QPointF(-2.0, 2.0));
        }
    }
    painter.restore();
}

// The Direct track over the listener, with a line to each of its speakers, the
// stronger the louder it goes there.
void SpatialViewport::drawRoute(QPainter& painter) const {
    if (!route_.active) {
        return;
    }
    const SpeakerLayoutInfo& info = speakerLayoutInfo(speakers_);
    const QPointF from = projection().project(0.0, 0.3, 0.0).pixel;
    for (int channel = 0; channel < info.channels; ++channel) {
        const std::optional<float> gain = route_.sends.gainDb(info.speakers[static_cast<std::size_t>(channel)].maskBit);
        if (!gain) {
            continue;
        }
        const QPointF to = speakerBox(channel).center();
        QColor glow = route_.color;
        glow.setAlpha(50);
        painter.setPen(QPen(glow, 7.0, Qt::SolidLine, Qt::RoundCap));
        painter.drawLine(from, to);
        glow.setAlpha(static_cast<int>(std::clamp(230.0F + *gain * 5.0F, 70.0F, 255.0F)));
        painter.setPen(QPen(glow, 1.8));
        painter.drawLine(from, to);
    }
    const QRectF chip(from - QPointF(UiMetrics::textWidth(font(), route_.name) / 2.0 + 6.0, UiMetrics::lineHeight(font()) / 2.0 + 2.0),
                      from + QPointF(UiMetrics::textWidth(font(), route_.name) / 2.0 + 6.0, UiMetrics::lineHeight(font()) / 2.0 + 2.0));
    painter.setPen(QPen(route_.color.lighter(130), 1.0));
    painter.setBrush(route_.color.darker(220));
    painter.drawRoundedRect(chip, 4.0, 4.0);
    painter.setPen(QColor(0xf4, 0xf6, 0xf8));
    painter.drawText(chip, Qt::AlignCenter, route_.name);
}

void SpatialViewport::drawPath(QPainter& painter, const SpatialProjection& view,
                               const Node& node) const {
    const std::vector<std::int64_t> keys = node.source == Source::Field ? node.turn.keyFrames() : node.path.keyFrames();
    if (keys.size() < 2) {
        return;
    }
    const std::int64_t first = keys.front();
    const std::int64_t span = keys.back() - first;
    const auto steps = static_cast<int>(std::min<std::int64_t>(span, PathStepLimit));
    QPolygonF line;
    for (int step = 0; step <= steps; ++step) {
        line << pixelAt(view, node, static_cast<double>(first) + static_cast<double>(span) * step / steps);
    }
    QColor color = node.color;
    color.setAlpha(node.trackId == selected_ ? 200 : 90);
    painter.setPen(QPen(color, 1.5));
    painter.setBrush(Qt::NoBrush);
    painter.drawPolyline(line);
    painter.setBrush(color);
    for (const std::int64_t key : keys) {
        const QPointF pixel = pixelAt(view, node, static_cast<double>(key));
        painter.drawPolygon(QPolygonF{pixel + QPointF(0.0, -4.0), pixel + QPointF(4.0, 0.0),
                                      pixel + QPointF(0.0, 4.0), pixel + QPointF(-4.0, 0.0)});
    }
}

QPointF SpatialViewport::pixelAt(const SpatialProjection& view, const Node& node, double frame) const {
    if (node.source != Source::Field) {
        return view.project(node.path.at(frame)).pixel;
    }
    const std::array<float, 3> front = fieldFront(node, frame);
    return view.project(front[0] * FieldRadius, front[1] * FieldRadius, front[2] * FieldRadius).pixel;
}

std::array<float, 3> SpatialViewport::fieldFront(const Node& node, double frame) const noexcept {
    return FieldTurn(node.turn.at(frame))({0.0F, 1.0F, 0.0F});
}

SpatialPanner::Gains SpatialViewport::speakerShares(const Node& node) const noexcept {
    const SpatialPosition position = positionOf(node);
    if (node.source == Source::Mono) {
        return panner_->gains(position);
    }
    SpatialPanner::Gains shares{};
    if (node.source == Source::Stereo) {
        const SpatialPanner::Gains left = panner_->gains(position.stereoHalf(-1.0F));
        const SpatialPanner::Gains right = panner_->gains(position.stereoHalf(1.0F));
        for (std::size_t channel = 0; channel < shares.size(); ++channel) {
            shares[channel] = std::sqrt((left[channel] * left[channel] + right[channel] * right[channel]) / 2.0F);
        }
    }
    return shares;
}

// The way of the last TrailFrames, brighter towards the playhead.
void SpatialViewport::drawTrail(QPainter& painter, const SpatialProjection& view, const Node& node) const {
    if (!(node.source == Source::Field ? node.turn.isAnimated() : node.path.isAnimated())) {
        return;
    }
    QPointF from = pixelAt(view, node, playhead_ - TrailFrames);
    for (int step = 1; step <= TrailFrames; ++step) {
        const QPointF to = pixelAt(view, node, playhead_ - TrailFrames + step);
        if (to != from) {
            const double fresh = static_cast<double>(step) / TrailFrames;
            QColor color = node.color.lighter(140);
            color.setAlphaF(static_cast<float>(0.85 * fresh));
            painter.setPen(QPen(color, 1.0 + 4.0 * fresh, Qt::SolidLine, Qt::RoundCap));
            painter.drawLine(from, to);
        }
        from = to;
    }
}

// Lines to the speakers that play the node; dotted if it is not heard at all.
void SpatialViewport::drawShares(QPainter& painter, const SpatialProjection& view, const Node& node) const {
    const SpatialPanner::Gains shares = speakerShares(node);
    const QPointF from = view.project(positionOf(node)).pixel;
    for (int channel = 0; channel < speakerCount(speakers_); ++channel) {
        const float share = shares[static_cast<std::size_t>(channel)];
        if (share < AudibleShare) {
            continue;
        }
        QColor color = node.color;
        color.setAlphaF(std::min(1.0F, 0.15F + 0.7F * share) * (node.trackId == selected_ ? 1.0F : 0.5F) * (node.audible ? 1.0F : 0.4F));
        painter.setPen(QPen(color, 0.8 + 2.4 * static_cast<double>(share), node.audible ? Qt::SolidLine : Qt::DotLine));
        painter.drawLine(from, speakerBox(channel).center());
    }
}

// A globe that turns with the field: its equator, its two meridians, and the
// arrow to what was in front of the microphone.
void SpatialViewport::drawField(QPainter& painter, const SpatialProjection& view, const Node& node) const {
    const FieldTurn turn(node.turn.at(playhead_));
    const auto at = [&](float x, float y, float z) {
        const std::array<float, 3> point = turn({x, y, z});
        return view.project(point[0] * FieldRadius, point[1] * FieldRadius, point[2] * FieldRadius).pixel;
    };
    const bool selected = node.trackId == selected_;
    QColor color = node.color;
    color.setAlpha(selected ? 170 : 80);
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(color, 1.4));
    drawRing(painter, [&](double a) { return at(static_cast<float>(std::sin(a)), static_cast<float>(std::cos(a)), 0.0F); });
    painter.setPen(QPen(color, 0.9, Qt::DashLine));
    drawRing(painter, [&](double a) { return at(0.0F, static_cast<float>(std::cos(a)), static_cast<float>(std::sin(a))); });
    drawRing(painter, [&](double a) { return at(static_cast<float>(std::cos(a)), 0.0F, static_cast<float>(std::sin(a))); });
    const QPointF tip = at(0.0F, 1.0F, 0.0F);
    painter.setPen(QPen(node.color, selected ? 2.5 : 1.5, Qt::SolidLine, Qt::RoundCap));
    painter.drawLine(view.project(0.0, 0.0, 0.0).pixel, tip);
    painter.drawLine(at(-0.08F, 0.86F, 0.0F), tip);
    painter.drawLine(at(0.08F, 0.86F, 0.0F), tip);
    painter.setPen(QColor(0xe8, 0xeb, 0xef));
    painter.drawText(tip + QPointF(6.0, -6.0), node.name);
}

void SpatialViewport::drawNode(QPainter& painter, const SpatialProjection& view,
                               const Node& node) const {
    const bool selected = node.trackId == selected_;
    const SpatialPosition position = positionOf(node);
    const SpatialProjection::Point point = view.project(position);
    if (view.perspective) {
        // Foot on the floor: where the node stands, and how high.
        const QPointF foot = view.project(position.x, position.y, 0.0).pixel;
        painter.setPen(QPen(node.color, 1.0, Qt::DashLine));
        painter.drawLine(point.pixel, foot);
        painter.drawEllipse(foot, 2.0, 2.0);
    }
    const double radius = position.radius * point.scale;
    if (radius > 0.0) {
        QColor fill = node.color;
        fill.setAlpha(45);
        painter.setPen(QPen(node.color, 1.0));
        if (view.perspective) {
            // A sphere, lit from above.
            QRadialGradient light(point.pixel - QPointF(0.35, 0.35) * radius, radius * 1.4);
            QColor lit = node.color.lighter(150);
            lit.setAlpha(90);
            light.setColorAt(0.0, lit);
            light.setColorAt(1.0, fill);
            painter.setBrush(light);
        } else {
            painter.setBrush(fill);
        }
        painter.drawEllipse(point.pixel, radius, radius);
    }
    painter.setPen(QPen(selected ? QColor(Qt::white) : node.color.darker(160), selected ? 2.0 : 1.0));
    painter.setBrush(node.color);
    painter.drawEllipse(point.pixel, NodeSize, NodeSize);
    if (selected) {
        painter.setPen(QPen(Qt::white, 1.0));
        painter.setBrush(Background);
        painter.drawEllipse(radiusHandle(view, position), 3.5, 3.5);
    }
    painter.setPen(QColor(0xe8, 0xeb, 0xef));
    painter.drawText(point.pixel + QPointF(-NodeSize, -NodeSize - 4.0), node.name);
}
