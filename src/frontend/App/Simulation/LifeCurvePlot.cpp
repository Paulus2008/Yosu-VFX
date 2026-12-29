#include "LifeCurvePlot.h"

#include "App/Theme/UiMetrics.h"

#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>

#include <algorithm>
#include <cmath>

namespace {

constexpr double PlotLines = 7.0; // height in line heights
constexpr double BarLines = 2.2;
constexpr float Apart = 0.002F; // of two keys: they never pass each other
const QColor Ground(24, 26, 30);
const QColor Grid(48, 52, 58);
const QColor Axis(95, 102, 112);
const QColor Words(150, 156, 164);
const QColor Accent(110, 214, 160);
const QColor Chosen(255, 214, 120);

QColor shown(const std::array<float, 3>& linear) { // sRGB, what is brighter than white clips
    const auto encoded = [](float v) {
        const float c = std::clamp(v, 0.0F, 1.0F);
        return c <= 0.0031308F ? c * 12.92F : 1.055F * std::pow(c, 1.0F / 2.4F) - 0.055F;
    };
    return QColor::fromRgbF(encoded(linear[0]), encoded(linear[1]), encoded(linear[2]));
}

// Between its neighbours.
template <typename Entry>
float placeFor(const std::vector<Entry>& entries, std::size_t i, float at) {
    const float low = i > 0 ? entries[i - 1].at + Apart : 0.0F;
    const float high = i + 1 < entries.size() ? entries[i + 1].at - Apart : 1.0F;
    return high > low ? std::clamp(at, low, high) : entries[i].at;
}

double reachOf(const QWidget& widget) { return UiMetrics::scaled(widget.font(), 0.5); }

} // namespace

LifeCurvePlot::LifeCurvePlot(LifeCurves& curves, LifeEdit edited, QWidget* parent) : QWidget(parent), curves_(curves), edited_(std::move(edited)) {
    setObjectName(QStringLiteral("lifeCurvePlot"));
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setToolTip(tr("Across: the life of a particle, birth to death. Click adds a key, drag moves it, right click removes it."));
}

QSize LifeCurvePlot::minimumSizeHint() const { return {UiMetrics::scaled(font(), 10.0), UiMetrics::scaled(font(), PlotLines)}; }
QSize LifeCurvePlot::sizeHint() const { return minimumSizeHint(); }

QRectF LifeCurvePlot::area() const {
    const int line = UiMetrics::lineHeight(font());
    const int left = UiMetrics::textWidth(font(), QStringLiteral("-100.0")) + line / 2;
    return QRectF(left, line * 0.6, std::max(width() - left - line * 0.6, 10.0), std::max(height() - line * 2.0, 10.0));
}
QPointF LifeCurvePlot::pointOf(float at, float value) const {
    const QRectF a = area();
    return {a.left() + static_cast<double>(at) * a.width(), a.bottom() - static_cast<double>((value - low_) / (high_ - low_)) * a.height()};
}
int LifeCurvePlot::keyAt(const QPointF& point) const {
    const auto& keys = curves_.tracks[track_];
    int best = -1;
    double nearest = reachOf(*this);
    for (std::size_t i = 0; i < keys.size(); ++i) {
        const QPointF d = pointOf(keys[i].at, keys[i].value) - point;
        if (const double distance = std::hypot(d.x(), d.y()); distance <= nearest) {
            nearest = distance;
            best = static_cast<int>(i);
        }
    }
    return best;
}

void LifeCurvePlot::fitRange() {
    low_ = 0.0F;
    high_ = 1.0F;
    for (const LifeCurves::Key& key : curves_.tracks[track_]) {
        low_ = std::min(low_, key.value);
        high_ = std::max(high_, key.value);
    }
    high_ += (high_ - low_) * 0.15F; // room to pull a key up
    low_ = low_ < 0.0F ? low_ - (high_ - low_) * 0.15F : 0.0F;
}

void LifeCurvePlot::show(LifeCurves::Track track, int selected) {
    track_ = track;
    selected_ = selected;
    if (!dragging_) {
        fitRange();
    }
    update();
}

