#pragma once

#include "StagePage.h"

class QCheckBox;
class QToolButton;

// The HSL qualifier of a stage: its ranges, the clean-up of the key, and the picker
// for the viewer.
class QualifierPage final : public StagePage {
public:
    enum class Pick { Off, New, Add };
    using PickHandler = std::function<void(Pick)>;

    explicit QualifierPage(QWidget* parent = nullptr);

    // The next click in the viewer picks a colour.
    Pick pick() const { return pick_; }
    void setPick(Pick pick);
    void setPickHandler(PickHandler handler) { picking_ = std::move(handler); }
    void addColours(const std::vector<std::array<float, 3>>& colours);

private:
    void showStage() override;

    QCheckBox* enabled_ = nullptr;
    QCheckBox* invert_ = nullptr;
    QToolButton* pickNew_ = nullptr;
    QToolButton* pickAdd_ = nullptr;
    std::array<QCheckBox*, 3> ranges_{};
    Pick pick_ = Pick::Off;
    PickHandler picking_;
};
