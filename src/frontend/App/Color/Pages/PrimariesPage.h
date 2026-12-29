#pragma once

#include "StagePage.h"

#include <array>
#include <vector>

class QHBoxLayout;
class ToneWheelColumn;

// Primaries of a stage: exposure, contrast, saturation and roll-off as values left;
// Lift, Gamma (power), Gain (slope) and, apart, Offset as wheels right.
class PrimariesPage final : public StagePage {
public:
    explicit PrimariesPage(QWidget* parent = nullptr);

private:
    using Member = std::array<float, 3> ColorCorrection::*;

    void showStage() override;
    QWidget* createValues();
    QWidget* createWheels();
    void addWheel(QHBoxLayout* into, const QString& id, const QString& title, float range, Member member);

    std::vector<std::pair<ToneWheelColumn*, Member>> wheels_;
};
