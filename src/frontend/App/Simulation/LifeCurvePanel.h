#pragma once

#include "backend/Simulation/LifeCurves.h"

#include <QWidget>

#include <array>
#include <functional>

class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QPushButton;
class LifeCurvePlot;
class LifeRampBar;

// Under the parameters of a ParticleAge node: what happens over the life of a particle,
// kept as the text of the node (LifeCurves). One curve at a time with its keys, and the
// colour ramp: a click adds a key, dragging moves it, a right click removes it; the
// numbers of the selected one stand below.
class LifeCurvePanel final : public QWidget {
public:
    using ChangedHandler = std::function<void(const QString& text)>;

    explicit LifeCurvePanel(QWidget* parent = nullptr);
    void setText(const QString& text);
    void setChangedHandler(ChangedHandler handler) { changedHandler_ = std::move(handler); }

private:
    void show();
    void commit();
    LifeCurves::Track track() const;

    LifeCurves curves_;
    int key_ = -1; // selected, of the curve shown
    int stop_ = -1;
    QComboBox* which_ = nullptr;
    LifeCurvePlot* plot_ = nullptr;
    QDoubleSpinBox* keyAt_ = nullptr;
    QDoubleSpinBox* keyValue_ = nullptr;
    QPushButton* clearCurve_ = nullptr;
    LifeRampBar* bar_ = nullptr;
    QDoubleSpinBox* stopAt_ = nullptr;
    std::array<QDoubleSpinBox*, 3> stopColor_{};
    ChangedHandler changedHandler_;
};
