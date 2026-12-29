#include "EqCurveView.h"

#include "App/Color/Controls/FineDrag.h"
#include "App/Theme/UiMetrics.h"

#include <QMouseEvent>
#include <QPainter>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>

namespace {

constexpr double LowestHz = 20.0;
constexpr double HighestHz = 22000.0;
constexpr double ShownGainDb = 27.0; // up and down
constexpr double SpectrumTop = 0.0;  // dBFS at the upper edge
constexpr double SpectrumBottom = -96.0;
constexpr double PointSize = 6.0;
constexpr double GrabDistance = 13.0;
constexpr float FallDb = 1.6F; // per picture

const std::array<QColor, EqSettings::Bands> BandColors{QColor(0x8a, 0x93, 0x9e), QColor(0xe0, 0x6a, 0x5a), QColor(0xe0, 0xa8, 0x3c),
                                                       QColor(0x5f, 0xc4, 0x7a), QColor(0x4f, 0xa3, 0xe3), QColor(0xa0, 0x86, 0xe8)};

} // namespace

EqCurveView::EqCurveView(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("eqCurve"));
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    setToolTip(tr("Drag a point: frequency and gain. Wheel: width (Q) or slope of a cut.\n"
                  "Double click: band on or off. Alt + drag: hear only this band."));
}

double EqCurveView::xOf(double hz) const {
    return std::log(hz / LowestHz) / std::log(HighestHz / LowestHz) * width();
}
double EqCurveView::hzAt(double x) const {
    return LowestHz * std::pow(HighestHz / LowestHz, x / std::max(1, width()));
}
double EqCurveView::yOf(double gainDb) const {
    return height() / 2.0 * (1.0 - gainDb / ShownGainDb);
}
double EqCurveView::gainAt(double y) const {
    return (1.0 - 2.0 * y / std::max(1, height())) * ShownGainDb;
}

QPointF EqCurveView::pointOf(int band) const {
    const EqBand& value = settings_.bands[static_cast<std::size_t>(band)];
    return {xOf(static_cast<double>(value.hz)), yOf(EqSettings::isCut(band) ? 0.0 : static_cast<double>(value.gainDb))};
}

int EqCurveView::bandAt(const QPointF& pixel) const {
    int nearest = -1;
    double best = GrabDistance;
    for (int band = 0; band < EqSettings::Bands; ++band) {
        const QPointF way = pointOf(band) - pixel;
        const double distance = std::hypot(way.x(), way.y()) - (band == band_ ? 1.0 : 0.0);
        if (distance < best) {
            best = distance;
            nearest = band;
        }
    }
    return nearest;
}

void EqCurveView::setSettings(const EqSettings& settings) {
    if (!(settings_ == settings) || curve_.isEmpty()) {
        settings_ = settings;
        updateCurve();
    }
}

void EqCurveView::setBand(int band) {
    band_ = band;
    update();
}

void EqCurveView::updateCurve() {
    const EqCurve curve = EqCurve::of(settings_, sampleRate_);
    curve_.clear();
    curve_.reserve(width() / 2 + 2);
    for (int x = 0; x <= width() + 1; x += 2) {
        curve_ << QPointF(x, yOf(std::clamp(curve.gainDb(std::min(hzAt(x), sampleRate_ * 0.499), sampleRate_), -2.0 * ShownGainDb, 2.0 * ShownGainDb)));
    }
    update();
}

void EqCurveView::resizeEvent(QResizeEvent*) {
    spectrum_.assign(static_cast<std::size_t>(std::max(1, width())), static_cast<float>(SpectrumBottom));
    updateCurve();
}

