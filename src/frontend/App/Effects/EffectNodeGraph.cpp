#include "EffectNodeGraph.h"

#include "EffectNodeLayout.h"
#include "App/Timeline/TimelineEffectRules.h"
#include "backend/Effects/Catalog/EffectCatalog.h"
#include "backend/Effects/Stack/SimulationGraph.h"
#include "backend/Effects/Stack/SubnetGraph.h"

#include <QContextMenuEvent>
#include <QDrag>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QFocusEvent>
#include <QApplication>
#include <QHelpEvent>
#include <QToolTip>
#include <QGraphicsPathItem>
#include <QGraphicsScene>
#include <QGraphicsSceneMouseEvent>
#include <QKeyEvent>
#include <QMenu>
#include <QMimeData>
#include <QPainter>
#include <QPainterPathStroker>
#include <QScrollBar>
#include <QStyleOptionGraphicsItem>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <limits>
#include <unordered_map>
#include <unordered_set>
#include <utility>

const char* const EffectNodeGraph::EffectMimeType = "application/x-yosu-effect-id";
const char* const EffectNodeGraph::MediaMimeType = "application/x-yosu-media";
const char* const EffectNodeGraph::NodeMimeType = "application/x-yosu-graph-node";

QByteArray EffectNodeGraph::encodeNode(int endpoint) {
    return QByteArray::number(endpoint);
}

bool EffectNodeGraph::decodeNode(const QMimeData* data, int* endpoint) {
    if (!data || !data->hasFormat(QLatin1String(NodeMimeType))) {
        return false;
    }
    bool ok = false;
    const int value = data->data(QLatin1String(NodeMimeType)).toInt(&ok);
    if (ok && endpoint) {
        *endpoint = value;
    }
    return ok;
}

QByteArray EffectNodeGraph::encodeMedia(const QString& path, const QString& type) {
    return (type + QLatin1Char('\n') + path).toUtf8();
}

bool EffectNodeGraph::decodeMedia(const QMimeData* data, QString* path, QString* type) {
    if (!data || !data->hasFormat(QLatin1String(MediaMimeType))) {
        return false;
    }
    const QString text = QString::fromUtf8(data->data(QLatin1String(MediaMimeType)));
    const qsizetype split = text.indexOf(QLatin1Char('\n'));
    if (split <= 0 || split + 1 >= text.size()) {
        return false;
    }
    *type = text.left(split);
    *path = text.mid(split + 1);
    return true;
}

namespace {

// Stills and videos become media nodes; audio has no picture.
bool acceptsMedia(const QMimeData* data) {
    QString path;
    QString type;
    return EffectNodeGraph::decodeMedia(data, &path, &type) &&
           (type == QLatin1String("image") || type == QLatin1String("video"));
}

} // namespace

namespace {

constexpr qreal NodeGap = 46.0;
constexpr qreal RowGap = 50.0;
constexpr qreal PortRadius = NodeLayout::PortRadius;
constexpr qreal PortGrab = 11.0; // hit radius of a port
constexpr qreal BypassRadius = NodeLayout::BypassRadius;

const QColor ImagePortColour(200, 205, 212);
const QColor MaskPortColour(232, 196, 92);
const QColor ImageOutColour(140, 175, 210);
const QColor CurveColour(110, 214, 160);
const QColor TransformColour(196, 140, 236);
const QColor CameraTrackColour(236, 120, 150);
const QColor DeepColour(92, 128, 232);
const QColor ParticleColour(240, 150, 70);
const QColor VolumeColour(70, 196, 188);
const QColor RigidColour(188, 142, 104);
const QColor LiquidColour(120, 200, 250);
const QColor DeformableColour(224, 122, 122);
const QColor FieldColour(176, 186, 84);

// Colour of a port or wire by what flows: masks yellow, curves green,
// motion (2D tracker transforms) violet, camera tracks (3D tracker) pink, deep blue.
QColor streamColour(EffectStream stream, const QColor& image) {
    return stream == EffectStream::Mask ? MaskPortColour
           : stream == EffectStream::Curve ? CurveColour
           : stream == EffectStream::Transform ? TransformColour
           : stream == EffectStream::CameraTrack ? CameraTrackColour
           : stream == EffectStream::Deep ? DeepColour
           : stream == EffectStream::Particles ? ParticleColour
           : stream == EffectStream::Volume ? VolumeColour
           : stream == EffectStream::Rigid ? RigidColour
           : stream == EffectStream::Liquid ? LiquidColour
           : stream == EffectStream::Deformable ? DeformableColour
           : stream == EffectStream::Field ? FieldColour
                                           : image;
}
const QColor SnapColour(255, 190, 90);
// The canvas: big enough to pan anywhere (the scroll bars are hidden).
constexpr qreal SceneExtent = 100000.0;
// Zoom per wheel unit (120 units = one notch, about 20 %).
constexpr qreal WheelZoomBase = 1.0015;
// Zoom of one shortcut step and pan of one shortcut step in viewport pixels.
constexpr qreal ZoomStep = 1.25;
constexpr qreal PanStep = 80.0;

// Sizes of all nodes of a stack, measured once for a run of autoPlace.
class NodeSizes {
public:
    explicit NodeSizes(const EffectStack& stack)
        : stack_(stack), fonts_(QApplication::font()), mediaIn_(measure(EffectStack::MediaIn)),
          mediaOut_(measure(EffectStack::MediaOut)) {
        nodes_.reserve(stack.instances().size());
        for (const EffectInstance& node : stack.instances()) {
            nodes_.push_back(measure(node.nodeId));
        }
    }
    const QSizeF& of(int endpoint) const {
        return endpoint == EffectStack::MediaIn    ? mediaIn_
               : endpoint == EffectStack::MediaOut ? mediaOut_
                                                   : nodes_[static_cast<std::size_t>(stack_.indexOfNode(endpoint))];
    }

private:
    QSizeF measure(int endpoint) const { return NodeLayout(NodeContent::of(stack_, endpoint), fonts_).size; }

