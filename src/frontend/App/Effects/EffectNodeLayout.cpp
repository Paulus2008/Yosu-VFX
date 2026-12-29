#include "EffectNodeLayout.h"

#include "App/Theme/UiMetrics.h"
#include "backend/Effects/Stack/SubnetGraph.h"
#include "backend/ImageIO/MediaAddress.h"

#include <QObject>

#include <algorithm>
#include <cmath>

namespace {

// In line heights of the body font.
constexpr double HeaderLines = 1.375;
constexpr double MinimumWidthLines = 9.375;
constexpr double MinimumHeightLines = 4.125;
constexpr double MiddleGapLines = 2.0;  // port names to the status right of them
constexpr double PaddingLines = 0.375;  // a text to a port on the edge
constexpr double TextGapLines = 0.5;    // a text to the bypass dot or the next dock name
constexpr double DockLines = 1.875;     // names of the docks above the bottom edge

// Room of a text: whole pixels, never less than the font needs.
qreal widthOf(const QFont& font, const QString& text) {
    return UiMetrics::textWidth(font, text) + 1;
}

// Docks show their first word ("Mesh Manager" -> "Mesh"); the full name is
// the port label in the tooltip.
QString dockName(const EffectPort& port) {
    return port.label.section(QLatin1Char(' '), 0, 0);
}

} // namespace

NodeContent NodeContent::of(const EffectStack& stack, int endpoint) {
    NodeContent content;
    if (endpoint == EffectStack::MediaIn) {
        content.title = QObject::tr("Media In");
        content.outputs = {{EffectStack::MediaIn, QString(), EffectStream::Image}};
        content.statuses[Live] = QObject::tr("Clip source (working space)");
        return content;
    }
    content.ports = stack.portsOf(endpoint);
    if (endpoint == EffectStack::MediaOut) {
        content.title = QObject::tr("Media Out");
        content.statuses[Live] = QObject::tr("Clip on the timeline");
        content.statuses[NotConnected] = QObject::tr("Pass-through");
        return content;
    }
    const EffectInstance& instance = stack.instances()[static_cast<std::size_t>(stack.indexOfNode(endpoint))];
    const EffectDefinition* const effect = EffectCatalog::instance().find(instance.effectId);
    content.title = !instance.media.isEmpty() ? MediaAddress::displayName(instance.media)
                    : effect                  ? effect->name()
                                              : instance.effectId;
    content.statuses = {effect ? effectCategoryName(effect->category()) : QObject::tr("unknown effect"),
                        QObject::tr("Bypassed"), QObject::tr("Not connected")};
    if (SubnetGraph::isContainer(instance) || (effect && effect->simulationOp() == SimulationOp::Subnet)) {
        content.statuses[Baked] = QObject::tr("Baked / Ready");
        content.statuses[Stale] = QObject::tr("Dirty / Stale");
        content.statuses[Baking] = QObject::tr("Baking…");
        content.statuses[Frozen] = QObject::tr("Frozen");
    }
    content.bypassDot = !SubnetGraph::isBoundary(instance); // the ends of a container are always there
    content.outputs = stack.outputsOf(endpoint);
    return content;
}

NodeFonts::NodeFonts(const QFont& base) : body(base), title(base), port(base) {
    body.setBold(false);
    title.setBold(true);
    port.setBold(false);
    port.setPointSizeF(std::max(6.5, base.pointSizeF() - 1.5));
}

qreal NodeLayout::headerHeight(const QFont& base) {
    return UiMetrics::scaled(base, HeaderLines);
}

qreal NodeLayout::minimumWidth(const QFont& base) {
    return UiMetrics::scaled(base, MinimumWidthLines);
}

