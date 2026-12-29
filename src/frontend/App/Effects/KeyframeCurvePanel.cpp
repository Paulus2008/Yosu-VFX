#include "KeyframeCurvePanel.h"

#include "backend/Effects/Catalog/EffectCatalog.h"
#include "backend/Effects/Stack/EffectStack.h"

#include <QComboBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QSignalBlocker>
#include <QVBoxLayout>

KeyframeCurvePanel::KeyframeCurvePanel(QWidget* parent)
    : QWidget(parent), parameter_(new QComboBox(this)), editor_(new KeyframeCurveEditor(this)) {
    setObjectName(QStringLiteral("keyframeCurvePanel"));
    parameter_->setObjectName(QStringLiteral("keyframeCurveParameter"));
    auto* header = new QHBoxLayout;
    header->addWidget(new QLabel(tr("Curve"), this));
    header->addWidget(parameter_);
    header->addStretch(1);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(2);
    layout->addLayout(header);
    layout->addWidget(editor_, 1); // full width: the axis of the key time line
    connect(parameter_, &QComboBox::currentIndexChanged, this, [this] { showTrack(); });
    editor_->setChangedHandler([this](const KeyframeTrack& track) {
        if (changedHandler_ && valueIndex() >= 0) {
            changedHandler_(valueIndex(), track);
        }
    });
}

int KeyframeCurvePanel::valueIndex() const {
    const int row = parameter_->currentIndex();
    return row >= 0 && row < static_cast<int>(entries_.size()) ? entries_[static_cast<std::size_t>(row)].valueIndex
                                                               : -1;
}

void KeyframeCurvePanel::setNode(const EffectInstance* node) {
    const int shown = valueIndex();
    entries_.clear();
    const EffectDefinition* definition = node ? EffectCatalog::instance().find(node->effectId) : nullptr;
    int index = 0;
    for (const EffectParameter& parameter : definition ? definition->parameters() : std::vector<EffectParameter>{}) {
        const int count = parameter.floatCount();
        for (int i = 0; i < count; ++i) {
            if (const KeyframeTrack* track = node->animation.track(index + i)) {
                const QString channel = count > 1 ? QStringLiteral(" ") + QStringLiteral("RGB").mid(i, 1) : QString();
                entries_.push_back({index + i, parameter.label + channel, parameter.minimum, parameter.maximum, *track});
            }
        }
        index += count;
    }
    const QSignalBlocker blocker(parameter_);
    parameter_->clear();
    int row = entries_.empty() ? -1 : 0;
    for (std::size_t i = 0; i < entries_.size(); ++i) {
        parameter_->addItem(entries_[i].label);
        if (entries_[i].valueIndex == shown) {
            row = static_cast<int>(i);
        }
    }
    parameter_->setCurrentIndex(row);
    parameter_->setEnabled(!entries_.empty());
    showTrack();
}

void KeyframeCurvePanel::showTrack() {
    const int row = parameter_->currentIndex();
    if (row < 0 || row >= static_cast<int>(entries_.size())) {
        editor_->setTrack({}, 0.0F, 1.0F);
        return;
    }
    const Entry& entry = entries_[static_cast<std::size_t>(row)];
    editor_->setTrack(entry.track, entry.minimum, entry.maximum);
}