void EqCurveView::addSamples(const float* samples, int frames, int sampleRate) {
    if (sampleRate != sampleRate_) {
        sampleRate_ = sampleRate;
        updateCurve();
    }
    if (frames <= 0 && !sounding_) {
        return;
    }
    if (frames > 0) {
        analyzer_.add(samples, frames);
    } else {
        // Paused: the last sound fades out of the picture.
        static const std::array<float, SpectrumAnalyzer::Points> silence{};
        analyzer_.add(silence.data(), SpectrumAnalyzer::Points);
    }
    const std::array<float, SpectrumAnalyzer::Bins>& levels = analyzer_.update(FallDb);
    sounding_ = false;
    const double binsPerHz = static_cast<double>(SpectrumAnalyzer::Points) / sampleRate;
    for (std::size_t x = 0; x < spectrum_.size(); ++x) {
        // Between bins in the lows, the loudest of many in the highs.
        const double from = hzAt(static_cast<double>(x)) * binsPerHz;
        const double to = hzAt(static_cast<double>(x) + 1.0) * binsPerHz;
        const auto first = std::min(static_cast<std::size_t>(from), levels.size() - 2);
        const double part = std::min(1.0, from - static_cast<double>(first));
        float level = static_cast<float>(static_cast<double>(levels[first]) * (1.0 - part) + static_cast<double>(levels[first + 1]) * part);
        for (std::size_t bin = first + 1; bin < levels.size() && static_cast<double>(bin) < to; ++bin) {
            level = std::max(level, levels[bin]);
        }
        spectrum_[x] = level;
        sounding_ = sounding_ || static_cast<double>(level) > SpectrumBottom;
    }
    update();
}

void EqCurveView::clearSpectrum() {
    analyzer_.clear();
    std::fill(spectrum_.begin(), spectrum_.end(), static_cast<float>(SpectrumBottom));
    sounding_ = false;
    update();
}

void EqCurveView::changeBand(int band, const EqBand& value) {
    settings_.bands[static_cast<std::size_t>(band)] = value;
    settings_ = settings_.clamped();
    updateCurve();
    if (changedHandler_) {
        changedHandler_(settings_);
    }
}

void EqCurveView::audition(int band) {
    if (auditioned_ != band) {
        auditioned_ = band;
        if (auditionHandler_) {
            auditionHandler_(band);
        }
        update();
    }
}

void EqCurveView::mousePressEvent(QMouseEvent* event) {
    const int band = event->button() == Qt::LeftButton ? bandAt(event->position()) : -1;
    if (band < 0) {
        return;
    }
    dragging_ = true;
    grab_ = pointOf(band) - event->position();
    setBand(band);
    if (bandHandler_) {
        bandHandler_(band);
    }
    audition(event->modifiers().testFlag(Qt::AltModifier) ? band : -1);
}

void EqCurveView::mouseMoveEvent(QMouseEvent* event) {
    if (!dragging_) {
        return;
    }
    audition(event->modifiers().testFlag(Qt::AltModifier) ? band_ : -1);
    const QPointF at = event->position() + grab_;
    EqBand value = settings_.bands[static_cast<std::size_t>(band_)];
    value.on = true;
    value.hz = static_cast<float>(hzAt(at.x()));
    if (!EqSettings::isCut(band_)) {
        value.gainDb = static_cast<float>(gainAt(at.y()));
    }
    changeBand(band_, value);
}

void EqCurveView::mouseReleaseEvent(QMouseEvent*) {
    dragging_ = false;
    audition(-1);
}

void EqCurveView::mouseDoubleClickEvent(QMouseEvent* event) {
    if (const int band = bandAt(event->position()); band >= 0) {
        EqBand value = settings_.bands[static_cast<std::size_t>(band)];
        value.on = !value.on;
        changeBand(band, value);
    }
}

void EqCurveView::wheelEvent(QWheelEvent* event) {
    const int under = bandAt(event->position());
    const int band = under >= 0 ? under : band_;
    const QPoint angle = event->angleDelta();
    const double notches = (angle.y() != 0 ? angle.y() : angle.x()) / 120.0;
    EqBand value = settings_.bands[static_cast<std::size_t>(band)];
    if (EqSettings::isCut(band)) {
        value.slope = notches > 0.0 ? (value.slope == 12 ? 24 : 48) : (value.slope == 48 ? 24 : 12);
    } else {
        value.q *= static_cast<float>(std::pow(1.15, notches * FineDrag::scale(event->modifiers())));
    }
    changeBand(band, value);
    event->accept();
}

