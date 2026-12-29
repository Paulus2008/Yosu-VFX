#pragma once

#include "GradeValueRow.h"

#include <QWidget>

#include <array>
#include <functional>

class ColorWheel;

// One tone column of the Color page (Lift, Gamma, Gain or Offset): title
// with a reset for the whole column, a colour wheel (balance) and a master
// row (the mean of r, g, b), all over one per-channel value (ToneBalance).
// A double click on the wheel resets only the colour; the column reset
// resets colour and master. Each change calls the handler once.
class ToneWheelColumn final : public QWidget {
public:
    using Value = std::array<float, 3>;
    using ChangedHandler = std::function<void(const Value&)>;

    // `master`: range and neutral of the master (the neutral is the same
    // for all channels); `wheelRange`: channel deviation at the rim.
    ToneWheelColumn(const QString& title, const GradeRange& master, float wheelRange,
                    QWidget* parent = nullptr);

    // Without notification.
    void setValue(const Value& value);
    void setChangedHandler(ChangedHandler handler);

private:
    void change(const Value& value);
    void changeMaster(double master);
    void changeBalance(QPointF balance);

    GradeRange master_;
    float wheelRange_;
    Value value_{};
    ColorWheel* wheel_ = nullptr;
    GradeValueRow* masterRow_ = nullptr;
    ChangedHandler changedHandler_;
};