    const EffectStack& stack_;
    NodeFonts fonts_;
    QSizeF mediaIn_;
    QSizeF mediaOut_;
    std::vector<QSizeF> nodes_;
};

// The place of an endpoint; false while it has none.
bool placeOf(const EffectStack& stack, int endpoint, QPointF* point) {
    if (endpoint == EffectStack::MediaIn || endpoint == EffectStack::MediaOut) {
        const EffectGraphPoint& pool =
            endpoint == EffectStack::MediaIn ? stack.mediaInPosition() : stack.mediaOutPosition();
        *point = QPointF(pool.x, pool.y);
        return pool.placed;
    }
    const int index = stack.indexOfNode(endpoint);
    if (index < 0) {
        return false;
    }
    const EffectInstance& node = stack.instances()[static_cast<std::size_t>(index)];
    *point = QPointF(node.x, node.y);
    return node.placed;
}

void place(EffectStack& stack, int endpoint, const QPointF& point) {
    const auto x = static_cast<float>(point.x());
    const auto y = static_cast<float>(point.y());
    if (endpoint == EffectStack::MediaIn) {
        stack.setMediaInPosition(x, y);
    } else if (endpoint == EffectStack::MediaOut) {
        stack.setMediaOutPosition(x, y);
    } else {
        stack.setPosition(stack.indexOfNode(endpoint), x, y);
    }
}

// A graph lies inside.
bool holdsGraph(const EffectStack& stack, int endpoint) {
    return SimulationGraph::opOf(stack, endpoint) == SimulationOp::Subnet || SubnetGraph::isContainer(stack, endpoint);
}

// Everything that stands in one graph: the main one (0) or that of a container.
std::vector<int> endpointsOf(const EffectStack& stack, int container) {
    std::vector<int> endpoints;
    if (container == 0) {
        endpoints = {EffectStack::MediaIn, EffectStack::MediaOut};
    }
    for (const int index : stack.nodesIn(container)) {
        endpoints.push_back(stack.instances()[static_cast<std::size_t>(index)].nodeId);
    }
    return endpoints;
}

// The main graph and those of its containers.
std::vector<int> graphsOf(const EffectStack& stack) {
    std::vector<int> graphs{0};
    for (const EffectInstance& node : stack.instances()) {
        if (holdsGraph(stack, node.nodeId)) {
            graphs.push_back(node.nodeId);
        }
    }
    return graphs;
}

// A graph without places: every node in the column before the first one it feeds, so wires
// run to the right; in a column from top to bottom as those they feed. What feeds nothing
// and is fed by nothing stands in a row below. Columns begin at `left`.
void layOut(EffectStack& stack, const NodeSizes& sizes, int graph, qreal left) {
    struct Box {
        int endpoint;
        int steps = 0;    // to the end of its way
        bool wired = false;
        qreal wish = 0.0; // where the port is that it feeds
        qreal top = 0.0;
    };
    struct Wire {
        std::size_t from;
        std::size_t to;
        int port;
    };
    std::vector<Box> boxes;
    std::unordered_map<int, std::size_t> places;
    for (const int endpoint : endpointsOf(stack, graph)) {
        if (endpoint != EffectStack::MediaIn) { // it has its place
            places.emplace(endpoint, boxes.size());
            boxes.push_back({endpoint});
        }
    }
    std::vector<Wire> wires;
    const auto wire = [&](int source, int target, int port) {
        const auto from = places.find(EffectStack::nodeOfEndpoint(source));
        const std::size_t to = places.at(target);
        boxes[to].wired = boxes[to].wired || source != EffectStack::Unconnected;
        if (source != EffectStack::Unconnected && from != places.end()) {
            boxes[from->second].wired = true;
            wires.push_back({from->second, to, port});
        }
    };
    for (const int index : stack.nodesIn(graph)) {
        const EffectInstance& node = stack.instances()[static_cast<std::size_t>(index)];
        for (int port = 0; port < node.portCount(); ++port) {
            wire(node.inputAt(port), node.nodeId, port);
        }
    }
    if (graph == 0) {
        wire(stack.sourceOf(EffectStack::MediaOut), EffectStack::MediaOut, 0);
        boxes[places.at(EffectStack::MediaOut)].wired = true;
    }
    int most = 0;
    for (bool changed = true; changed;) { // no circles in a graph
        changed = false;
        for (const Wire& each : wires) {
            if (boxes[each.from].steps <= boxes[each.to].steps) {
                boxes[each.from].steps = boxes[each.to].steps + 1;
                most = std::max(most, boxes[each.from].steps);
                changed = true;
            }
        }
    }
    std::vector<std::vector<std::size_t>> columns(static_cast<std::size_t>(most) + 1);
    std::vector<qreal> widths(columns.size(), 0.0);
    for (std::size_t i = 0; i < boxes.size(); ++i) {
        if (boxes[i].wired) {
            const auto column = static_cast<std::size_t>(most - boxes[i].steps);
            columns[column].push_back(i);
            widths[column] = std::max(widths[column], sizes.of(boxes[i].endpoint).width());
        }
    }
    qreal bottom = graph == 0 ? sizes.of(EffectStack::MediaIn).height() : 0.0;
    for (std::size_t column = columns.size(); column-- > 0;) {
        for (const std::size_t i : columns[column]) {
            boxes[i].wish = 1e9;
            for (const Wire& each : wires) {
                if (each.from == i) {
                    boxes[i].wish = std::min(boxes[i].wish, boxes[each.to].top + each.port * 1e-3); // ports in their order
                }
            }
            boxes[i].wish = boxes[i].wish == 1e9 ? 0.0 : boxes[i].wish;
        }
        std::stable_sort(columns[column].begin(), columns[column].end(), [&](std::size_t a, std::size_t b) { return boxes[a].wish < boxes[b].wish; });
        qreal free = -1e9;
        for (const std::size_t i : columns[column]) {
            boxes[i].top = std::max(free, std::floor(boxes[i].wish));
            const qreal end = boxes[i].top + sizes.of(boxes[i].endpoint).height();
            free = end + RowGap;
            bottom = std::max(bottom, end);
        }
    }
    qreal x = left;
    for (std::size_t column = 0; column < columns.size(); ++column) {
        for (const std::size_t i : columns[column]) {
            place(stack, boxes[i].endpoint, {x, boxes[i].top});
        }
        x += columns[column].empty() ? 0.0 : widths[column] + NodeGap;
    }
    x = left;
    for (const Box& box : boxes) {
        if (!box.wired) {
            place(stack, box.endpoint, {x, bottom + RowGap});
            x += sizes.of(box.endpoint).width() + NodeGap;
        }
    }
}

QColor categoryColor(EffectCategory category) {
    switch (category) {
    case EffectCategory::Color: return QColor(222, 120, 70);
    case EffectCategory::BlurSharpen: return QColor(88, 160, 220);
    case EffectCategory::Stylize: return QColor(170, 120, 220);
    case EffectCategory::Overlay: return QColor(90, 190, 140);
    case EffectCategory::Text: return QColor(120, 200, 215);
    case EffectCategory::Composite: return QColor(70, 190, 200);
    case EffectCategory::Deep: return DeepColour;
    case EffectCategory::Mask: return QColor(232, 196, 92);
    case EffectCategory::Keying: return QColor(104, 190, 120);
    case EffectCategory::Transition: return QColor(240, 200, 90);
    case EffectCategory::Transform: return QColor(120, 200, 230);
    case EffectCategory::Motion: return QColor(236, 140, 110);
    case EffectCategory::Scene3D: return QColor(214, 110, 170);
    case EffectCategory::Simulation: return ParticleColour;
    case EffectCategory::Plugin: return QColor(107, 191, 138);
    }
    return QColor(150, 150, 150);
}

// `intoDock`: the wire ends in a dock on a node's bottom edge, so it comes
// up from below instead of from the left.
QPainterPath wirePath(const QPointF& from, const QPointF& to, bool intoDock = false) {
    const qreal bend = std::max<qreal>(40.0, std::abs(to.x() - from.x()) / 2);
    QPainterPath path(from);
    const QPointF approach = intoDock ? QPointF(0, -std::max<qreal>(40.0, std::abs(to.y() - from.y()) / 2))
                                      : QPointF(bend, 0);
    path.cubicTo(from + QPointF(bend, 0), to - approach, to);
    return path;
}

} // namespace

class EffectNodeItem final : public QGraphicsItem {
public:
    enum class Kind { Input, Effect, Output };

    EffectNodeItem(EffectNodeGraph* graph, Kind kind, int endpoint, int index, NodeContent content, const NodeFonts& fonts,
                   QColor accent)
        : graph_(graph), kind_(kind), endpoint_(endpoint), index_(index), accent_(accent),
          enabled_(content.enabled),
          rendered_(content.status != NodeContent::NotConnected || kind != Kind::Effect), bypassDot_(content.bypassDot), status_(content.status),
          layout_(content, fonts), ports_(std::move(content.ports)), outputs_(std::move(content.outputs)) {
        setFlag(ItemIsMovable);
        setFlag(ItemSendsGeometryChanges);
        setAcceptedMouseButtons(Qt::LeftButton);
        setCursor(Qt::OpenHandCursor);
        setZValue(1);
    }

    qreal height() const { return layout_.size.height(); }
    qreal width() const { return layout_.size.width(); }
    QRectF body() const { return QRectF(QPointF(), layout_.size); }
    QRectF boundingRect() const override {
        return QRectF(-PortRadius - 3, -3, width() + 2 * PortRadius + 6, height() + PortRadius + 6);
    }
    bool isDocked(int port) const {
        const EffectPort* const found = portOf(port);
        return found && found->docked;
    }
    // What input port `port` takes (Image for an unknown port).
    EffectStream portStream(int port) const {
        const EffectPort* const found = portOf(port);
        return found ? found->stream : EffectStream::Image;
    }
    const std::vector<EffectPort>& ports() const { return ports_; }
    const std::vector<EffectStack::Output>& outputs() const { return outputs_; }
    bool hasOutput(int output) const { return outputOf(output) != nullptr; }
    EffectStream outStream(int output) const {
        const EffectStack::Output* const found = outputOf(output);
        return found ? found->stream : EffectStream::Image;
    }
    QPointF inPort(int port = EffectPorts::Main) const {
        const EffectPort* const found = portOf(port);
        return pos() + (found ? layout_.ports[static_cast<std::size_t>(found - ports_.data())]
                              : QPointF(0, height() / 2));
    }
    QPointF outPort(int output) const {
        const EffectStack::Output* const found = outputOf(output);
        return pos() + (found ? layout_.outputs[static_cast<std::size_t>(found - outputs_.data())] : QPointF(width(), height() / 2));
    }
    Kind kind() const { return kind_; }
    // Node id, EffectStack::MediaIn or EffectStack::MediaOut.
    int endpoint() const { return endpoint_; }
    int index() const { return index_; } // in the stack, -1 for a pool
    QPointF pressPosition() const { return pressPosition_; }
    // Where a drag of this node (alone or in a group) starts.
    void rememberPress() { pressPosition_ = pos(); }
    // Body in scene coordinates (the marquee tests against it).
    QRectF sceneBody() const { return body().translated(pos()); }
    void setSelectedNode(bool selected) {
        selected_ = selected;
        update();
    }
    // Auto-snap feedback: the node and the port the wire will go into
    // (-1 = none; output = an output, by its number).
    void setHighlight(bool node, int port, bool output) {
        highlight_ = node;
        highlightPort_ = port;
        highlightOutput_ = output;
        update();
    }

    // While a wire is dragged: which ports of this node would take it
    // (they get a ring in their colour, the others fade), see
    // EffectNodeGraph::markCompatible.
    void setDragCompatibility(bool active, std::vector<int> ports, std::vector<int> outputs) {
        dragActive_ = active;
        compatiblePorts_ = std::move(ports);
        compatibleOutputs_ = std::move(outputs);
        update();
    }
    bool dragActive() const { return dragActive_; }
    bool portCompatible(int port) const {
        return std::find(compatiblePorts_.begin(), compatiblePorts_.end(), port) != compatiblePorts_.end();
    }
    bool outputCompatible(int output) const {
        return std::find(compatibleOutputs_.begin(), compatibleOutputs_.end(), output) != compatibleOutputs_.end();
    }
    const QString& title() const { return layout_.texts.front().text; }
    // Every text of the node and the room it takes (local coordinates).
    const std::vector<NodeLayout::Text>& texts() const { return layout_.texts; }