void LifeCurvePlot::paintEvent(QPaintEvent*) {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.fillRect(rect(), Ground);
    const QRectF a = area();
    const int line = UiMetrics::lineHeight(font());
    for (int i = 0; i <= 4; ++i) {
        const double x = a.left() + a.width() * i / 4.0;
        painter.setPen(QPen(i == 0 || i == 4 ? Axis : Grid, 1));
        painter.drawLine(QPointF(x, a.top()), QPointF(x, a.bottom()));
    }
    for (const float value : {low_, high_, 1.0F, 0.0F}) {
        const double y = pointOf(0.0F, value).y();
        painter.setPen(QPen(value == 1.0F ? Axis : Grid, 1));
        painter.drawLine(QPointF(a.left(), y), QPointF(a.right(), y));
        const bool crowded = (value == low_ || value == high_) &&
                             (std::abs(y - pointOf(0.0F, 1.0F).y()) < line || (value != 0.0F && std::abs(y - pointOf(0.0F, 0.0F).y()) < line));
        if (!crowded) {
            painter.setPen(Words);
            painter.drawText(QRectF(0, y - line / 2.0, a.left() - line * 0.25, line), Qt::AlignRight | Qt::AlignVCenter, QString::number(value, 'g', 3));
        }
    }
    painter.setPen(Words);
    painter.drawText(QRectF(a.left(), a.bottom() + 1, a.width() / 2, line), Qt::AlignLeft | Qt::AlignVCenter, tr("Birth"));
    painter.drawText(QRectF(a.center().x(), a.bottom() + 1, a.width() / 2, line), Qt::AlignRight | Qt::AlignVCenter, tr("Death"));

    QPainterPath path;
    const int samples = std::max(static_cast<int>(a.width() / 2), 16);
    for (int i = 0; i <= samples; ++i) {
        const float at = static_cast<float>(i) / static_cast<float>(samples);
        const QPointF point = pointOf(at, std::clamp(curves_.valueAt(track_, at), low_, high_));
        i == 0 ? path.moveTo(point) : path.lineTo(point);
    }
    painter.setPen(QPen(Accent, 2));
    painter.drawPath(path);
    const auto& keys = curves_.tracks[track_];
    painter.setPen(QPen(Ground, 1));
    for (std::size_t i = 0; i < keys.size(); ++i) {
        painter.setBrush(static_cast<int>(i) == selected_ ? Chosen : Accent);
        painter.drawEllipse(pointOf(keys[i].at, std::clamp(keys[i].value, low_, high_)), line * 0.28, line * 0.28);
    }
}

void LifeCurvePlot::mousePressEvent(QMouseEvent* event) {
    auto& keys = curves_.tracks[track_];
    int key = keyAt(event->position());
    if (event->button() == Qt::RightButton && key >= 0) {
        keys.erase(keys.begin() + key);
        edited_(-1, true);
        return;
    }
    if (event->button() != Qt::LeftButton) {
        return;
    }
    if (key < 0) { // on the curve where it was clicked: what it does until dragged is nothing
        const QRectF a = area();
        const auto at = static_cast<float>(std::clamp((event->position().x() - a.left()) / a.width(), 0.0, 1.0));
        const auto value = low_ + (high_ - low_) * static_cast<float>(std::clamp((a.bottom() - event->position().y()) / a.height(), 0.0, 1.0));
        key = static_cast<int>(curves_.setKey(track_, at, value));
        if (key >= static_cast<int>(keys.size())) {
            return; // full
        }
    }
    dragging_ = true;
    edited_(key, false);
}

void LifeCurvePlot::mouseMoveEvent(QMouseEvent* event) {
    auto& keys = curves_.tracks[track_];
    if (!dragging_ || selected_ < 0 || selected_ >= static_cast<int>(keys.size())) {
        return;
    }
    const QRectF a = area();
    const auto i = static_cast<std::size_t>(selected_);
    keys[i].at = placeFor(keys, i, static_cast<float>((event->position().x() - a.left()) / a.width()));
    keys[i].value = std::clamp(low_ + (high_ - low_) * static_cast<float>((a.bottom() - event->position().y()) / a.height()), low_, high_);
    edited_(selected_, false);
}

