#pragma once

#include "backend/Effects/Stack/MathCurve.h"

#include <QWidget>

#include <optional>
#include <vector>

// Plot of the curve of a Math node on the Effects page: f(x) for x = 0..1
// (across a mask's feather: 0 = outer edge, 1 = inner edge) on a linear
// scale with labelled ticks. The y range always holds 0 and 1 and grows to
// the curve (ticks 1, 2 or 5 × 10^n); the band 0..1 that a mask uses is
// shaded, values outside it are clipped by the mask input. Above the plot
// the formula with its current numbers, or the error of a custom
// expression.
class CurvePlot final : public QWidget {
public:
    explicit CurvePlot(QWidget* parent = nullptr);

    // Without a curve only `message` (what is wrong with the node), in the
    // height of its lines.
    void setCurve(std::optional<MathCurve> curve, const QString& message = {});
    const std::optional<MathCurve>& curve() const noexcept { return curve_; }
    const QString& message() const noexcept { return message_; }

    // Scale (tests): the y range shown and its tick values.
    double yMinimum() const noexcept { return yMin_; }
    double yMaximum() const noexcept { return yMax_; }
    std::vector<double> yTicks() const;

    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;
    int heightForWidth(int width) const override;

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    void updateRange();
    int messageHeight(int width) const;

    std::optional<MathCurve> curve_;
    QString message_;
    double yMin_ = 0.0;
    double yMax_ = 1.0;
    double yStep_ = 0.25;
};
