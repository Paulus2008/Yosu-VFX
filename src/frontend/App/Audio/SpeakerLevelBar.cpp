#include "SpeakerLevelBar.h"

#include "App/Theme/UiMetrics.h"

#include <QPainter>

#include <algorithm>
#include <cmath>

SpeakerLevelBar::SpeakerLevelBar(QWidget* parent) : QWidget(parent) {
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
}

QSize SpeakerLevelBar::sizeHint() const {
    return {UiMetrics::textWidth(font(), QStringLiteral("-88.8")) * 2, UiMetrics::lineHeight(font())};
}

void SpeakerLevelBar::setPeak(float peak) {
    const float shown = MeterScale::next(shownDb_, peak);
    if (shown != shownDb_) {
        shownDb_ = shown;
        update();
    }
}

void SpeakerLevelBar::setSilent(bool silent) {
    if (silent_ != silent) {
        silent_ = silent;
        update();
    }
}

void SpeakerLevelBar::hideEvent(QHideEvent* event) {
    shownDb_ = MeterScale::FloorDb; // nobody tells a hidden meter how it falls
    QWidget::hideEvent(event);
}

void SpeakerLevelBar::paintEvent(QPaintEvent*) {
    QPainter painter(this);
    painter.fillRect(rect(), QColor(0x1b, 0x1e, 0x22));
    const auto position = [this](float db) {
        return static_cast<int>(std::lround((std::clamp(db, MeterScale::FloorDb, 0.0F) / -MeterScale::FloorDb + 1.0F) *
                                            static_cast<float>(width())));
    };
    const QColor color = silent_                           ? QColor(0x5c, 0x63, 0x6b)
                         : shownDb_ >= MeterScale::HotDb  ? MeterScale::Over
                         : shownDb_ >= MeterScale::LoudDb ? MeterScale::Loud
                                                          : MeterScale::Good;
    painter.fillRect(QRect(0, 0, position(shownDb_), height()), color.darker(150));
    painter.setPen(QColor(0xff, 0xff, 0xff, 60));
    for (const float mark : {-48.0F, -36.0F, -24.0F, -12.0F}) {
        painter.drawLine(position(mark), height() - 3, position(mark), height() - 1);
    }
    painter.setPen(palette().color(QPalette::Text));
    painter.drawText(rect().adjusted(3, 0, -3, 0), Qt::AlignRight | Qt::AlignVCenter,
                     shownDb_ <= MeterScale::FloorDb ? QStringLiteral("-inf")
                                                     : QString::number(static_cast<double>(shownDb_), 'f', 1));
}
