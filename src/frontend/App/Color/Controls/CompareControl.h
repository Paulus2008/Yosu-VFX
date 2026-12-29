#pragma once

#include "backend/Effects/Grading/GradeCompare.h"

#include <QWidget>

#include <functional>

class FineSlider;
class QComboBox;

// Before/after in the viewer: Graded / Original / Split, and in Split mode
// a slider for the border (0..1 of the width; double click = middle).
// Every change by the user reports the whole state once.
class CompareControl final : public QWidget {
public:
    using ChangedHandler = std::function<void(const GradeCompare&)>;

    explicit CompareControl(QWidget* parent = nullptr);

    // Without notification.
    void setCompare(const GradeCompare& compare);
    void setChangedHandler(ChangedHandler handler);

private:
    void change(const GradeCompare& compare);

    QComboBox* mode_ = nullptr;
    FineSlider* split_ = nullptr;
    GradeCompare compare_;
    ChangedHandler changedHandler_;
};