void LifeCurvePlot::mouseReleaseEvent(QMouseEvent*) {
    if (dragging_) {
        dragging_ = false;
        edited_(selected_, true);
    }
}

LifeRampBar::LifeRampBar(LifeCurves& curves, LifeEdit edited, QWidget* parent) : QWidget(parent), curves_(curves), edited_(std::move(edited)) {
    setObjectName(QStringLiteral("lifeRampBar"));
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setToolTip(tr("The color over the life, birth to death, used while Color is Ramp. Click adds a stop, drag moves it, right click removes it."));
}
QSize LifeRampBar::minimumSizeHint() const { return {UiMetrics::scaled(font(), 10.0), UiMetrics::scaled(font(), BarLines)}; }
QSize LifeRampBar::sizeHint() const { return minimumSizeHint(); }
QRectF LifeRampBar::area() const {
    const double line = UiMetrics::lineHeight(font());
    return QRectF(line * 0.5, 0.0, std::max(width() - line, 10.0), height() - line * 0.8);
}
int LifeRampBar::stopAt(const QPointF& point) const {
    int best = -1;
    double nearest = reachOf(*this);
    for (std::size_t i = 0; i < curves_.ramp.size(); ++i) {
        if (const double distance = std::abs(area().left() + static_cast<double>(curves_.ramp[i].at) * area().width() - point.x()); distance <= nearest) {
            nearest = distance;
            best = static_cast<int>(i);
        }
    }
    return best;
}
void LifeRampBar::show(int selected) {
    selected_ = selected;
    update();
}

void LifeRampBar::paintEvent(QPaintEvent*) {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const QRectF a = area();
    for (int x = static_cast<int>(a.left()); x < static_cast<int>(a.right()); ++x) {
        painter.fillRect(QRectF(x, a.top(), 1.0, a.height()), shown(curves_.colorAt(static_cast<float>((x + 0.5 - a.left()) / a.width()))));
    }
    const double half = UiMetrics::lineHeight(font()) * 0.3;
    for (std::size_t i = 0; i < curves_.ramp.size(); ++i) {
        const double x = a.left() + static_cast<double>(curves_.ramp[i].at) * a.width();
        QPainterPath marker(QPointF(x, a.bottom()));
        marker.lineTo(x + half, height() - 1.0);
        marker.lineTo(x - half, height() - 1.0);
        marker.closeSubpath();
        painter.fillPath(marker, static_cast<int>(i) == selected_ ? Chosen : Words);
    }
}

void LifeRampBar::mousePressEvent(QMouseEvent* event) {
    auto& ramp = curves_.ramp;
    int stop = stopAt(event->position());
    if (event->button() == Qt::RightButton && stop >= 0) {
        ramp.erase(ramp.begin() + stop);
        edited_(-1, true);
        return;
    }
    if (event->button() != Qt::LeftButton) {
        return;
    }
    if (stop < 0) {
        if (ramp.size() >= LifeCurves::MostKeys) {
            return;
        }
        const auto at = static_cast<float>(std::clamp((event->position().x() - area().left()) / area().width(), 0.0, 1.0));
        const LifeCurves::Stop made{at, curves_.colorAt(at)};
        const auto place = std::upper_bound(ramp.begin(), ramp.end(), at, [](float t, const LifeCurves::Stop& s) { return t < s.at; });
        stop = static_cast<int>(ramp.insert(place, made) - ramp.begin());
    }
    dragging_ = true;
    edited_(stop, false);
}

void LifeRampBar::mouseMoveEvent(QMouseEvent* event) {
    if (dragging_ && selected_ >= 0 && selected_ < static_cast<int>(curves_.ramp.size())) {
        const auto i = static_cast<std::size_t>(selected_);
        curves_.ramp[i].at = placeFor(curves_.ramp, i, static_cast<float>((event->position().x() - area().left()) / area().width()));
        edited_(selected_, false);
    }
}

void LifeRampBar::mouseReleaseEvent(QMouseEvent*) {
    if (dragging_) {
        dragging_ = false;
        edited_(selected_, true);
    }
}