    void paint(QPainter* painter, const QStyleOptionGraphicsItem*, QWidget*) override {
        painter->setRenderHint(QPainter::Antialiasing);
        const QRectF frame = body();
        const bool pool = kind_ != Kind::Effect;
        QPen border(selected_ ? QColor(115, 181, 237) : QColor(80, 85, 93), selected_ ? 2.0 : 1.0);
        if (!rendered_) {
            border.setStyle(Qt::DashLine);
            border.setColor(selected_ ? QColor(115, 181, 237) : QColor(120, 120, 120));
        }
        if (highlight_) {
            border = QPen(SnapColour, 2.5);
        }
        painter->setPen(border);
        painter->setBrush(pool ? QColor(46, 49, 55)
                               : enabled_ && rendered_ ? QColor(52, 56, 63) : QColor(40, 42, 46));
        painter->drawRoundedRect(frame, 6, 6);
        // Header strip in the category colour.
        QPainterPath rounded;
        rounded.addRoundedRect(frame.adjusted(1, 1, -1, -1), 5, 5);
        QColor strip = accent_;
        if (!enabled_ || !rendered_) {
            strip = strip.darker(220);
        }
        painter->save();
        painter->setClipPath(rounded);
        painter->fillRect(QRectF(0, 0, width(), layout_.header), strip);
        painter->restore();
        if (layout_.docks < height()) {
            // A thin rule above the dock names.
            const qreal y = layout_.docks;
            painter->setPen(QColor(70, 75, 83));
            painter->drawLine(QPointF(6, y), QPointF(width() - 6, y));
        }
        for (const NodeLayout::Text& text : layout_.texts) {
            painter->setFont(text.font);
            painter->setPen(textColour(text));
            painter->drawText(text.baseline, text.text);
        }
        if (bypassDot_) {
            // Bypass dot (green = on, grey = bypassed).
            painter->setPen(QPen(QColor(20, 20, 20), 1));
            painter->setBrush(enabled_ ? QColor(90, 210, 120) : QColor(110, 110, 110));
            painter->drawEllipse(layout_.bypass, BypassRadius, BypassRadius);
        }
        // A port in its stream colour (yellow masks everywhere: inputs,
        // mask outputs, wires); while a wire is dragged the ports that take
        // it get a ring of that colour, the others fade.
        const auto drawPort = [&](const QPointF& at, qreal base, const QColor& fill, bool snap, bool compatible) {
            QColor colour = fill;
            QColor outline = snap ? SnapColour : QColor(20, 20, 20);
            if (dragActive_ && !compatible && !snap) {
                colour.setAlpha(60);
                outline.setAlpha(60);
            }
            painter->setPen(QPen(outline, snap ? 2.5 : 1));
            painter->setBrush(colour);
            const qreal radius = snap ? base + 2 : base;
            painter->drawEllipse(at, radius, radius);
            if (dragActive_ && compatible && !snap) {
                painter->setPen(QPen(fill, 1.5));
                painter->setBrush(Qt::NoBrush);
                painter->drawEllipse(at, radius + 3, radius + 3);
            }
        };
        for (std::size_t index = 0; index < ports_.size(); ++index) {
            const EffectPort& port = ports_[index];
            const bool snap = highlight_ && !highlightOutput_ && highlightPort_ == port.index;
            drawPort(layout_.ports[index], port.docked ? PortRadius + 2 : PortRadius,
                     streamColour(port.stream, ImagePortColour), snap, portCompatible(port.index));
        }
        for (std::size_t index = 0; index < outputs_.size(); ++index) {
            const int output = EffectStack::outputOfEndpoint(outputs_[index].endpoint);
            const bool snap = highlight_ && highlightOutput_ && highlightPort_ == output;
            drawPort(layout_.outputs[index], PortRadius, streamColour(outputs_[index].stream, ImageOutColour), snap,
                     outputCompatible(output));
        }
    }

protected:
    void mousePressEvent(QGraphicsSceneMouseEvent* event) override {
        if (bypassDot_ &&
            QLineF(event->pos(), layout_.bypass).length() <= BypassRadius + 3) {
            graph_->nodeBypassClicked(this);
            event->accept();
            return;
        }
        graph_->nodeClicked(this, event->modifiers());
        setCursor(Qt::ClosedHandCursor);
        setZValue(2);
        QGraphicsItem::mousePressEvent(event);
    }
    void mouseDoubleClickEvent(QGraphicsSceneMouseEvent* event) override {
        event->accept();
        if (kind_ == Kind::Effect) {
            graph_->nodeDoubleClicked(this); // may delete this item
        }
    }
    void mouseReleaseEvent(QGraphicsSceneMouseEvent* event) override {
        QGraphicsItem::mouseReleaseEvent(event);
        setCursor(Qt::OpenHandCursor);
        setZValue(1);
        graph_->nodeReleased(this);
    }
    QVariant itemChange(GraphicsItemChange change, const QVariant& value) override {
        if (change == ItemPositionHasChanged) {
            graph_->nodeDragged(this);
        }
        return QGraphicsItem::itemChange(change, value);
    }

private:
    const EffectPort* portOf(int port) const {
        const auto found =
            std::find_if(ports_.begin(), ports_.end(), [port](const EffectPort& p) { return p.index == port; });
        return found == ports_.end() ? nullptr : &*found;
    }
    const EffectStack::Output* outputOf(int output) const {
        const auto found = std::find_if(outputs_.begin(), outputs_.end(), [output](const EffectStack::Output& o) {
            return EffectStack::outputOfEndpoint(o.endpoint) == output;
        });
        return found == outputs_.end() ? nullptr : &*found;
    }
    QColor textColour(const NodeLayout::Text& text) const {
        const bool live = enabled_ && rendered_;
        switch (text.role) {
        case NodeLayout::Role::Title: return live ? QColor(20, 20, 20) : QColor(150, 150, 150);
        case NodeLayout::Role::Status:
            if (live && status_ >= NodeContent::Baked) {
                return status_ == NodeContent::Baked    ? QColor(90, 210, 120)
                       : status_ == NodeContent::Stale  ? QColor(240, 138, 106)
                       : status_ == NodeContent::Frozen ? QColor(124, 196, 240)
                                                        : QColor(224, 176, 96);
            }
            return live ? QColor(200, 205, 212) : QColor(130, 134, 140);
        case NodeLayout::Role::Port: return streamColour(ports_[text.port].stream, QColor(170, 176, 184));
        case NodeLayout::Role::Output: return streamColour(outputs_[text.port].stream, QColor(170, 176, 184));
        case NodeLayout::Role::Dock: return live ? QColor(215, 220, 228) : QColor(150, 156, 164);
        }
        return {};
    }

    EffectNodeGraph* graph_;
    Kind kind_;
    int endpoint_;
    int index_;
    QColor accent_;
    bool enabled_;
    bool rendered_;
    bool bypassDot_;
    std::size_t status_;
    NodeLayout layout_;
    std::vector<EffectPort> ports_;
    std::vector<EffectStack::Output> outputs_;
    bool selected_ = false;
    bool highlight_ = false;
    int highlightPort_ = -1;
    bool highlightOutput_ = false;
    bool dragActive_ = false;
    std::vector<int> compatiblePorts_;
    std::vector<int> compatibleOutputs_;
    QPointF pressPosition_;
};

// One connection: from an output port into input `port` of `target`.
class EffectWireItem final : public QGraphicsPathItem {
public:
    // `output`: number of the output of `from`.
    EffectWireItem(EffectNodeGraph* graph, EffectNodeItem* from, int output, EffectNodeItem* to, int port,
                   bool rendered)
        : graph_(graph), from_(from), output_(output), to_(to), port_(port), rendered_(rendered) {
        setZValue(0);
        setAcceptedMouseButtons(Qt::LeftButton);
        setCursor(Qt::PointingHandCursor);
        refresh();
    }

    int target() const { return to_->endpoint(); }
    int port() const { return port_; }
    void setSelectedWire(bool selected) {
        selected_ = selected;
        refresh();
    }
    void refresh() {
        setPath(wirePath(from_->outPort(output_), to_->inPort(port_), to_->isDocked(port_)));
        const EffectStream stream =
            to_->portStream(port_) == EffectStream::Mask ? EffectStream::Mask : from_->outStream(output_);
        QColor colour = rendered_ ? streamColour(stream, ImageOutColour) : QColor(105, 110, 118);
        if (selected_) {
            colour = SnapColour;
        }
        setPen(QPen(colour, selected_ ? 3.0 : 2.0, rendered_ ? Qt::SolidLine : Qt::DashLine,
                    Qt::RoundCap));
    }
    QPainterPath shape() const override {
        QPainterPathStroker stroker;
        stroker.setWidth(12);
        return stroker.createStroke(path());
    }

protected:
    void mousePressEvent(QGraphicsSceneMouseEvent* event) override {
        graph_->wireClicked(this);
        event->accept();
    }

private:
    EffectNodeGraph* graph_;
    EffectNodeItem* from_;
    int output_;
    EffectNodeItem* to_;
    int port_;
    bool rendered_;
    bool selected_ = false;
};

int EffectNodeGraph::PortHit::source() const {
    return node->endpoint() > 0 ? EffectStack::endpointOf(node->endpoint(), port) : node->endpoint();
}

