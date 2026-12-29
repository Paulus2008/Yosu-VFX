#include "ClipTargetSelector.h"

#include <QSignalBlocker>

#include <algorithm>

#include <utility>

bool ClipTargets::operator==(const ClipTargets& other) const {
    if (atPlayhead.size() != other.atPlayhead.size() || pinnedClipId != other.pinnedClipId ||
        pinnedLabel != other.pinnedLabel || currentClipId != other.currentClipId ||
        description != other.description) {
        return false;
    }
    for (std::size_t i = 0; i < atPlayhead.size(); ++i) {
        if (atPlayhead[i].clipId != other.atPlayhead[i].clipId ||
            atPlayhead[i].label != other.atPlayhead[i].label) {
            return false;
        }
    }
    return true;
}

ClipTargetSelector::ClipTargetSelector(QWidget* parent) : QComboBox(parent) {
    setToolTip(tr("Clip whose effects are edited. Automatic = the topmost visible clip at the "
                  "playhead; pick a clip below it to edit a hidden one."));
    setTargets({});
    connect(this, &QComboBox::activated, this, [this](int index) {
        if (handler_) {
            handler_(itemData(index).toInt());
        }
    });
}

void ClipTargetSelector::setTargets(const ClipTargets& targets) {
    if (count() > 0 && targets == targets_) {
        return;
    }
    targets_ = targets;
    const QSignalBlocker blocker(this);
    clear();
    addItem(tr("Top clip at playhead"), -1);
    bool pinnedListed = targets.pinnedClipId < 0;
    for (std::size_t level = 0; level < targets.atPlayhead.size(); ++level) {
        const ClipTargets::Entry& entry = targets.atPlayhead[level];
        addItem(level == 0 ? tr("%1 (top)").arg(entry.label) : entry.label, entry.clipId);
        pinnedListed = pinnedListed || entry.clipId == targets.pinnedClipId;
    }
    if (!pinnedListed) {
        addItem(tr("%1 (not at playhead)").arg(targets.pinnedLabel), targets.pinnedClipId);
    }
    setCurrentIndex(std::max(0, findData(targets.pinnedClipId)));
}

void ClipTargetSelector::setHandler(Handler handler) {
    handler_ = std::move(handler);
}
