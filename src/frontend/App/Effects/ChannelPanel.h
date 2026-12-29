#pragma once

#include "backend/Effects/Catalog/EffectCatalog.h"
#include "backend/Effects/Channels/ChannelRouting.h"

#include <QStringList>
#include <QWidget>

#include <array>
#include <functional>

class QComboBox;
class QLabel;
class RoutingMatrix;

// Under the parameters of a Shuffle, a Channel Copy or a node that reads a layer
// layer: the layers and what goes where, kept as the text of the node
// (ChannelRouting).
class ChannelPanel final : public QWidget {
public:
    using ChangedHandler = std::function<void(const QString& routing)>;

    explicit ChannelPanel(QWidget* parent = nullptr);

    // `layers`: what the lists offer; a layer the node names is always shown.
    void setNode(ChannelRole role, const QString& routing, const QStringList& layers);
    void setChangedHandler(ChangedHandler handler) { changedHandler_ = std::move(handler); }

private:
    void showShuffle(const QStringList& layers);
    void showCopy(const QStringList& layers);
    void showDepth(const QStringList& layers);
    void changed(const QString& routing);

    ChannelRouting::Shuffle shuffle_;
    ChannelRouting::Copy copy_;
    ChannelRouting::Copy::Pick depth_;
    QWidget* shufflePage_ = nullptr;
    QWidget* copyPage_ = nullptr;
    QWidget* depthPage_ = nullptr;
    QLabel* depthTitle_ = nullptr;
    QComboBox* depthLayer_ = nullptr;
    QComboBox* depthChannel_ = nullptr;
    RoutingMatrix* matrix_ = nullptr;
    std::array<QComboBox*, 2> in_{};
    std::array<QComboBox*, 2> out_{};
    std::array<QComboBox*, 4> pickLayer_{};
    std::array<QComboBox*, 4> pickChannel_{};
    ChangedHandler changedHandler_;
};