EffectNodeGraph::EffectNodeGraph(QWidget* parent)
    : QGraphicsView(parent), scene_(new QGraphicsScene(this)) {
    setObjectName(QStringLiteral("effectNodeGraph"));
    setScene(scene_);
    setRenderHint(QPainter::Antialiasing);
    scene_->setSceneRect(-SceneExtent, -SceneExtent, 2 * SceneExtent, 2 * SceneExtent);
    // Navigation is pan (middle button) and zoom (wheel); zoomAt keeps the
    // point under the cursor itself.
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setTransformationAnchor(QGraphicsView::NoAnchor);
    setResizeAnchor(QGraphicsView::NoAnchor);
    setFocusPolicy(Qt::StrongFocus);
    setFrameShape(QFrame::NoFrame);
    setAcceptDrops(true);
    viewport()->setAcceptDrops(true);
    setMouseTracking(true);
    EffectStack empty;
    autoPlace(empty);
    setStack(empty, -1);
    frameAll();
}

EffectNodeGraph::~EffectNodeGraph() = default;

void EffectNodeGraph::autoPlace(EffectStack& stack) {
    const std::vector<EffectInstance>& nodes = stack.instances();
    const auto isPlaced = [](const EffectInstance& node) { return node.placed; };
    const bool poolsPlaced = stack.mediaInPosition().placed && stack.mediaOutPosition().placed;
    if (poolsPlaced && std::all_of(nodes.begin(), nodes.end(), isPlaced)) {
        return;
    }
    const bool anyPlaced = stack.mediaInPosition().placed || stack.mediaOutPosition().placed ||
                           std::any_of(nodes.begin(), nodes.end(), isPlaced);
    const NodeSizes sizes(stack);
    const QSizeF mediaIn = sizes.of(EffectStack::MediaIn);
    const std::vector<int> path = stack.renderPath();
    const bool fresh = !anyPlaced;
    if (fresh) {
        stack.setMediaInPosition(0, 0);
    }
    for (const int graph : graphsOf(stack)) {
        const std::vector<int> inside = stack.nodesIn(graph);
        if (graph == 0 ? fresh : std::none_of(inside.begin(), inside.end(), [&](int index) { return nodes[static_cast<std::size_t>(index)].placed; })) {
            layOut(stack, sizes, graph, mediaIn.width() + NodeGap);
        }
    }

    const auto bounds = [&](int container) {
        QRectF box;
        for (const int endpoint : endpointsOf(stack, container)) {
            QPointF at;
            if (placeOf(stack, endpoint, &at)) {
                box = box.united(QRectF(at, sizes.of(endpoint)));
            }
        }
        return box;
    };
    // Placed endpoints fed (directly) by `endpoint`.
    const auto consumers = [&](int endpoint) {
        std::vector<int> result;
        for (const EffectInstance& node : nodes) {
            if (EffectStack::nodeOfEndpoint(node.input) == endpoint && node.placed) {
                result.push_back(node.nodeId);
            }
        }
        if (EffectStack::nodeOfEndpoint(stack.sourceOf(EffectStack::MediaOut)) == endpoint && stack.mediaOutPosition().placed) {
            result.push_back(EffectStack::MediaOut);
        }
        return result;
    };

    if (!stack.mediaInPosition().placed) {
        const QRectF box = bounds(0);
        place(stack, EffectStack::MediaIn, {box.left() - mediaIn.width() - NodeGap, box.top()});
    }
    // Path nodes first (in order), so a chain of new nodes lines up.
    std::vector<int> order(path.begin(), path.end());
    for (int index = 0; index < stack.size(); ++index) {
        if (std::find(order.begin(), order.end(), index) == order.end()) {
            order.push_back(index);
        }
    }
    for (const int index : order) {
        const EffectInstance node = nodes[static_cast<std::size_t>(index)];
        if (node.placed) {
            continue;
        }
        QPointF source;
        // Media In stands in the main graph alone.
        const bool fed = node.input != EffectStack::Unconnected && (node.container == 0 || node.input != EffectStack::MediaIn);
        if (!fed || !placeOf(stack, node.input, &source)) {
            const QRectF box = bounds(node.container);
            place(stack, node.nodeId, {box.left() + mediaIn.width() + NodeGap, box.bottom() + RowGap});
            continue;
        }
        const QRectF body(source + QPointF(sizes.of(node.input).width() + NodeGap, 0), sizes.of(node.nodeId));
        // What it feeds in its way moves right, with everything downstream.
        std::vector<int> pending = consumers(node.nodeId);
        qreal push = 0.0;
        for (const int consumer : pending) {
            QPointF at;
            placeOf(stack, consumer, &at);
            if (at.y() < body.bottom() && at.y() + sizes.of(consumer).height() > body.top()) {
                push = std::max(push, body.right() + NodeGap - at.x());
            }
        }
        std::unordered_set<int> shifted;
        while (push > 0.0 && !pending.empty()) {
            const int endpoint = pending.back();
            pending.pop_back();
            if (!shifted.insert(endpoint).second) {
                continue;
            }
            QPointF at;
            placeOf(stack, endpoint, &at);
            place(stack, endpoint, at + QPointF(push, 0));
            if (endpoint != EffectStack::MediaOut) {
                const std::vector<int> next = consumers(endpoint);
                pending.insert(pending.end(), next.begin(), next.end());
            }
        }
        place(stack, node.nodeId, body.topLeft());
    }
    if (!stack.mediaOutPosition().placed) {
        const QRectF box = bounds(0);
        QPointF source;
        const bool fed = placeOf(stack, stack.sourceOf(EffectStack::MediaOut), &source);
        place(stack, EffectStack::MediaOut, {box.right() + NodeGap, fed ? source.y() : box.top()});
    }
}

bool EffectNodeGraph::separate(EffectStack& stack) {
    struct Body {
        int endpoint;
        QRectF area;
    };
    const NodeSizes sizes(stack);
    bool moved = false;
    for (const int graph : graphsOf(stack)) {
        std::vector<Body> bodies;
        for (const int endpoint : endpointsOf(stack, graph)) {
            QPointF at;
            if (placeOf(stack, endpoint, &at)) {
                bodies.push_back({endpoint, QRectF(at, sizes.of(endpoint))});
            }
        }
        // Left to right: whoever stands on one further left moves behind it.
        std::stable_sort(bodies.begin(), bodies.end(),
                         [](const Body& a, const Body& b) { return a.area.left() < b.area.left(); });
        for (std::size_t index = 1; index < bodies.size(); ++index) {
            Body& body = bodies[index];
            const qreal before = body.area.left();
            for (std::size_t other = 0; other < index;) {
                if (body.area.intersects(bodies[other].area)) {
                    body.area.moveLeft(bodies[other].area.right() + NodeGap);
                    other = 0; // may now stand on one tested before
                } else {
                    ++other;
                }
            }
            if (body.area.left() != before) {
                place(stack, body.endpoint, body.area.topLeft());
                moved = true;
            }
        }
    }
    return moved;
}

void EffectNodeGraph::setHandlers(Handlers handlers) {
    handlers_ = std::move(handlers);
}

void EffectNodeGraph::setStack(const EffectStack& stack, int selected) {
    const std::vector<int> keepMarked = markedEndpoints();
    const int keepWire = selectedWire_;
    const int keepPort = selectedWirePort_;
    delete pendingWire_;
    pendingWire_ = nullptr;
    dragFrom_ = {};
    highlighted_ = nullptr;
    endMarquee();
    marked_.clear();
    scene_->clear();
    nodes_.clear();
    wires_.clear();
    stack_ = stack;
    if (container_ != 0 && !isContainer(container_)) {
        container_ = 0; // it was deleted, or the clip is another one
    }
    const QColor poolColour(150, 158, 168);
    const NodeFonts fonts(QApplication::font());
    input_ = nullptr;
    if (!SubnetGraph::isContainer(stack, container_)) { // there the Subnet Input is the start
        input_ = new EffectNodeItem(this, EffectNodeItem::Kind::Input, EffectStack::MediaIn, -1,
                                    NodeContent::of(stack, EffectStack::MediaIn), fonts, poolColour);
        input_->setPos(stack.mediaInPosition().x, stack.mediaInPosition().y);
        scene_->addItem(input_);
    }
    const bool connected = stack.isConnected();
    const std::vector<int> rendered = stack.renderedNodes();
    const auto isRendered = [&rendered](int index) {
        return std::binary_search(rendered.begin(), rendered.end(), index);
    };
    for (const int index : stack.nodesIn(container_)) {
        const EffectInstance& instance = stack.instances()[static_cast<std::size_t>(index)];
        const EffectDefinition* effect = EffectCatalog::instance().find(instance.effectId);
        NodeContent content = NodeContent::of(stack, instance.nodeId);
        content.enabled = instance.enabled;
        content.status = !isRendered(index)  ? NodeContent::NotConnected
                         : !instance.enabled ? NodeContent::Bypassed
                                             : NodeContent::Live;
        if (content.status == NodeContent::Live) {
            const auto cache = std::find_if(cacheStates_.begin(), cacheStates_.end(), [&instance](const auto& s) { return s.first == instance.nodeId; });
            content.status = cache != cacheStates_.end() ? cache->second : NodeContent::Live;
        }
        auto* node = new EffectNodeItem(this, EffectNodeItem::Kind::Effect, instance.nodeId, index, std::move(content), fonts,
                                        effect ? categoryColor(effect->category()) : QColor(120, 120, 120));
        node->setPos(instance.x, instance.y);
        scene_->addItem(node);
        nodes_.push_back(node);
    }
    output_ = nullptr;
    if (container_ == 0) {
        NodeContent end = NodeContent::of(stack, EffectStack::MediaOut);
        end.status = connected ? NodeContent::Live : NodeContent::NotConnected;
        output_ = new EffectNodeItem(this, EffectNodeItem::Kind::Output, EffectStack::MediaOut, -1, std::move(end), fonts, poolColour);
        output_->setPos(stack.mediaOutPosition().x, stack.mediaOutPosition().y);
        scene_->addItem(output_);
    } else if (input_) {
        // Its place belongs to the main graph: here it stands left of everything.
        QRectF box;
        for (const EffectNodeItem* node : nodes_) {
            box = box.isNull() ? node->sceneBody() : box.united(node->sceneBody());
        }
        input_->setFlag(QGraphicsItem::ItemIsMovable, false);
        input_->setPos(box.left() - input_->width() - 2 * NodeGap, box.top());
    }

    // Wires: one per connected input port.
    const auto addWire = [&](int source, EffectNodeItem* target, int port, bool live) {
        EffectNodeItem* from = itemOf(source);
        const int output = EffectStack::outputOfEndpoint(source);
        if (!from || !from->hasOutput(output)) {
            return; // the wire waits for an output that is switched off
        }
        auto* wire = new EffectWireItem(this, from, output, target, port, live);
        scene_->addItem(wire);
        wires_.push_back(wire);
    };
    for (EffectNodeItem* node : nodes_) {
        const EffectInstance& instance = stack.instances()[static_cast<std::size_t>(node->index())];
        for (const EffectPort& port : node->ports()) {
            const int source = instance.inputAt(port.index);
            if (source != EffectStack::Unconnected) {
                addWire(source, node, port.index, isRendered(node->index()));
            }
        }
    }
    if (output_ && stack.sourceOf(EffectStack::MediaOut) != EffectStack::Unconnected) {
        addWire(stack.sourceOf(EffectStack::MediaOut), output_, EffectPorts::Main, connected);
    }

    int wire = NoWire;
    int wirePort = EffectPorts::Main;
    for (const EffectWireItem* item : wires_) {
        if (item->target() == keepWire && item->port() == keepPort) {
            wire = keepWire;
            wirePort = keepPort;
        }
    }
    const int node = itemAtIndex(selected) ? selected : -1;
    setSelection(wire != NoWire ? -1 : node, wire, wirePort);
    // The marks stay with the selection they belong to.
    const EffectNodeItem* const chosen = itemAtIndex(node);
    if (wire == NoWire && (!chosen || std::find(keepMarked.begin(), keepMarked.end(), chosen->endpoint()) != keepMarked.end())) {
        for (const int endpoint : keepMarked) {
            EffectNodeItem* item = itemOf(endpoint);
            if (item && !isMarked(item)) {
                marked_.push_back(item);
            }
        }
        showMarks();
    }
}

