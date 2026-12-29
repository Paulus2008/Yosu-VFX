#pragma once

#include "App/Color/Pages/StagePage.h"

#include <array>

class CurveEditor;
class QPushButton;
class QToolButton;

// The curves of a stage: a button per curve (marked where it does something) and
// the editor of the chosen one.
class CurvesPage final : public StagePage {
public:
    explicit CurvesPage(QWidget* parent = nullptr);

private:
    void showStage() override;
    void choose(GradeCurveKind kind);

    std::array<QToolButton*, GradeCurveKinds> kinds_{};
    CurveEditor* editor_ = nullptr;
    QPushButton* reset_ = nullptr;
};
