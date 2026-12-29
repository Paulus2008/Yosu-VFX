#include "GraphWriter.h"

#include "backend/Effects/Catalog/TextValues.h"
#include "backend/Effects/Roto/RotoParameters.h"

#include <algorithm>
#include <cmath>

GraphWriter::GraphWriter(const QSize& size, const FrameRate& rate, qint64 start)
    : width_(size.isEmpty() ? 1920.0F : 1080.0F * static_cast<float>(size.width()) / static_cast<float>(size.height())),
      pixel_(size.isEmpty() ? 1.0F : static_cast<float>(size.height()) / 1080.0F),
      rate_(rate), start_(start) {}

EffectInstance& GraphWriter::at(int node) { return nodes_[static_cast<std::size_t>(node - 1)]; }

int GraphWriter::indexOf(int node, const char* value) const {
    int index = 0;
    const EffectInstance& instance = nodes_[static_cast<std::size_t>(node - 1)];
    for (const EffectParameter& parameter : EffectCatalog::instance().find(instance.effectId)->parameters()) {
        if (parameter.id == QLatin1String(value)) {
            return index;
        }
        index += parameter.floatCount();
    }
    qFatal("GraphWriter: %s has no value %s", qPrintable(instance.effectId), value);
    return -1;
}

int GraphWriter::node(const char* effectId, Values values) {
    nodes_.push_back(EffectStack::instanceOf(QLatin1String(effectId)));
    const int id = static_cast<int>(nodes_.size());
    nodes_.back().nodeId = id;
    nodes_.back().container = container_;
    if (nodes_.back().effectId.isEmpty()) {
        qFatal("GraphWriter: no effect %s", effectId);
    }
    for (const auto& [name, value] : values) {
        set(id, name, value);
    }
    return id;
}

int GraphWriter::after(int source, const char* effectId, Values values) {
    const int id = node(effectId, values);
    wire(source, id);
    return id;
}

int GraphWriter::enter(Values values) {
    const int id = node("simulation.subnet", values);
    at(id).values[SubnetValues::Start] += start();
    at(id).values[SubnetValues::End] += start();
    container_ = id;
    return id;
}

int GraphWriter::words(const QString& text, float size, float x, float y, Values values) {
    using namespace TextValues;
    const int id = node(EffectId);
    EffectInstance& instance = at(id);
    instance.text = text;
    instance.values[Size] = pixels(size);
    instance.values[PositionX] = pixels(x);
    instance.values[PositionY] = pixels(y);
    for (const auto& [name, value] : values) {
        set(id, name, value);
    }
    for (const int length : {OutlineWidth, OutlineSoftness, ShadowX, ShadowY, ShadowBlur}) {
        instance.values[static_cast<std::size_t>(length)] *= pixel_;
    }
    return id;
}

int GraphWriter::solid(const Rgb& rgb, float opacity) {
    const int id = node("composite.background", {{"opacity", opacity}});
    colour(id, "color", rgb);
    return id;
}

int GraphWriter::rectangle(const Box& box, Values values) {
    const int id = node("mask.rectangle", {{"centerX", shareX(box.x)}, {"centerY", shareY(box.y)}, {"width", box.width / width_},
                                           {"height", box.height / 1080.0F}, {"feather", 0.0F}});
    for (const auto& [name, value] : values) {
        set(id, name, value);
    }
    return id;
}

int GraphWriter::ellipse(const Box& box, Values values) {
    const int id = rectangle(box);
    EffectInstance ellipse = EffectStack::instanceOf(QStringLiteral("mask.ellipse"));
    ellipse.nodeId = id;
    std::copy_n(at(id).values.begin(), 6, ellipse.values.begin()); // both begin with place, turn and feather
    at(id) = std::move(ellipse);
    for (const auto& [name, value] : values) {
        set(id, name, value);
    }
    return id;
}

int GraphWriter::shapes(std::vector<BezierShape> shapes, Values values) {
    const int id = node("mask.bezier", {{"feather", 0.0F}});
    RotoDocument document;
    for (BezierShape& shape : shapes) {
        document.shapes.emplace_back(std::move(shape));
    }
    at(id).roto = std::make_shared<const RotoDocument>(std::move(document));
    for (const auto& [name, value] : values) {
        set(id, name, value);
    }
    return id;
}