NodeLayout::NodeLayout(const NodeContent& content, const NodeFonts& fonts) {
    const qreal line = UiMetrics::lineHeight(fonts.body);
    const qreal padding = PortRadius + std::ceil(line * PaddingLines);
    const qreal gap = std::ceil(line * TextGapLines);
    header = headerHeight(fonts.body);

    const auto docked = static_cast<std::size_t>(
        std::count_if(content.ports.begin(), content.ports.end(), [](const EffectPort& p) { return p.docked; }));
    const std::size_t side = content.ports.size() - docked;
    // One input sits in the middle without a name, several are rows; the same for
    // outputs, below the status.
    const bool namedOutputs = std::any_of(content.outputs.begin(), content.outputs.end(),
                                          [](const EffectStack::Output& output) { return !output.label.isEmpty(); });
    const bool named = side > 1 || namedOutputs;
    const QFont& statusFont = named ? fonts.port : fonts.body;

    std::array<qreal, NodeContent::StatusCount> statusWidths{};
    for (std::size_t index = 0; index < statusWidths.size(); ++index) {
        statusWidths[index] = widthOf(statusFont, content.statuses[index]);
    }
    const qreal statusWidth = *std::max_element(statusWidths.begin(), statusWidths.end());
    std::vector<qreal> portWidths(content.ports.size(), 0.0);
    qreal names = 0.0;
    qreal dockWidth = 0.0;
    for (std::size_t index = 0; index < content.ports.size(); ++index) {
        const EffectPort& port = content.ports[index];
        if (port.docked) {
            portWidths[index] = widthOf(fonts.title, dockName(port));
            dockWidth = std::max(dockWidth, portWidths[index]);
        } else if (named) {
            portWidths[index] = widthOf(fonts.port, port.label);
            names = std::max(names, portWidths[index]);
        }
    }
    std::vector<qreal> outputWidths(content.outputs.size(), 0.0);
    qreal right = statusWidth;
    for (std::size_t index = 0; namedOutputs && index < content.outputs.size(); ++index) {
        outputWidths[index] = widthOf(fonts.port, content.outputs[index].label);
        right = std::max(right, outputWidths[index]);
    }

    const qreal titleWidth = widthOf(fonts.title, content.title);
    const qreal dot = content.bypassDot ? gap + 2 * BypassRadius : 0.0;
    const qreal rows = named ? names + std::ceil(line * MiddleGapLines) + right : statusWidth;
    const qreal width = std::max({minimumWidth(fonts.body), 2 * padding + titleWidth + dot, 2 * padding + rows,
                                  docked > 0 ? static_cast<qreal>(docked + 1) * (dockWidth + gap) : 0.0});

    const qreal rowHeight = UiMetrics::lineHeight(fonts.port) + 1;
    const qreal firstRow = header + std::ceil(line * 0.25);
    const std::size_t rowCount = std::max(side, namedOutputs ? content.outputs.size() + 1 : 0);
    docks = std::max<qreal>(UiMetrics::scaled(fonts.body, MinimumHeightLines),
                            named ? firstRow + rowHeight * static_cast<qreal>(rowCount) + std::ceil(line * 0.25) : 0.0);
    const qreal dockHeight = docked > 0 ? UiMetrics::scaled(fonts.body, DockLines) : 0.0;
    size = QSizeF(width, docks + dockHeight);
    bypass = QPointF(width - padding - BypassRadius, header / 2);

    const auto add = [this](Role role, std::size_t port, const QFont& font, const QString& text, qreal left,
                            qreal middle, qreal room) {
        const QFontMetrics& metrics = UiMetrics::metricsOf(font);
        const qreal top = middle - metrics.height() / 2.0;
        texts.push_back({role, port, QRectF(left, top, room, metrics.height()),
                         QPointF(left, top + metrics.ascent()), text, font});
    };
    texts.reserve(content.ports.size() + content.outputs.size() + 2);
    add(Role::Title, 0, fonts.title, content.title, padding, header / 2, titleWidth);
    const QString& status = content.statuses[content.status];
    const qreal shown = statusWidths[content.status];
    add(Role::Status, 0, statusFont, status, named ? width - padding - shown : padding,
        named ? firstRow + rowHeight / 2 : (header + docks) / 2, shown);

    for (std::size_t index = 0; index < content.outputs.size(); ++index) {
        const qreal y = namedOutputs ? firstRow + rowHeight * (static_cast<qreal>(index) + 1.5) : size.height() / 2;
        outputs.emplace_back(width, y);
        if (namedOutputs) {
            add(Role::Output, index, fonts.port, content.outputs[index].label, width - padding - outputWidths[index], y, outputWidths[index]);
        }
    }

    ports.reserve(content.ports.size());
    std::size_t row = 0;
    std::size_t dock = 0;
    for (std::size_t index = 0; index < content.ports.size(); ++index) {
        const EffectPort& port = content.ports[index];
        if (port.docked) {
            const qreal x = width * static_cast<qreal>(++dock) / static_cast<qreal>(docked + 1);
            const qreal room = portWidths[index];
            ports.emplace_back(x, size.height());
            // Ends above the port, which reaches into the node.
            add(Role::Dock, index, fonts.title, dockName(port), x - room / 2,
                docks + (dockHeight - PortRadius - 2) / 2, room);
        } else if (named) {
            const qreal y = firstRow + rowHeight * (static_cast<qreal>(row++) + 0.5);
            ports.emplace_back(0.0, y);
            add(Role::Port, index, fonts.port, port.label, padding, y, portWidths[index]);
        } else {
            ports.emplace_back(0.0, docks / 2);
        }
    }
}