void EffectNodeGraph::setCacheStates(const CacheStates& states) {
    if (states != cacheStates_) {
        cacheStates_ = states;
        setStack(EffectStack(stack_), selected_);
    }
}

void EffectNodeGraph::openContainer(int nodeId) {
    if (nodeId == container_ || (nodeId != 0 && !isContainer(nodeId))) {
        return;
    }
    // Back outside, the container that was left is selected.
    const int inner = stack_.indexOfNode(container_);
    const int left = inner >= 0 && stack_.instances()[static_cast<std::size_t>(inner)].container == nodeId ? inner : -1;
    container_ = nodeId;
    setStack(EffectStack(stack_), left);
    frameAll();
    if (handlers_.selected) {
        handlers_.selected(selected_);
    }
    if (handlers_.containerChanged) {
        handlers_.containerChanged();
    }
}

void EffectNodeGraph::leaveContainer() {
    const int index = stack_.indexOfNode(container_);
    openContainer(index < 0 ? 0 : stack_.instances()[static_cast<std::size_t>(index)].container);
}

bool EffectNodeGraph::isContainer(int endpoint) const { return holdsGraph(stack_, endpoint); }

bool EffectNodeGraph::canGroup() const {
    EffectStack probe = stack_;
    return probe.group(markedEndpoints()) >= 0;
}

std::vector<QRectF> EffectNodeGraph::textAreas(int endpoint) const {
    std::vector<QRectF> areas;
    if (const EffectNodeItem* item = itemOf(endpoint)) {
        for (const NodeLayout::Text& text : item->texts()) {
            areas.push_back(text.area.translated(item->pos()));
        }
    }
    return areas;
}

QRectF EffectNodeGraph::nodeBody(int endpoint) const {
    const EffectNodeItem* item = itemOf(endpoint);
    return item ? item->sceneBody() : QRectF();
}

EffectNodeItem* EffectNodeGraph::itemOf(int endpoint) const {
    if (endpoint == EffectStack::MediaIn) {
        return input_;
    }
    if (endpoint == EffectStack::MediaOut) {
        return output_;
    }
    for (EffectNodeItem* node : nodes_) {
        if (node->endpoint() == EffectStack::nodeOfEndpoint(endpoint)) {
            return node;
        }
    }
    return nullptr;
}

void EffectNodeGraph::setSelection(int node, int wire, int wirePort) {
    selected_ = node;
    selectedWire_ = wire;
    selectedWirePort_ = wirePort;
    marked_.clear();
    if (EffectNodeItem* item = itemAtIndex(node)) {
        marked_.push_back(item);
    }
    showMarks();
    for (EffectWireItem* item : wires_) {
        item->setSelectedWire(item->target() == selectedWire_ && item->port() == selectedWirePort_);
    }
}

void EffectNodeGraph::updateWires() {
    for (EffectWireItem* wire : wires_) {
        wire->refresh();
    }
}

int EffectNodeGraph::indexOf(const EffectNodeItem* node) const {
    return node ? node->index() : -1;
}

EffectNodeItem* EffectNodeGraph::itemAtIndex(int index) const {
    const auto found = std::find_if(nodes_.begin(), nodes_.end(), [index](const EffectNodeItem* node) { return node->index() == index; });
    return found == nodes_.end() ? nullptr : *found;
}

bool EffectNodeGraph::isMarked(const EffectNodeItem* node) const {
    return std::find(marked_.begin(), marked_.end(), node) != marked_.end();
}

int EffectNodeGraph::primaryOfMarks() const {
    const auto found = std::find_if(nodes_.begin(), nodes_.end(), [this](const EffectNodeItem* node) { return isMarked(node); });
    return found == nodes_.end() ? -1 : (*found)->index();
}

void EffectNodeGraph::showMarks() {
    const auto show = [this](EffectNodeItem* item) {
        if (item) {
            item->setSelectedNode(isMarked(item));
        }
    };
    show(input_);
    show(output_);
    for (EffectNodeItem* node : nodes_) {
        show(node);
    }
}

std::vector<int> EffectNodeGraph::markedEndpoints() const {
    std::vector<int> endpoints;
    endpoints.reserve(marked_.size());
    for (const EffectNodeItem* item : marked_) {
        endpoints.push_back(item->endpoint());
    }
    return endpoints;
}

void EffectNodeGraph::markIn(const QRectF* area, std::vector<EffectNodeItem*> base) {
    marked_ = std::move(base);
    const auto mark = [&](EffectNodeItem* item) {
        if (item && !isMarked(item) && (!area || item->sceneBody().intersects(*area))) {
            marked_.push_back(item);
        }
    };
    mark(input_);
    for (EffectNodeItem* node : nodes_) {
        mark(node);
    }
    mark(output_);
    showMarks();
}

void EffectNodeGraph::selectAll() {
    const int before = selected_;
    markIn(nullptr, {});
    selectedWire_ = NoWire;
    for (EffectWireItem* item : wires_) {
        item->setSelectedWire(false);
    }
    selected_ = primaryOfMarks();
    if (selected_ != before && handlers_.selected) {
        handlers_.selected(selected_);
    }
}

void EffectNodeGraph::clearSelection() {
    const bool nodeWasSelected = selected_ >= 0;
    setSelection(-1, NoWire);
    if (nodeWasSelected && handlers_.selected) {
        handlers_.selected(-1);
    }
}

void EffectNodeGraph::endMarquee() {
    delete marquee_;
    marquee_ = nullptr;
}

QPointF EffectNodeGraph::toScene(const QPointF& viewportPos) const {
    return viewportTransform().inverted().map(viewportPos);
}

QPointF EffectNodeGraph::toViewport(const QPointF& scenePos) const {
    return viewportTransform().map(scenePos);
}

void EffectNodeGraph::pan(const QPointF& viewportDelta) {
    // The canvas moves with the mouse: scroll the other way.
    horizontalScrollBar()->setValue(horizontalScrollBar()->value() -
                                    static_cast<int>(std::lround(viewportDelta.x())));
    verticalScrollBar()->setValue(verticalScrollBar()->value() -
                                  static_cast<int>(std::lround(viewportDelta.y())));
}

void EffectNodeGraph::zoomAt(qreal factor, const QPointF& viewportPos) {
    const qreal next = std::clamp(zoom_ * factor, MinZoom, MaxZoom);
    if (std::abs(next - zoom_) < 1e-9) {
        return;
    }
    // The scene point under `viewportPos` stays there.
    const QPointF anchor = toScene(viewportPos);
    zoom_ = next;
    setTransform(QTransform::fromScale(zoom_, zoom_));
    pan(viewportPos - toViewport(anchor));
}

void EffectNodeGraph::zoomBy(qreal factor) {
    zoomAt(factor, QRectF(viewport()->rect()).center());
}

void EffectNodeGraph::zoomIn() {
    zoomBy(ZoomStep);
}

void EffectNodeGraph::zoomOut() {
    zoomBy(1.0 / ZoomStep);
}

