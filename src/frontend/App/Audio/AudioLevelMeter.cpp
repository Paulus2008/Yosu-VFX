#include "AudioLevelMeter.h"

#include "MeterScale.h"

#include <QPainter>

#include <algorithm>

namespace {

using namespace MeterScale;

constexpr float CeilingDb = 6.0F;
constexpr int HoldTicks = 30;

float position(float db) {
    return (std::clamp(db, FloorDb, CeilingDb) - FloorDb) / (CeilingDb - FloorDb);
}

} // namespace

AudioLevelMeter::AudioLevelMeter(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("audioLevelMeter"));
    setMinimumWidth(sizeHint().width());
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Expanding);
}

QSize AudioLevelMeter::sizeHint() const {
    // Two wide bars, or narrower ones for a surround bus.
    const int count = static_cast<int>(channels_.size());
    return {count <= 2 ? 22 : 2 + count * 7, 140};
}

void AudioLevelMeter::setPeaks(const float* peaks, int channels) {
    bool changed = static_cast<int>(channels_.size()) != channels;
    if (changed) {
        channels_.assign(static_cast<std::size_t>(channels), Channel());
        setMinimumWidth(sizeHint().width());
        updateGeometry();
    }
    for (Channel& channel : channels_) {
        const float db = AudioMix::gainToDecibels(peaks[&channel - channels_.data()]);
        const float shown = next(channel.shownDb, peaks[&channel - channels_.data()]);
        if (db >= channel.holdDb) {
            channel.holdDb = db;
            channel.holdTicks = HoldTicks;
        } else if (channel.holdTicks > 0) {
            --channel.holdTicks;
        } else {
            channel.holdDb = std::max(FloorDb, channel.holdDb - FallDb);
        }
        changed = changed || shown != channel.shownDb || channel.holdTicks > 0;
        channel.shownDb = shown;
    }
    if (changed) {
        update();
    }
}

void AudioLevelMeter::paintEvent(QPaintEvent*) {
    QPainter painter(this);
    painter.fillRect(rect(), QColor(0x1b, 0x1e, 0x22));
    const int count = static_cast<int>(channels_.size());
    const int barWidth = (width() - 1 - count) / count;
    const int h = height() - 2;
    // Red from 0 dB on (clipping in the master).
    QLinearGradient gradient(0, height(), 0, 0);
    gradient.setColorAt(0.0, Good);
    gradient.setColorAt(position(LoudDb), Good);
    gradient.setColorAt(position(HotDb), Loud);
    gradient.setColorAt(position(0.0F), Over);
    gradient.setColorAt(1.0, Over);
    int x = 1;
    for (const Channel& channel : channels_) {
        const int level = static_cast<int>(position(channel.shownDb) * h);
        painter.fillRect(QRect(x, 1 + h - level, barWidth, level), gradient);
        const int hold = static_cast<int>(position(channel.holdDb) * h);
        if (hold > 0) {
            painter.fillRect(QRect(x, 1 + h - hold, barWidth, 2), QColor(0xf0, 0xf0, 0xf0));
        }
        x += barWidth + 1;
    }
    // 0 dB mark.
    const int zero = 1 + h - static_cast<int>(position(0.0F) * h);
    painter.fillRect(QRect(0, zero, width(), 1), QColor(0xff, 0xff, 0xff, 90));
}
