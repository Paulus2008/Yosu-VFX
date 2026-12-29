#pragma once

#include <QComboBox>
#include <QString>

#include <functional>
#include <vector>

// Which clip the Effects and Color pages edit. Effects belong to one clip
// only; there is no timeline-wide stack.
struct ClipTargets {
    struct Entry {
        int clipId = -1;
        QString label;
    };
    // Video clips under the playhead, topmost first (stacking order).
    std::vector<Entry> atPlayhead;
    // Explicitly chosen clip (-1 = follow the topmost clip at the playhead).
    int pinnedClipId = -1;
    // Label of the pinned clip when it is not under the playhead.
    QString pinnedLabel;
    // The clip being edited (-1 = none) and a description of it.
    int currentClipId = -1;
    QString description;

    bool operator==(const ClipTargets& other) const;
    bool operator!=(const ClipTargets& other) const { return !(*this == other); }
};

// Combo box: "Top clip at playhead" (automatic), then the clips under the
// playhead from top to bottom, then the pinned clip if it lies elsewhere.
// Choosing an entry reports its clip id (-1 = automatic).
class ClipTargetSelector final : public QComboBox {
public:
    using Handler = std::function<void(int pinnedClipId)>;

    explicit ClipTargetSelector(QWidget* parent = nullptr);

    void setTargets(const ClipTargets& targets);
    void setHandler(Handler handler);
    const ClipTargets& targets() const noexcept { return targets_; }

private:
    ClipTargets targets_;
    Handler handler_;
};