void EffectNodeGraph::resetZoom() {
    zoomBy(1.0 / zoom_);
}

void EffectNodeGraph::panStep(int dx, int dy) {
    pan(QPointF(-dx * PanStep, -dy * PanStep));
}

void EffectNodeGraph::frameAll() {
    if (!isVisible() || viewport()->width() < 40 || viewport()->height() < 40) {
        frameWhenShown_ = true; // no size yet: frame on show / first resize
        return;
    }
    frameWhenShown_ = false;
    QRectF bounds;
    const auto add = [&bounds](const EffectNodeItem* item) {
        if (item) {
            bounds = bounds.isNull() ? item->sceneBody() : bounds.united(item->sceneBody());
        }
    };
    add(input_);
    add(output_);
    for (const EffectNodeItem* node : nodes_) {
        add(node);
    }
    bounds.adjust(-40, -40, 40, 40);
    // Fit, but never larger than 100 %.
    const qreal fit = std::min(viewport()->width() / bounds.width(),
                               viewport()->height() / bounds.height());
    zoom_ = std::clamp(std::min<qreal>(fit, 1.0), MinZoom, MaxZoom);
    setTransform(QTransform::fromScale(zoom_, zoom_));
    centerOn(bounds.center());
}

QPointF EffectNodeGraph::nodePosition(int index) const {
    const EffectNodeItem* item = itemAtIndex(index);
    return item ? item->pos() : QPointF();
}

QPointF EffectNodeGraph::nodeCentre(int endpoint) const {
    const EffectNodeItem* item = itemOf(endpoint);
    return item ? item->pos() + item->body().center() : QPointF();
}

QPointF EffectNodeGraph::portPosition(int endpoint, bool output, int port) const {
    const EffectNodeItem* item = itemOf(endpoint);
    if (!item) {
        return {};
    }
    return output ? item->outPort(EffectStack::outputOfEndpoint(endpoint)) : item->inPort(port);
}

QPointF EffectNodeGraph::wireMidpoint(int target, int port) const {
    for (const EffectWireItem* wire : wires_) {
        if (wire->target() == target && wire->port() == port) {
            return wire->path().pointAtPercent(0.5);
        }
    }
    return {};
}

void EffectNodeGraph::nodeClicked(EffectNodeItem* node, Qt::KeyboardModifiers modifiers) {
    const int before = selected_;
    const int index = indexOf(node);
    selectedWire_ = NoWire;
    collapseOnRelease_ = false;
    if (modifiers & (Qt::ShiftModifier | Qt::ControlModifier)) {
        // Shift / Ctrl: add the node to the group or take it out.
        const auto found = std::find(marked_.begin(), marked_.end(), node);
        if (found != marked_.end()) {
            marked_.erase(found);
        } else {
            marked_.push_back(node);
        }
        selected_ = isMarked(node) && index >= 0 ? index : primaryOfMarks();
    } else if (isMarked(node) && marked_.size() > 1) {
        // A click into the group keeps it (to drag it); a click without a
        // drag selects only this node on release.
        collapseOnRelease_ = true;
        selected_ = index >= 0 ? index : selected_;
    } else {
        marked_ = {node};
        selected_ = index;
    }
    for (EffectNodeItem* item : marked_) {
        item->rememberPress();
    }
    node->rememberPress();
    showMarks();
    if (selected_ != before && handlers_.selected) {
        handlers_.selected(selected_);
    }
}

void EffectNodeGraph::nodeDragged(EffectNodeItem* node) {
    // Only the node under the mouse leads; the others follow by the same
    // offset (no item moves twice, positions in scene coordinates).
    if (!movingGroup_ && scene_->mouseGrabberItem() == node && isMarked(node)) {
        collapseOnRelease_ = false;
        movingGroup_ = true;
        const QPointF offset = node->pos() - node->pressPosition();
        for (EffectNodeItem* item : marked_) {
            if (item != node) {
                item->setPos(item->pressPosition() + offset);
            }
        }
        movingGroup_ = false;
    }
    updateWires();
}

void EffectNodeGraph::nodeReleased(EffectNodeItem* node) {
    std::vector<NodeMove> moves;
    const std::vector<EffectNodeItem*> group =
        isMarked(node) ? marked_ : std::vector<EffectNodeItem*>{node};
    for (EffectNodeItem* item : group) {
        if (item->pos() != item->pressPosition() && (container_ == 0 || item != input_)) {
            moves.push_back({item->endpoint(), item->pos()});
        }
    }
    if (moves.empty()) {
        if (collapseOnRelease_) {
            marked_ = {node};
            showMarks();
        }
        collapseOnRelease_ = false;
        return;
    }
    collapseOnRelease_ = false;
    if (handlers_.moved) {
        handlers_.moved(moves);
    }
}

void EffectNodeGraph::nodeBypassClicked(EffectNodeItem* node) {
    const int index = indexOf(node);
    if (index >= 0 && handlers_.bypassToggled) {
        handlers_.bypassToggled(index);
    }
}

void EffectNodeGraph::nodeDoubleClicked(EffectNodeItem* node) {
    if (isContainer(node->endpoint())) {
        openContainer(node->endpoint());
    } else {
        nodeBypassClicked(node);
    }
}

void EffectNodeGraph::wireClicked(EffectWireItem* wire) {
    const bool nodeWasSelected = selected_ >= 0;
    setSelection(-1, wire->target(), wire->port());
    if (nodeWasSelected && handlers_.selected) {
        handlers_.selected(-1);
    }
    setFocus();
}

EffectNodeGraph::PortHit EffectNodeGraph::portAt(const QPointF& scenePos) const {
    PortHit best;
    qreal nearest = PortGrab;
    const auto test = [&](EffectNodeItem* item) {
        if (!item) {
            return;
        }
        for (const EffectStack::Output& output : item->outputs()) {
            const int number = EffectStack::outputOfEndpoint(output.endpoint);
            const qreal distance = QLineF(scenePos, item->outPort(number)).length();
            if (distance <= nearest) {
                nearest = distance;
                best = {item, true, number};
            }
        }
        for (const EffectPort& port : item->ports()) {
            const qreal distance = QLineF(scenePos, item->inPort(port.index)).length();
            if (distance <= nearest) {
                nearest = distance;
                best = {item, false, port.index};
            }
        }
    };
    test(input_);
    test(output_);
    for (EffectNodeItem* node : nodes_) {
        test(node);
    }
    return best;
}

EffectNodeItem* EffectNodeGraph::nodeAt(const QPointF& scenePos) const {
    // Topmost first: later items are drawn above earlier ones.
    for (auto it = nodes_.rbegin(); it != nodes_.rend(); ++it) {
        if (((*it)->body().translated((*it)->pos())).contains(scenePos)) {
            return *it;
        }
    }
    for (EffectNodeItem* pool : {output_, input_}) {
        if (pool && pool->body().translated(pool->pos()).contains(scenePos)) {
            return pool;
        }
    }
    return nullptr;
}

EffectNodeGraph::Snap EffectNodeGraph::snapAt(const PortHit& from,
                                              const QPointF& scenePos) const {
    if (!from.node) {
        return {};
    }
    // 1. Exactly on a port of the other direction.
    const PortHit port = portAt(scenePos);
    if (port.node && port.node != from.node && port.output != from.output) {
        const int source = from.output ? from.source() : port.source();
        const int target = from.output ? port.node->endpoint() : from.node->endpoint();
        const int targetPort = from.output ? port.port : from.port;
        if (stack_.canConnect(source, target, targetPort)) {
            return {port.node, port.output, port.port};
        }
        return {};
    }
    // 2. On a node's body: clip into the fitting port (auto-connect).
    EffectNodeItem* node = nodeAt(scenePos);
    if (!node || node == from.node) {
        return {};
    }
    if (from.output) {
        const int target = stack_.bestPort(from.source(), node->endpoint());
        return target < 0 ? Snap{} : Snap{node, false, target};
    }
    for (const EffectStack::Output& output : node->outputs()) { // its first one that fits
        if (stack_.canConnect(output.endpoint, from.node->endpoint(), from.port)) {
            return {node, true, EffectStack::outputOfEndpoint(output.endpoint)};
        }
    }
    return {};
}

bool EffectNodeGraph::snapTarget(int from, bool fromOutput, int fromPort,
                                 const QPointF& scenePos, int* endpoint, int* port) const {
    EffectNodeItem* item = itemOf(from);
    const Snap snap = snapAt({item, fromOutput, fromOutput ? EffectStack::outputOfEndpoint(from) : fromPort}, scenePos);
    if (!snap.node) {
        return false;
    }
    *endpoint = snap.output ? snap.source() : snap.node->endpoint();
    *port = snap.output ? static_cast<int>(EffectPorts::Main) : snap.port;
    return true;
}

void EffectNodeGraph::showSnap(const Snap& snap) {
    if (highlighted_ && highlighted_ != snap.node) {
        highlighted_->setHighlight(false, -1, false);
    }
    highlighted_ = snap.node;
    if (highlighted_) {
        highlighted_->setHighlight(true, snap.port, snap.output);
    }
}

