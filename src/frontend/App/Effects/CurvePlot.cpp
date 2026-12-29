#include "CurvePlot.h"

#include "App/Theme/UiMetrics.h"

#include <QPainter>
#include <QPainterPath>

#include <algorithm>
#include <cmath>

namespace {

constexpr int Samples = 256;
constexpr int Margin = 8;
constexpr double PlotLines = 9.0; // smallest height of the plot in line heights
constexpr double YLimit = 1e6; // the plot stops growing here (values beyond are clipped)

// The smallest 1, 2 or 5 × 10^n that splits `span` into at most `count` steps.
double niceStep(double span, int count) {
    const double raw = span / count;
    const double power = std::pow(10.0, std::floor(std::log10(raw)));
    for (const double factor : {1.0, 2.0, 5.0, 10.0}) {
        if (factor * power >= raw) {
            return factor * power;
        }
    }
    return 10.0 * power;
}

QString tickLabel(double value, double step) {
    const int decimals = std::clamp(static_cast<int>(-std::floor(std::log10(step))), 0, 6);
    return QString::number(value, 'f', decimals);
}

QString axisText() {
    return CurvePlot::tr("x: across the feather (0 = outer edge, 1 = inner edge)");
}

QFont smallFont(const QFont& font) {
    QFont small = font;
    small.setPointSizeF(std::max(6.5, font.pointSizeF() - 1.5));
    return small;
}

} // namespace

CurvePlot::CurvePlot(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("effectCurvePlot"));
    QSizePolicy policy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    policy.setHeightForWidth(true); // the message above the plot wraps
    setSizePolicy(policy);
}

void CurvePlot::setCurve(std::optional<MathCurve> curve, const QString& message) {
    curve_ = std::move(curve);
    message_ = curve_ ? curve_->formula() : message;
    updateRange();
    updateGeometry();
    update();
}

void CurvePlot::updateRange() {
    double low = 0.0;
    double high = 1.0;
    if (curve_) {
        for (int i = 0; i <= Samples; ++i) {
            const double y = (*curve_)(static_cast<float>(i) / Samples);
            low = std::min(low, std::max(y, -YLimit));
            high = std::max(high, std::min(y, YLimit));
        }
    }
    yStep_ = niceStep(high - low, 5);
    yMin_ = std::floor(low / yStep_) * yStep_;
    yMax_ = std::ceil(high / yStep_) * yStep_;
}

std::vector<double> CurvePlot::yTicks() const {
    std::vector<double> ticks;
    for (double y = yMin_; y <= yMax_ + yStep_ * 1e-6; y += yStep_) {
        ticks.push_back(std::abs(y) < yStep_ * 1e-6 ? 0.0 : y);
    }
    return ticks;
}

int CurvePlot::messageHeight(int width) const {
    return fontMetrics().boundingRect(QRect(0, 0, width - 2 * Margin, 0), Qt::TextWordWrap, message_).height() +
           2 * Margin;
}

int CurvePlot::heightForWidth(int width) const {
    return messageHeight(width) + (curve_ ? UiMetrics::scaled(font(), PlotLines) : 0);
}

QSize CurvePlot::sizeHint() const {
    const int width = std::max(minimumSizeHint().width(), UiMetrics::scaled(font(), 20.0));
    return {width, heightForWidth(width)};
}

QSize CurvePlot::minimumSizeHint() const {
    const int width = UiMetrics::textWidth(smallFont(font()), axisText()) + 2 * Margin;
    return {width, heightForWidth(width)};
}

void CurvePlot::paintEvent(QPaintEvent*) {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.fillRect(rect(), QColor(24, 26, 30));
    if (!curve_) {
        painter.setPen(QColor(235, 110, 100));
        painter.drawText(rect().adjusted(Margin, Margin, -Margin, -Margin), Qt::AlignLeft | Qt::AlignTop | Qt::TextWordWrap, message_);
        return;
    }
    const QFont small = smallFont(font());
    const QFontMetrics smallMetrics(small);
    const std::vector<double> ticks = yTicks();
    int tickWidth = 0;
    for (const double y : ticks) {
        tickWidth = std::max(tickWidth, smallMetrics.horizontalAdvance(tickLabel(y, yStep_)));
    }
    const int line = smallMetrics.height();
    const int top = messageHeight(width());
    const int left = tickWidth + 2 * Margin;
    const QRectF area(left, top, std::max(10, width() - left - 2 * Margin),
                      std::max(10, height() - top - 2 * line - Margin));
    const auto toX = [&](double x) { return area.left() + x * area.width(); };
    const auto toY = [&](double y) {
        return area.bottom() - (y - yMin_) / (yMax_ - yMin_) * area.height();
    };

    // Formula on top.
    painter.setPen(QColor(205, 210, 216));
    painter.drawText(QRect(Margin, Margin, width() - 2 * Margin, top), Qt::AlignLeft | Qt::AlignTop | Qt::TextWordWrap,
                     message_);

    // The band a mask uses (0..1).
    painter.fillRect(QRectF(QPointF(area.left(), toY(1.0)), QPointF(area.right(), toY(0.0))),
                     QColor(110, 214, 160, 22));

    painter.setFont(small);
    // y grid and ticks.
    for (const double y : ticks) {
        const double py = toY(y);
        painter.setPen(QPen(y == 0.0 || y == 1.0 ? QColor(95, 102, 112) : QColor(48, 52, 58), 1));
        painter.drawLine(QPointF(area.left(), py), QPointF(area.right(), py));
        painter.setPen(QColor(150, 156, 164));
        painter.drawText(QRectF(0, py - line / 2.0, left - Margin, line), Qt::AlignRight | Qt::AlignVCenter,
                         tickLabel(y, yStep_));
    }
    // x grid: 0, 0.25 … 1.
    for (int i = 0; i <= 4; ++i) {
        const double x = i / 4.0;
        const double px = toX(x);
        painter.setPen(QPen(i == 0 || i == 4 ? QColor(95, 102, 112) : QColor(48, 52, 58), 1));
        painter.drawLine(QPointF(px, area.top()), QPointF(px, area.bottom()));
        painter.setPen(QColor(150, 156, 164));
        painter.drawText(QRectF(px - 2 * line, area.bottom() + 2, 4 * line, line), Qt::AlignCenter,
                         QString::number(x, 'f', 2));
    }
    painter.drawText(QRectF(0, area.bottom() + line + 2, width(), line), Qt::AlignCenter, axisText());

    QPainterPath path;
    for (int i = 0; i <= Samples; ++i) {
        const double x = static_cast<double>(i) / Samples;
        const double y = std::clamp(static_cast<double>((*curve_)(static_cast<float>(x))), yMin_, yMax_);
        const QPointF point(toX(x), toY(y));
        if (i == 0) {
            path.moveTo(point);
        } else {
            path.lineTo(point);
        }
    }
    painter.setClipRect(area.adjusted(-1, -1, 1, 1));
    painter.setPen(QPen(QColor(110, 214, 160), 2));
    painter.drawPath(path);
}
