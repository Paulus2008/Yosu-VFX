#pragma once

#include "backend/Effects/Stack/EffectStack.h"

#include <QFont>
#include <QPointF>
#include <QRectF>
#include <QSizeF>
#include <QString>

#include <array>
#include <cstddef>
#include <vector>

// What a node of the graph shows, independent of how it is drawn.
struct NodeContent {
    static constexpr std::size_t Live = 0;
    static constexpr std::size_t Bypassed = 1;
    static constexpr std::size_t NotConnected = 2; // Media Out: pass-through
    // Of a Simulation Subnet: what its cache is.
    static constexpr std::size_t Baked = 3;
    static constexpr std::size_t Stale = 4;
    static constexpr std::size_t Baking = 5;
    static constexpr std::size_t Frozen = 6;
    static constexpr std::size_t StatusCount = 7;

    QString title;
    // Every status the node can show, and the one it shows now. All of them
    // count for its size: bypassing or unplugging a node never resizes it.
    std::array<QString, StatusCount> statuses;
    std::size_t status = Live;
    bool enabled = true;
    std::vector<EffectPort> ports;
    std::vector<EffectStack::Output> outputs;
    bool bypassDot = false;

    // Of the endpoint (node id, EffectStack::MediaIn or MediaOut), live.
    static NodeContent of(const EffectStack& stack, int endpoint);
};

// The fonts of a node, all from the one of the graph.
struct NodeFonts {
    explicit NodeFonts(const QFont& base);
    QFont body;
    QFont title;
    QFont port;
};

// Size of a node and the place of everything in it, in item coordinates.
// Computed once per node (created, renamed, another font); painting only
// reads it. The node is as wide as its longest text needs: nothing is elided
// or wrapped, and no two texts touch.
struct NodeLayout {
    enum class Role { Title, Status, Port, Dock, Output };
    struct Text {
        Role role;
        std::size_t port; // index into NodeContent::ports (Port, Dock) or ::outputs (Output)
        QRectF area;
        QPointF baseline;
        QString text;
        QFont font;
    };

    static constexpr qreal PortRadius = 6.0;
    static constexpr qreal BypassRadius = 6.0;

    NodeLayout(const NodeContent& content, const NodeFonts& fonts);

    // Height of the title strip, and where a dropped node is held.
    static qreal headerHeight(const QFont& base);
    static qreal minimumWidth(const QFont& base);

    QSizeF size;
    qreal header = 0.0;
    qreal docks = 0.0; // top of the dock names; the bottom edge without docks
    QPointF bypass;    // middle of the dot
    std::vector<QPointF> ports; // like NodeContent::ports
    std::vector<QPointF> outputs; // like NodeContent::outputs
    std::vector<Text> texts;
};
