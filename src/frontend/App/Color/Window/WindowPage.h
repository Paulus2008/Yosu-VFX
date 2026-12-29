#pragma once

#include "App/Color/Pages/StagePage.h"

class QCheckBox;
class QComboBox;
class QLabel;

// The power window of a stage: shape, place, softness, outside and the
// tracker it follows. In the viewer it has handles (WindowEditor).
class WindowPage final : public StagePage {
public:
    explicit WindowPage(QWidget* parent = nullptr);

private:
    void showStage() override;
    GradeValueRow* addValue(QBoxLayout* into, const QString& id, const QString& label, const GradeRange& range, int (*indexOf)(const GradeWindow&));

    QComboBox* kind_ = nullptr;
    QComboBox* tracker_ = nullptr;
    QCheckBox* outside_ = nullptr;
    QLabel* hint_ = nullptr;
    std::vector<std::pair<GradeValueRow*, int (*)(const GradeWindow&)>> values_;
};
