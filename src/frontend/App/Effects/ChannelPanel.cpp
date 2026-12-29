#include "ChannelPanel.h"

#include "RoutingMatrix.h"

#include <QComboBox>
#include <QGridLayout>
#include <QLabel>
#include <QLineEdit>
#include <QSignalBlocker>
#include <QVBoxLayout>

namespace {

// As narrow as the panel; the list opens as wide as its names.
QComboBox* layerBox(QWidget* parent, const QString& name, const QString& tip) {
    auto* box = new QComboBox(parent);
    box->setObjectName(name);
    box->setToolTip(tip);
    box->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    box->setMinimumContentsLength(8);
    return box;
}

void showLayer(QComboBox* box, QStringList layers, const QString& current) {
    if (!layers.contains(current)) {
        layers.append(current);
    }
    const QSignalBlocker blocker(box);
    QStringList shown;
    for (int i = 0; i < box->count(); ++i) {
        shown.append(box->itemText(i));
    }
    if (shown != layers) {
        box->clear();
        box->addItems(layers);
    }
    box->setCurrentIndex(static_cast<int>(layers.indexOf(current)));
}

} // namespace

ChannelPanel::ChannelPanel(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("channelPanel"));
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(4, 4, 4, 4);

    shufflePage_ = new QWidget(this);
    auto* shuffle = new QGridLayout(shufflePage_);
    shuffle->setContentsMargins(0, 0, 0, 0);
    for (int i = 0; i < 2; ++i) {
        const auto at = static_cast<std::size_t>(i);
        in_[at] = layerBox(shufflePage_, QStringLiteral("shuffleIn%1").arg(i + 1),
                           i == 0 ? tr("The layer of the first input whose channels the columns 1 to 4 are")
                                  : tr("The layer of the second input (of the first, while that is open) for the columns 5 to 8"));
        out_[at] = layerBox(shufflePage_, QStringLiteral("shuffleOut%1").arg(i + 1),
                            tr("The layer the rows are written to: rgba is the picture, any other name makes or replaces that layer"));
        out_[at]->setEditable(true);
        out_[at]->setInsertPolicy(QComboBox::NoInsert);
        shuffle->addWidget(new QLabel(tr("In %1").arg(i + 1), shufflePage_), i, 0);
        shuffle->addWidget(in_[at], i, 1);
        shuffle->addWidget(new QLabel(tr("Out %1").arg(i + 1), shufflePage_), i + 3, 0);
        shuffle->addWidget(out_[at], i + 3, 1);
        connect(in_[at], &QComboBox::currentTextChanged, this, [this, at](const QString& layer) {
            shuffle_.in[at] = layer;
            changed(shuffle_.toString());
        });
        const auto rename = [this, at] {
            // The separator of the saved text is no part of a name.
            const QString layer = out_[at]->currentText().remove(QLatin1Char(';')).trimmed();
            const QString name = layer.isEmpty() ? ChannelRouting::Nothing : layer;
            if (name != shuffle_.out[at]) {
                shuffle_.out[at] = name;
                changed(shuffle_.toString());
            }
        };
        connect(out_[at], &QComboBox::activated, this, rename);
        connect(out_[at]->lineEdit(), &QLineEdit::editingFinished, this, rename);
    }
    matrix_ = new RoutingMatrix(shufflePage_);
    shuffle->addWidget(matrix_, 2, 0, 1, 2, Qt::AlignLeft);
    shuffle->setColumnStretch(1, 1);
    matrix_->setChangedHandler([this](int output, int source) {
        shuffle_.route[static_cast<std::size_t>(output)] = source;
        changed(shuffle_.toString());
    });
    layout->addWidget(shufflePage_);

    copyPage_ = new QWidget(this);
    auto* copy = new QGridLayout(copyPage_);
    copy->setContentsMargins(0, 0, 0, 0);
    for (int i = 0; i < 4; ++i) {
        const auto at = static_cast<std::size_t>(i);
        pickLayer_[at] = layerBox(copyPage_, QStringLiteral("copyLayer%1").arg(i), tr("The layer of B the channel comes from; empty keeps that of A"));
        pickChannel_[at] = new QComboBox(copyPage_);
        pickChannel_[at]->setObjectName(QStringLiteral("copyChannel%1").arg(i));
        pickChannel_[at]->addItems({tr("R / X"), tr("G / Y"), tr("B / Z"), tr("A / W")});
        copy->addWidget(new QLabel(tr("A.%1 from").arg(ChannelRouting::channelNames()[i]), copyPage_), i, 0);
        copy->addWidget(pickLayer_[at], i, 1);
        copy->addWidget(pickChannel_[at], i, 2);
        connect(pickLayer_[at], &QComboBox::currentIndexChanged, this, [this, at](int index) {
            copy_.picks[at].layer = index <= 0 ? QString() : pickLayer_[at]->currentText();
            pickChannel_[at]->setEnabled(index > 0);
            changed(copy_.toString());
        });
        connect(pickChannel_[at], &QComboBox::currentIndexChanged, this, [this, at](int channel) {
            copy_.picks[at].channel = channel;
            changed(copy_.toString());
        });
    }
    copy->setColumnStretch(1, 1);
    layout->addWidget(copyPage_);

    depthPage_ = new QWidget(this);
    auto* depth = new QGridLayout(depthPage_);
    depth->setContentsMargins(0, 0, 0, 0);
    depthLayer_ = layerBox(depthPage_, QStringLiteral("depthLayer"),
                           tr("The layer that is read: of the second input, or of the picture itself while that is open"));
    depthChannel_ = new QComboBox(depthPage_);
    depthChannel_->setObjectName(QStringLiteral("depthChannel"));
    depthChannel_->addItems({tr("R / X"), tr("G / Y"), tr("B / Z"), tr("A / W")});
    depthTitle_ = new QLabel(depthPage_);
    depth->addWidget(depthTitle_, 0, 0);
    depth->addWidget(depthLayer_, 0, 1);
    depth->addWidget(depthChannel_, 0, 2);
    depth->setColumnStretch(1, 1);
    connect(depthLayer_, &QComboBox::currentTextChanged, this, [this](const QString& layer) {
        depth_.layer = layer;
        changed(depth_.toString());
    });
    connect(depthChannel_, &QComboBox::currentIndexChanged, this, [this](int channel) {
        depth_.channel = channel;
        changed(depth_.toString());
    });
    layout->addWidget(depthPage_);
}

