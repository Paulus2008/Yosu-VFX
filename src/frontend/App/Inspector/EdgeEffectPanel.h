#pragma once

#include "backend/Effects/Composition/TransitionKind.h"

#include <QWidget>

#include <functional>

class QComboBox;
class QDoubleSpinBox;
class QFormLayout;
class QLabel;
class QPushButton;
class QSpinBox;

// Inspector section of the fade or transition selected on the timeline
// (click on it): type, its shape (direction, soft edge, border, motion
// blur; what the type has), where it lies at the cut, length in frames with
// its seconds and the longest length that fits, and Remove. A double-click on
// the name of a value resets it. Shows a hint without selection.
class EdgeEffectPanel final : public QWidget {
public:
    struct State {
        bool valid = false;
        QString name;           // "Fade In", "Push", ...
        bool transition = false;
        TransitionStyle style;
        int frames = 0;
        int maximumFrames = 0;
        double framesPerSecond = 24.0;
    };
    struct Handlers {
        std::function<void(const TransitionStyle&, int frames)> changed;
        std::function<void()> remove;
    };

    explicit EdgeEffectPanel(QWidget* parent = nullptr);

    void setState(const State& state);
    void setHandlers(Handlers handlers);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void notifyChanged();
    double defaultOf(const QWidget* field) const;
    void updateSeconds();
    void showShape(const TransitionStyle& style);
    TransitionStyle style() const;
    QDoubleSpinBox* addNumber(QFormLayout* form, const QString& label, const char* name, double maximum,
                              const QString& suffix);

    QLabel* title_ = nullptr;
    QLabel* hint_ = nullptr;
    QWidget* controls_ = nullptr;
    QFormLayout* form_ = nullptr;
    QComboBox* kind_ = nullptr;
    QComboBox* alignment_ = nullptr;
    QDoubleSpinBox* angle_ = nullptr; // absolute, unlike TransitionShape::turn
    QDoubleSpinBox* softness_ = nullptr;
    QDoubleSpinBox* border_ = nullptr;
    std::array<QDoubleSpinBox*, 3> colour_{}; // may exceed 1 (HDR)
    QDoubleSpinBox* motionBlur_ = nullptr;
    QDoubleSpinBox* amount_ = nullptr; // percent
    QSpinBox* frames_ = nullptr;
    QLabel* seconds_ = nullptr;
    QPushButton* remove_ = nullptr;
    State state_;
    Handlers handlers_;
};