void EqCurveView::paintEvent(QPaintEvent*) {
    QPainter painter(this);
    painter.fillRect(rect(), QColor(0x1b, 0x1e, 0x22));
    // The grid: decades with their label, gain every 12 dB.
    painter.setPen(QColor(0x2c, 0x31, 0x38));
    for (const double decade : {10.0, 100.0, 1000.0, 10000.0}) {
        for (int step = 1; step < 10; ++step) {
            const double hz = decade * step;
            if (hz > LowestHz && hz < HighestHz) {
                painter.drawLine(QPointF(xOf(hz), 0.0), QPointF(xOf(hz), height()));
            }
        }
    }
    QFont small = font();
    small.setPointSizeF(small.pointSizeF() * 0.8);
    painter.setFont(small);
    const int line = UiMetrics::lineHeight(small);
    for (const int gain : {-24, -12, 0, 12, 24}) {
        painter.setPen(gain == 0 ? QColor(0x4a, 0x52, 0x5c) : QColor(0x2c, 0x31, 0x38));
        painter.drawLine(QPointF(0.0, yOf(gain)), QPointF(width(), yOf(gain)));
        painter.setPen(QColor(0x7a, 0x84, 0x90));
        painter.drawText(QPointF(3.0, yOf(gain) + line * 0.35), QString::number(gain));
    }
    for (const auto& [hz, label] : {std::pair(100.0, "100"), std::pair(1000.0, "1k"), std::pair(10000.0, "10k")}) {
        painter.drawText(QPointF(xOf(hz) + 3.0, height() - 4.0), QLatin1String(label));
    }
    painter.setRenderHint(QPainter::Antialiasing);

    if (sounding_) {
        QPolygonF area;
        area.reserve(static_cast<qsizetype>(spectrum_.size()) + 2);
        area << QPointF(0.0, height());
        for (std::size_t x = 0; x < spectrum_.size(); ++x) {
            const double level = std::clamp((static_cast<double>(spectrum_[x]) - SpectrumBottom) / (SpectrumTop - SpectrumBottom), 0.0, 1.0);
            area << QPointF(static_cast<double>(x), height() * (1.0 - level));
        }
        area << QPointF(width(), height());
        painter.setPen(QColor(0x5c, 0x8d, 0xb8, 160));
        painter.setBrush(QColor(0x4f, 0x83, 0xae, 70));
        painter.drawPolygon(area);
    }
    if (auditioned_ >= 0) {
        painter.setPen(QPen(BandColors[static_cast<std::size_t>(auditioned_)], 1.0, Qt::DashLine));
        painter.drawLine(QPointF(pointOf(auditioned_).x(), 0.0), QPointF(pointOf(auditioned_).x(), height()));
    }
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(QColor(0xf0, 0xf2, 0xf5), 2.0));
    painter.drawPolyline(curve_);
    for (int band = 0; band < EqSettings::Bands; ++band) {
        const auto index = static_cast<std::size_t>(band);
        const bool on = settings_.bands[index].on;
        QColor color = BandColors[index];
        color.setAlpha(on ? 255 : 90);
        painter.setPen(QPen(band == band_ ? QColor(Qt::white) : color.darker(150), band == band_ ? 2.0 : 1.0));
        painter.setBrush(on ? color : QColor(0x1b, 0x1e, 0x22));
        const QPointF at = pointOf(band);
        painter.drawEllipse(at, PointSize, PointSize);
        painter.setPen(QColor(0xe8, 0xeb, 0xef, on ? 255 : 130));
        const double above = at.y() > height() / 4.0 ? -PointSize - 3.0 : PointSize + line;
        painter.drawText(QPointF(std::clamp(at.x() - 3.0, 2.0, width() - 10.0), at.y() + above), QString::number(band + 1));
    }
}
