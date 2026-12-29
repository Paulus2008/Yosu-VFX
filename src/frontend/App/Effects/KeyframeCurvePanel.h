#pragma once

#include "KeyframeCurveEditor.h"

struct EffectInstance;
class QComboBox;

// The curve editor with the choice of the animated parameter of the selected
// node (Effects page, above the key time line).
class KeyframeCurvePanel final : public QWidget {
public:
    using ChangedHandler = std::function<void(int valueIndex, const KeyframeTrack&)>;

    explicit KeyframeCurvePanel(QWidget* parent = nullptr);

    // The selected node (null = none). The shown parameter stays selected as
    // long as the node has keys on it.
    void setNode(const EffectInstance* node);
    void setChangedHandler(ChangedHandler handler) { changedHandler_ = std::move(handler); }
    KeyframeCurveEditor* editor() const noexcept { return editor_; }
    int valueIndex() const;

private:
    void showTrack();

    struct Entry {
        int valueIndex = 0;
        QString label;
        float minimum = 0.0F;
        float maximum = 1.0F;
        KeyframeTrack track;
    };
    std::vector<Entry> entries_;
    QComboBox* parameter_ = nullptr;
    KeyframeCurveEditor* editor_ = nullptr;
    ChangedHandler changedHandler_;
};
