#pragma once

#include <QString>
#include <QWidget>

#include <functional>

class DragSpinBox;
class FineSlider;
class QLabel;
class QToolButton;

// Range and neutral value of one grade control.
struct GradeRange {
    double minimum = 0.0;
    double maximum = 1.0;
    double neutral = 0.0;
    int decimals = 3;
    QString unit;
};

// One value of the Color page: label, slider, value field and reset icon.
// A double click on the label or the slider, or the icon, resets it to the
// neutral value. Every change by the user calls the handler exactly once;
// setValue() never does.
class GradeValueRow final : public QWidget {
public:
    using ChangedHandler = std::function<void(double)>;

    GradeValueRow(const QString& label, const GradeRange& range, QWidget* parent = nullptr);

    void setValue(double value);
    void setChangedHandler(ChangedHandler handler);
    // Aligns the sliders of rows stacked in one column.
    void setLabelWidth(int width);
    // Slider and value field only (no label, no reset icon; the slider's
    // double click still resets), for narrow places like a wheel column.
    void setCompact(bool compact);
    int labelWidthHint() const;

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void userChange(double value);

    GradeRange range_;
    // The last value shown or reported (the box already holds a typed one).
    double value_ = 0.0;
    QLabel* label_ = nullptr;
    FineSlider* slider_ = nullptr;
    DragSpinBox* box_ = nullptr;
    QToolButton* reset_ = nullptr;
    ChangedHandler changedHandler_;
};