BezierShape GraphWriter::roundedBox(const Box& box, float radius, ShapeCombine combine) const {
    const float rx = std::min(radius, box.width / 2.0F);
    const float ry = std::min(radius, box.height / 2.0F);
    const float hx = rx * 0.5522848F / width_; // a quarter of a circle
    const float hy = ry * 0.5522848F / 1080.0F;
    BezierShape shape;
    shape.combine = combine;
    // Clockwise from the top left: where each side begins and ends.
    const auto add = [&](float x, float y, float inX, float inY, float outX, float outY) {
        BezierPoint point;
        point.x = shareX(box.x + x);
        point.y = shareY(box.y + y);
        point.inX = inX;
        point.inY = inY;
        point.outX = outX;
        point.outY = outY;
        point.broken = true;
        shape.points.push_back(point);
    };
    const float right = box.width / 2.0F;
    const float low = box.height / 2.0F;
    if (radius <= 0.0F) {
        add(-right, -low, 0, 0, 0, 0);
        add(right, -low, 0, 0, 0, 0);
        add(right, low, 0, 0, 0, 0);
        add(-right, low, 0, 0, 0, 0);
        return shape;
    }
    add(-right + rx, -low, -hx, 0, 0, 0);
    add(right - rx, -low, 0, 0, hx, 0);
    add(right, -low + ry, 0, -hy, 0, 0);
    add(right, low - ry, 0, 0, 0, hy);
    add(right - rx, low, hx, 0, 0, 0);
    add(-right + rx, low, 0, 0, -hx, 0);
    add(-right, low - ry, 0, hy, 0, 0);
    add(-right, -low + ry, 0, 0, 0, -hy);
    return shape;
}

int GraphWriter::over(int below, int above, int mask, Values values) {
    const int id = node("composite.merge", values);
    wire(below, id);
    wire(above, id, EffectPorts::Second);
    if (mask != EffectStack::Unconnected) {
        wire(mask, id, EffectPorts::Mask);
    }
    return id;
}

void GraphWriter::wire(int source, int target, int port) { at(target).setInputAt(port, source); }

void GraphWriter::set(int node, const char* value, float to) {
    at(node).values[static_cast<std::size_t>(indexOf(node, value))] = to;
}

void GraphWriter::colour(int node, const char* value, const Rgb& to) {
    std::copy(to.begin(), to.end(), at(node).values.begin() + indexOf(node, value));
}

void GraphWriter::key(int node, const char* value, double seconds, float to, KeyframeInterpolation interpolation) {
    const int index = indexOf(node, value);
    EffectInstance& instance = at(node);
    KeyframeTrack track = instance.animation.track(index) ? *instance.animation.track(index) : KeyframeTrack();
    track.set(start_ + std::llround(seconds * rate_.framesPerSecond()), to, interpolation);
    instance.animation.setTrack(index, std::move(track));
}

void GraphWriter::drive(int node, const char* value, const QString& expression) {
    QString counted = expression;
    if (start_ != 0) {
        counted.replace(QLatin1String("time"), QStringLiteral("(time-%1)").arg(static_cast<double>(start_) / rate_.framesPerSecond(), 0, 'f', 6));
    }
    at(node).links.set({indexOf(node, value), counted, 0});
}

void GraphWriter::fadeIn(int text, double from, double to) {
    for (const char* opacity : {"fillOpacity", "outlineOpacity", "shadowOpacity"}) {
        const float full = at(text).values[static_cast<std::size_t>(indexOf(text, opacity))];
        if (full > 0.0F) {
            key(text, opacity, from, 0.0F);
            key(text, opacity, to, full);
        }
    }
}

EffectStack GraphWriter::take(int output) {
    EffectStack stack;
    std::vector<int> ids(nodes_.size() + 1, EffectStack::MediaIn);
    for (std::size_t node = 0; node < nodes_.size(); ++node) {
        EffectInstance instance = nodes_[node];
        instance.nodeId = 0;
        instance.part = 1;
        instance.container = ids[static_cast<std::size_t>(instance.container)]; // written before what lies in it
        const int index = stack.addUnconnected(std::move(instance));
        const int id = stack.instances()[static_cast<std::size_t>(index)].nodeId;
        ids[node + 1] = id;
        if (stack.instances()[static_cast<std::size_t>(index)].effectId == QLatin1String("simulation.subnet")) {
            while (!stack.nodesIn(id).empty()) { // what a new container holds: the template brings its own
                stack.remove(stack.nodesIn(id).back());
            }
        }
    }
    // Inside of the containers first: their outputs are what is wired there.
    for (const bool inside : {true, false}) {
        for (std::size_t node = 0; node < nodes_.size(); ++node) {
            if ((nodes_[node].container != 0) != inside) {
                continue;
            }
            for (int port = 0; port < nodes_[node].portCount(); ++port) {
                const int source = nodes_[node].inputAt(port);
                if (source < 0) {
                    continue;
                }
                const int from = EffectStack::endpointOf(ids[static_cast<std::size_t>(EffectStack::nodeOfEndpoint(source))], EffectStack::outputOfEndpoint(source));
                if (!stack.connect(from, ids[node + 1], port)) {
                    qFatal("GraphWriter: node %d (%s) does not fit into port %d of node %d (%s)", source,
                           source > 0 ? qPrintable(nodes_[static_cast<std::size_t>(EffectStack::nodeOfEndpoint(source) - 1)].effectId) : "Media In", port,
                           static_cast<int>(node) + 1, qPrintable(nodes_[node].effectId));
                }
            }
        }
    }
    stack.connect(ids[static_cast<std::size_t>(output)], EffectStack::MediaOut);
    return stack;
}