void EffectNodeGraph::mousePressEvent(QMouseEvent* event) {
    setFocus();
    if (event->button() == Qt::MiddleButton) {
        // Pan: the canvas follows the pressed wheel until it is released.
        panning_ = true;
        panLast_ = event->position();
        viewport()->setCursor(Qt::ClosedHandCursor);
        event->accept();
        return;
    }
    if (event->button() == Qt::LeftButton) {
        const PortHit hit = portAt(toScene(event->position()));
        if (hit.node) {
            // Start a connection from this port.
            dragFrom_ = hit;
            pendingWire_ = scene_->addPath(QPainterPath(), QPen(dragColour(hit), 2, Qt::DashLine));
            pendingWire_->setZValue(3);
            markCompatible(hit);
            event->accept();
            return;
        }
        if (!itemAt(event->position().toPoint())) {
            // Empty canvas: a selection rectangle (Shift / Ctrl adds to
            // the group); a plain click clears the selection.
            const bool add = event->modifiers() & (Qt::ShiftModifier | Qt::ControlModifier);
            if (!add) {
                clearSelection();
            }
            marqueeBase_ = marked_;
            marqueeOrigin_ = toScene(event->position());
            endMarquee();
            marquee_ = scene_->addRect(QRectF(marqueeOrigin_, QSizeF()),
                                       QPen(QColor(115, 181, 237), 0, Qt::DashLine),
                                       QColor(115, 181, 237, 40));
            marquee_->setZValue(4);
            event->accept();
            return;
        }
    }
    QGraphicsView::mousePressEvent(event);
}

void EffectNodeGraph::mouseMoveEvent(QMouseEvent* event) {
    if (panning_) {
        if (!(event->buttons() & Qt::MiddleButton)) {
            endPan(); // the release went elsewhere
        } else {
            pan(event->position() - panLast_);
            panLast_ = event->position();
            event->accept();
            return;
        }
    }
    if (marquee_) {
        const QRectF area = QRectF(marqueeOrigin_, toScene(event->position())).normalized();
        marquee_->setRect(area);
        markIn(&area, marqueeBase_);
        event->accept();
        return;
    }
    if (pendingWire_ && dragFrom_.node) {
        const QPointF cursor = toScene(event->position());
        const Snap snap = snapAt(dragFrom_, cursor);
        showSnap(snap);
        // The pending wire already clips into the port it would take.
        QPointF end = cursor;
        if (snap.node) {
            end = snap.output ? snap.node->outPort(snap.port) : snap.node->inPort(snap.port);
        }
        const QPointF port =
            dragFrom_.output ? dragFrom_.node->outPort(dragFrom_.port) : dragFrom_.node->inPort(dragFrom_.port);
        const bool dock = dragFrom_.output ? snap.node && !snap.output && snap.node->isDocked(snap.port)
                                           : dragFrom_.node->isDocked(dragFrom_.port);
        pendingWire_->setPath(dragFrom_.output ? wirePath(port, end, dock) : wirePath(end, port, dock));
        pendingWire_->setPen(QPen(dragColour(dragFrom_), snap.node ? 2.5 : 2,
                                  snap.node ? Qt::SolidLine : Qt::DashLine));
        event->accept();
        return;
    }
    if ((event->buttons() & Qt::LeftButton) && startNodeDragOut(event->position())) {
        event->accept();
        return;
    }
    QGraphicsView::mouseMoveEvent(event);
}

void EffectNodeGraph::mouseReleaseEvent(QMouseEvent* event) {
    if (event->button() == Qt::MiddleButton && panning_) {
        endPan();
        event->accept();
        return;
    }
    if (event->button() == Qt::LeftButton && marquee_) {
        finishMarquee();
        event->accept();
        return;
    }
    if (pendingWire_ && dragFrom_.node) {
        finishConnection(toScene(event->position()));
        event->accept();
        return;
    }
    QGraphicsView::mouseReleaseEvent(event);
}

void EffectNodeGraph::wheelEvent(QWheelEvent* event) {
    // Wheel = zoom around the cursor (touchpads send pixel deltas).
    const qreal units = event->angleDelta().y() != 0 ? event->angleDelta().y()
                                                     : event->pixelDelta().y();
    if (units == 0) {
        event->ignore();
        return;
    }
    zoomAt(std::pow(WheelZoomBase, units), event->position());
    event->accept();
}

void EffectNodeGraph::focusOutEvent(QFocusEvent* event) {
    // Another window took the mouse: leave no half-done pan or rectangle.
    endPan();
    if (marquee_) {
        finishMarquee();
    }
    QGraphicsView::focusOutEvent(event);
}

void EffectNodeGraph::leaveEvent(QEvent* event) {
    if (panning_ && !(QApplication::mouseButtons() & Qt::MiddleButton)) {
        endPan();
    }
    QGraphicsView::leaveEvent(event);
}

void EffectNodeGraph::showEvent(QShowEvent* event) {
    QGraphicsView::showEvent(event);
    if (frameWhenShown_) {
        frameAll();
    }
}

void EffectNodeGraph::resizeEvent(QResizeEvent* event) {
    QGraphicsView::resizeEvent(event);
    if (frameWhenShown_) {
        frameAll();
    }
}

void EffectNodeGraph::endPan() {
    if (panning_) {
        panning_ = false;
        viewport()->unsetCursor();
    }
}

void EffectNodeGraph::finishMarquee() {
    endMarquee();
    const int before = selected_;
    selectedWire_ = NoWire;
    for (EffectWireItem* item : wires_) {
        item->setSelectedWire(false);
    }
    selected_ = primaryOfMarks();
    if (selected_ != before && handlers_.selected) {
        handlers_.selected(selected_);
    }
}

void EffectNodeGraph::finishConnection(const QPointF& scenePos) {
    const PortHit from = dragFrom_;
    const Snap snap = snapAt(from, scenePos);
    showSnap({});
    clearCompatible();
    delete pendingWire_;
    pendingWire_ = nullptr;
    dragFrom_ = {};
    if (!snap.node) {
        // Dropped on nothing: the user may have aimed at an exact port that
        // would form a loop; report it like before.
        const PortHit port = portAt(scenePos);
        if (port.node && port.node != from.node && port.output != from.output &&
            handlers_.connectRequested) {
            const PortHit& source = from.output ? from : port;
            const PortHit& target = from.output ? port : from;
            handlers_.connectRequested(source.source(), target.node->endpoint(),
                                       target.port);
        }
        return;
    }
    if (!handlers_.connectRequested) {
        return;
    }
    if (from.output) {
        handlers_.connectRequested(from.source(), snap.node->endpoint(), snap.port);
    } else {
        handlers_.connectRequested(snap.source(), from.node->endpoint(), from.port);
    }
}

namespace {
bool isGroupKey(const QKeyEvent* event) { return event->key() == Qt::Key_G && event->modifiers() == Qt::ControlModifier; }
} // namespace

bool EffectNodeGraph::event(QEvent* event) {
    // Del / Backspace belong to the graph while it has focus; otherwise the
    // window's "delete clip" shortcut would take them and remove the clip.
    if (event->type() == QEvent::ShortcutOverride) {
        const auto* key = static_cast<QKeyEvent*>(event);
        if (key->key() == Qt::Key_Delete || key->key() == Qt::Key_Backspace || isGroupKey(key)) {
            event->accept();
            return true;
        }
    }
    if (event->type() == QEvent::FontChange) {
        setStack(EffectStack(stack_), selected_); // the nodes follow the font
    }
    return QGraphicsView::event(event);
}

void EffectNodeGraph::keyPressEvent(QKeyEvent* event) {
    if (isGroupKey(event)) {
        if (handlers_.actionRequested && canGroup()) {
            handlers_.actionRequested(selected_, NodeAction::Group);
        }
        return;
    }
    if (event->key() == Qt::Key_Delete || event->key() == Qt::Key_Backspace) {
        if (selectedWire_ != NoWire && handlers_.disconnectRequested) {
            const int target = selectedWire_;
            const int port = selectedWirePort_;
            selectedWire_ = NoWire;
            handlers_.disconnectRequested(target, port);
            return;
        }
        std::vector<int> doomed;
        for (const EffectNodeItem* node : nodes_) {
            if (isMarked(node) || node->index() == selected_) {
                doomed.push_back(node->index());
            }
        }
        if (!doomed.empty() && handlers_.removeRequested) {
            for (auto index = doomed.rbegin(); index != doomed.rend(); ++index) {
                handlers_.removeRequested(*index);
            }
            return;
        }
    }
    QGraphicsView::keyPressEvent(event);
}

void EffectNodeGraph::dragEnterEvent(QDragEnterEvent* event) {
    if (event->mimeData()->hasFormat(QLatin1String(EffectMimeType)) ||
        event->mimeData()->hasFormat(QLatin1String(TimelineTemplateMimeType)) ||
        acceptsMedia(event->mimeData())) {
        event->setDropAction(Qt::CopyAction);
        event->accept();
    } else {
        event->ignore();
    }
}

void EffectNodeGraph::dragMoveEvent(QDragMoveEvent* event) {
    if (event->mimeData()->hasFormat(QLatin1String(EffectMimeType)) ||
        event->mimeData()->hasFormat(QLatin1String(TimelineTemplateMimeType)) ||
        acceptsMedia(event->mimeData())) {
        event->setDropAction(Qt::CopyAction);
        event->accept();
    } else {
        event->ignore();
    }
}

