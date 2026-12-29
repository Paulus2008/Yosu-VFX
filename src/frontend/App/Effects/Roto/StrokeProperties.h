#pragma once

#include "backend/Effects/Roto/RotoStroke.h"

#include <QWidget>

#include <functional>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QFormLayout;
class QSpinBox;
class QToolButton;

// The brush: everything about a stroke but its points. The owner says whose
// values they are (a stroke, or what the next one is painted with).
class StrokeProperties final : public QWidget {
public:
    explicit StrokeProperties(QWidget* parent = nullptr);
    void setChangedHandler(std::function<void(const RotoStroke&)> handler) { handler_ = std::move(handler); }

    void setStroke(const RotoStroke& stroke);
    const RotoStroke& stroke() const noexcept { return stroke_; }
    void setToolEditable(bool editable);

private:
    void changed();
    void refresh();
    QDoubleSpinBox* real(const char* name, double minimum, double maximum, double step, const QString& suffix, const QString& tip);
    QSpinBox* whole(const char* name, const QString& tip);
    QComboBox* choice(const char* name, const QStringList& entries, const QString& tip);

    RotoStroke stroke_;
    std::function<void(const RotoStroke&)> handler_;
    bool refreshing_ = false;
    QFormLayout* form_ = nullptr;
    QComboBox* tool_ = nullptr;
    QDoubleSpinBox* size_ = nullptr;
    QDoubleSpinBox* hardness_ = nullptr;
    QDoubleSpinBox* opacity_ = nullptr;
    QWidget* colourRow_ = nullptr;
    std::array<QDoubleSpinBox*, 3> colour_{};
    QToolButton* swatch_ = nullptr;
    QComboBox* blend_ = nullptr;
    QComboBox* range_ = nullptr;
    QSpinBox* first_ = nullptr;
    QSpinBox* last_ = nullptr;
    QComboBox* source_ = nullptr;
    QSpinBox* frameOffset_ = nullptr;
    QDoubleSpinBox* offsetX_ = nullptr;
    QDoubleSpinBox* offsetY_ = nullptr;
    QDoubleSpinBox* rotation_ = nullptr;
    QDoubleSpinBox* scale_ = nullptr;
};
