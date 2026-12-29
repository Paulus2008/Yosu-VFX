#pragma once

#include "backend/Effects/Roto/RotoShape.h"

#include <QWidget>

#include <functional>

class KeyframeCurveEditor;
class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QPushButton;

// One shape of a Roto node and its selected point: how it combines, its keys
// and how it moves between them, handles, feather and tracker of the point.
class ShapeProperties final : public QWidget {
public:
    // Applied to the shape in the document.
    using Change = std::function<void(RotoShape&)>;

    explicit ShapeProperties(QWidget* parent = nullptr);
    void setChangeHandler(std::function<void(const Change&)> handler) { handler_ = std::move(handler); }

    void setShape(const RotoShape& shape, int point, std::int64_t frame);
    // The frames of the clip, for the timing curve.
    void setRange(std::int64_t first, std::int64_t count);

private:
    void report(const Change& change);
    // The same change to the selected point at every key.
    void reportPoint(const std::function<void(BezierPoint&)>& change);

    std::function<void(const Change&)> handler_;
    int point_ = 0;
    std::int64_t frame_ = 0;
    std::int64_t keyFrame_ = 0; // of the key whose way to the next is shown
    QComboBox* combine_ = nullptr;
    QCheckBox* closed_ = nullptr;
    QCheckBox* broken_ = nullptr;
    QCheckBox* pointFollows_ = nullptr;
    QDoubleSpinBox* feather_ = nullptr;
    QPushButton* key_ = nullptr;
    QComboBox* interpolation_ = nullptr;
    KeyframeCurveEditor* curve_ = nullptr;
};