void EffectNodeGraph::dropEvent(QDropEvent* event) {
    // The drop point is the middle of the new node's header.
    const QFont font = QApplication::font();
    const QPointF headerGrip(NodeLayout::minimumWidth(font) / 2, NodeLayout::headerHeight(font) / 2);
    QString mediaPath;
    QString mediaType;
    if (decodeMedia(event->mimeData(), &mediaPath, &mediaType)) {
        if (!acceptsMedia(event->mimeData())) {
            event->ignore(); // audio: no picture for the graph
            return;
        }
        event->setDropAction(Qt::CopyAction);
        event->accept();
        const QPointF at = toScene(event->position()) - headerGrip;
        if (handlers_.mediaDropped) {
            handlers_.mediaDropped(mediaPath, mediaType, at);
        }
        return;
    }
    if (event->mimeData()->hasFormat(QLatin1String(TimelineTemplateMimeType))) {
        event->setDropAction(Qt::CopyAction);
        event->accept();
        if (handlers_.templateDropped) {
            handlers_.templateDropped(QString::fromUtf8(event->mimeData()->data(QLatin1String(TimelineTemplateMimeType))),
                                   toScene(event->position()) - headerGrip);
        }
        return;
    }
    const QString id =
        QString::fromUtf8(event->mimeData()->data(QLatin1String(EffectMimeType)));
    if (id.isEmpty() || !EffectCatalog::instance().find(id)) {
        event->ignore();
        return;
    }
    event->setDropAction(Qt::CopyAction);
    event->accept();
    const QPointF at = toScene(event->position()) - headerGrip;
    if (handlers_.dropped) {
        handlers_.dropped(id, at);
    }
}

void EffectNodeGraph::drawBackground(QPainter* painter, const QRectF& rect) {
    painter->fillRect(rect, QColor(27, 29, 33));
    // Dot grid.
    constexpr int Grid = 20;
    painter->setPen(QPen(QColor(52, 55, 61), 1.5));
    const int left = static_cast<int>(std::floor(rect.left() / Grid)) * Grid;
    const int top = static_cast<int>(std::floor(rect.top() / Grid)) * Grid;
    for (int x = left; x < rect.right(); x += Grid) {
        for (int y = top; y < rect.bottom(); y += Grid) {
            painter->drawPoint(x, y);
        }
    }
}

void EffectNodeGraph::contextMenuEvent(QContextMenuEvent* event) {
    EffectNodeItem* item = nodeAt(toScene(event->pos()));
    const int index = indexOf(item);
    if (!item || (index < 0 && !handlers_.viewRequested)) {
        QGraphicsView::contextMenuEvent(event);
        return;
    }
    QMenu menu(this);
    if (handlers_.viewRequested) {
        // Also Media In / Media Out: the clip as decoded, the graph's output.
        QMenu* views = item->outputs().size() > 1 ? menu.addMenu(tr("View in Node Viewer")) : &menu;
        const auto addView = [this, views](const QString& label, int endpoint) {
            QAction* view = views->addAction(label);
            view->setObjectName(QStringLiteral("viewInNodeViewer"));
            connect(view, &QAction::triggered, this, [this, endpoint] { handlers_.viewRequested(endpoint); });
        };
        if (views == &menu) {
            addView(tr("View in Node Viewer"), item->outputs().empty() ? item->endpoint() : item->outputs().front().endpoint);
        } else {
            for (const EffectStack::Output& output : item->outputs()) {
                addView(output.label, output.endpoint);
            }
        }
    }
    if (index < 0 || !handlers_.actionRequested) {
        menu.exec(event->globalPos());
        event->accept();
        return;
    }
    menu.addSeparator();
    const EffectInstance& node = stack_.instances()[static_cast<std::size_t>(index)];
    const auto add = [&](const QString& label, NodeAction action, bool enabled) {
        QAction* entry = menu.addAction(label);
        entry->setEnabled(enabled);
        connect(entry, &QAction::triggered, this,
                [this, index, action] { handlers_.actionRequested(index, action); });
    };
    // An image node (media, Background, any effect) combined with the output.
    const bool image = container_ == 0 && stack_.streamOf(node.nodeId) == EffectStream::Image &&
                       stack_.sourceOf(EffectStack::MediaOut) != node.nodeId;
    add(tr("Merge over the clip"), NodeAction::MergeOver, image);
    add(tr("Merge behind the clip"), NodeAction::MergeBehind, image);
    EffectStack probe = stack_;
    add(tr("Swap Background / Foreground"), NodeAction::SwapInputs, probe.swapInputs(index));
    menu.addSeparator();
    if (!isMarked(item)) { // the menu is about the node it was opened on
        setSelection(index, NoWire);
    }
    add(tr("Group into VFX Container\tCtrl+G"), NodeAction::Group, canGroup());
    if (SubnetGraph::isContainer(node)) {
        add(tr("Dissolve VFX Container"), NodeAction::Ungroup, true);
    }
    menu.exec(event->globalPos());
    event->accept();
}

QColor EffectNodeGraph::portColour(EffectStream stream) {
    return streamColour(stream, ImagePortColour);
}

QColor EffectNodeGraph::dragColour(const PortHit& from) const {
    if (!from.node) {
        return SnapColour;
    }
    const EffectStream stream = from.output ? from.node->outStream(from.port) : from.node->portStream(from.port);
    return streamColour(stream, ImageOutColour);
}

void EffectNodeGraph::markCompatible(const PortHit& from) {
    const auto mark = [&](EffectNodeItem* item) {
        if (!item) {
            return;
        }
        std::vector<int> ports;
        std::vector<int> outputs;
        if (item != from.node) {
            if (from.output) {
                for (const EffectPort& port : item->ports()) {
                    if (stack_.canConnect(from.source(), item->endpoint(), port.index)) {
                        ports.push_back(port.index);
                    }
                }
            } else {
                for (const EffectStack::Output& output : item->outputs()) {
                    if (stack_.canConnect(output.endpoint, from.node->endpoint(), from.port)) {
                        outputs.push_back(EffectStack::outputOfEndpoint(output.endpoint));
                    }
                }
            }
        }
        item->setDragCompatibility(true, std::move(ports), std::move(outputs));
    };
    mark(input_);
    mark(output_);
    for (EffectNodeItem* node : nodes_) {
        mark(node);
    }
}

void EffectNodeGraph::clearCompatible() {
    const auto clear = [](EffectNodeItem* item) {
        if (item) {
            item->setDragCompatibility(false, {}, {});
        }
    };
    clear(input_);
    clear(output_);
    for (EffectNodeItem* node : nodes_) {
        clear(node);
    }
}

EffectNodeGraph::PortState EffectNodeGraph::portState(int endpoint, bool output, int port) const {
    const EffectNodeItem* item = itemOf(endpoint);
    if (!item || !item->dragActive()) {
        return PortState::Normal;
    }
    const bool compatible = output ? item->outputCompatible(EffectStack::outputOfEndpoint(endpoint)) : item->portCompatible(port);
    return compatible ? PortState::Compatible : PortState::Incompatible;
}

QString EffectNodeGraph::portToolTip(const QPointF& scenePos) const {
    const PortHit hit = portAt(scenePos);
    if (!hit.node) {
        return {};
    }
    const EffectCatalog& catalog = EffectCatalog::instance();
    QString text;
    if (hit.output) {
        text = catalog.outputHint(hit.node->outStream(hit.port));
    } else {
        for (const EffectPort& port : hit.node->ports()) {
            if (port.index == hit.port) {
                text = catalog.portHint(port);
            }
        }
    }
    return text.isEmpty() ? text : QStringLiteral("%1 — %2").arg(hit.node->title(), text);
}

bool EffectNodeGraph::viewportEvent(QEvent* event) {
    if (event->type() == QEvent::ToolTip) {
        const auto* help = static_cast<QHelpEvent*>(event);
        const QString text = portToolTip(mapToScene(help->pos()));
        if (!text.isEmpty()) {
            // Rich text, so Qt wraps it: the mask hint names every source and format.
            QToolTip::showText(help->globalPos(),
                               QStringLiteral("<qt>%1</qt>")
                                   .arg(text.toHtmlEscaped()),
                               viewport());
            return true;
        }
    }
    return QGraphicsView::viewportEvent(event);
}

bool EffectNodeGraph::isDragOut(const QPointF& viewportPos) const {
    // A margin, so a node pushed against the edge still just moves.
    return !QRectF(viewport()->rect()).adjusted(-DragOutMargin, -DragOutMargin, DragOutMargin, DragOutMargin)
                .contains(viewportPos);
}

bool EffectNodeGraph::startNodeDragOut(const QPointF& viewportPos) {
    auto* node = dynamic_cast<EffectNodeItem*>(scene_->mouseGrabberItem());
    if (!node || !isDragOut(viewportPos)) {
        return false;
    }
    // Out of the graph: not a move. Everything goes back where it was, the
    // node travels as NodeMimeType (the Node Viewer takes it).
    const std::vector<EffectNodeItem*> group = isMarked(node) ? marked_ : std::vector<EffectNodeItem*>{node};
    node->ungrabMouse();
    movingGroup_ = true;
    for (EffectNodeItem* item : group) {
        item->setPos(item->pressPosition());
    }
    movingGroup_ = false;
    updateWires();
    collapseOnRelease_ = false;
    auto* mime = new QMimeData;
    mime->setData(QLatin1String(NodeMimeType), encodeNode(node->outputs().empty() ? node->endpoint() : node->outputs().front().endpoint));
    mime->setText(node->title());
    auto* drag = new QDrag(this);
    drag->setMimeData(mime);
    drag->exec(Qt::CopyAction);
    return true;
}