void ChannelPanel::setNode(ChannelRole role, const QString& routing, const QStringList& layers) {
    shufflePage_->setVisible(role == ChannelRole::Shuffle);
    copyPage_->setVisible(role == ChannelRole::Copy);
    depthPage_->setVisible(readsLayer(role));
    if (role == ChannelRole::Shuffle) {
        shuffle_ = ChannelRouting::Shuffle::parse(routing);
        showShuffle(layers);
    } else if (readsLayer(role)) {
        depthTitle_->setText(role == ChannelRole::Depth ? tr("Depth from") : tr("Vectors from"));
        depth_ = ChannelRouting::Copy::Pick::parse(routing);
        showDepth(layers);
    } else {
        copy_ = ChannelRouting::Copy::parse(routing);
        showCopy(layers);
    }
}

void ChannelPanel::showShuffle(const QStringList& layers) {
    QStringList offered = layers;
    offered.append(ChannelRouting::Nothing);
    for (std::size_t i = 0; i < 2; ++i) {
        showLayer(in_[i], offered, shuffle_.in[i]);
        // A name being typed stays.
        if (!out_[i]->lineEdit()->hasFocus() || !out_[i]->lineEdit()->isModified()) {
            showLayer(out_[i], offered, shuffle_.out[i]);
        }
    }
    matrix_->setRouting(shuffle_);
}

void ChannelPanel::showCopy(const QStringList& layers) {
    QStringList offered{tr("(keep)")};
    offered.append(layers);
    for (std::size_t i = 0; i < copy_.picks.size(); ++i) {
        const ChannelRouting::Copy::Pick& pick = copy_.picks[i];
        showLayer(pickLayer_[i], offered, pick.layer.isEmpty() ? offered.front() : pick.layer);
        const QSignalBlocker blocker(pickChannel_[i]);
        pickChannel_[i]->setCurrentIndex(pick.channel);
        pickChannel_[i]->setEnabled(!pick.layer.isEmpty());
    }
}

void ChannelPanel::showDepth(const QStringList& layers) {
    showLayer(depthLayer_, layers, depth_.layer);
    const QSignalBlocker blocker(depthChannel_);
    depthChannel_->setCurrentIndex(depth_.channel);
}

void ChannelPanel::changed(const QString& routing) {
    if (changedHandler_) {
        changedHandler_(routing);
    }
}
