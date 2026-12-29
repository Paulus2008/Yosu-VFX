#include "TrackHeaders.h"

#include <QPainter>
#include <QString>

#include <algorithm>
#include <cmath>

namespace {

constexpr int TwoLines = 44; // from this height on the name has a line of its own
constexpr int ButtonHeight = 18;
constexpr int ButtonGap = 3;
constexpr int ContentLeft = TrackHeaders::PatchWidth + 6;
constexpr int ArrowWidth = 13;
constexpr int MeterWidth = 26;

int buttonHeight(int height) { return std::min(ButtonHeight, height - 6); }

constexpr int Buttons = 4;

// Low rows: at the right end, narrower.
QRect button(int place, int height) {
    const int h = buttonHeight(height);
    if (height >= TwoLines) {
        return {ContentLeft + place * (23 + ButtonGap), std::max(23, height / 2 - 1), 23, h};
    }
    constexpr int Narrow = 15;
    return {TrackHeaders::Width - (Buttons - place) * (Narrow + 1), (height - h) / 2, Narrow, h};
}

// -60 .. 0 dBFS as 0 .. 1.
float meterShare(float level) {
    return level > 0.001F ? std::clamp(20.0F * std::log10(level) / 60.0F + 1.0F, 0.0F, 1.0F) : 0.0F;
}

void paintMeter(QPainter& painter, const QRect& area, float level) {
    painter.fillRect(area, QColor(24, 26, 30));
    const int length = static_cast<int>(static_cast<float>(area.width()) * meterShare(level));
    painter.fillRect(QRect(area.left(), area.top(), length, area.height()),
                     level >= 1.0F ? QColor(232, 96, 88) : QColor(110, 200, 120));
}

void paintButton(QPainter& painter, const QRect& area, bool on, const QColor& colour) {
    painter.fillRect(area, on ? colour : QColor(56, 59, 65));
    painter.setPen(on ? QColor(24, 26, 30) : QColor(150, 156, 165));
}

// An eye; struck through when the picture is off.
void paintEye(QPainter& painter, const QRect& area, bool off) {
    const QPoint centre = area.center();
    painter.drawEllipse(centre, 7, 4);
    painter.fillRect(QRect(centre.x() - 1, centre.y() - 1, 3, 3), painter.pen().color());
    if (off) {
        painter.drawLine(centre + QPoint(-7, 5), centre + QPoint(7, -5));
    }
}

// The open lock's shackle is turned away.
void paintLock(QPainter& painter, const QRect& area, bool locked) {
    const QPoint centre = area.center();
    const QColor colour = painter.pen().color();
    painter.setPen(QPen(colour, 2));
    painter.drawArc(QRect(centre.x() - (locked ? 3 : 0), centre.y() - 7, 7, 10), 0, 180 * 16);
    painter.fillRect(QRect(centre.x() - 5, centre.y() - 1, 11, 7), colour);
}

} // namespace

QRect TrackHeaders::rectOf(Part part, int height) noexcept {
    const bool high = height >= TwoLines;
    const int line = high ? button(0, height).top() - 3 : height;
    switch (part) {
    case Part::Expand: return {ContentLeft - 2, high ? 2 : 0, ArrowWidth, line};
    case Part::Name: {
        const int left = ContentLeft + ArrowWidth;
        return {left, high ? 2 : 0, (high ? Width : button(0, height).left() - 2) - left, line};
    }
    case Part::Patch: {
        const int h = std::min(20, height - 4);
        return {2, (height - h) / 2, PatchWidth - 3, h};
    }
    case Part::Mute: return button(0, height);
    case Part::Solo: return button(1, height);
    case Part::Lock: return button(2, height);
    case Part::Arm: return button(3, height);
    }
    return {};
}

TrackHeaders::Part TrackHeaders::partAt(const QPoint& position, int height, bool video) noexcept {
    if (position.x() < PatchWidth) {
        return Part::Patch;
    }
    for (const Part part : {Part::Mute, Part::Solo, Part::Lock}) {
        if (rectOf(part, height).contains(position)) {
            return part;
        }
    }
    for (const Part part : {Part::Expand, Part::Arm}) {
        if (!video && rectOf(part, height).contains(position)) {
            return part;
        }
    }
    return Part::Name;
}

QRect TrackHeaders::channelRectOf(Part part, int height) noexcept {
    const int h = buttonHeight(height);
    const int top = (height - h) / 2;
    const int buttons = Width - MeterWidth - 2 * 20 - 2;
    switch (part) {
    case Part::Mute: return {buttons, top, 18, h};
    case Part::Solo: return {buttons + 20, top, 18, h};
    default: return {ContentLeft, 0, buttons - ContentLeft - 2, height};
    }
}

TrackHeaders::Part TrackHeaders::channelPartAt(const QPoint& position, int height) noexcept {
    for (const Part part : {Part::Mute, Part::Solo}) {
        if (channelRectOf(part, height).contains(position)) {
            return part;
        }
    }
    return Part::Name;
}

void TrackHeaders::paintChannel(QPainter& painter, const QRect& area, const Channel& channel) {
    const auto place = [&area](Part part) { return channelRectOf(part, area.height()).translated(area.topLeft()); };
    painter.fillRect(area, QColor(37, 39, 44));
    painter.fillRect(QRect(area.left(), area.top(), PatchWidth, area.height()), QColor(33, 35, 39));
    painter.setPen(channel.silent ? QColor(112, 117, 126) : QColor(193, 198, 205));
    painter.drawText(place(Part::Name), Qt::AlignVCenter | Qt::AlignRight, channel.label);
    paintButton(painter, place(Part::Mute), channel.muted, QColor(232, 96, 88));
    painter.drawText(place(Part::Mute), Qt::AlignCenter, QStringLiteral("M"));
    paintButton(painter, place(Part::Solo), channel.solo, QColor(240, 200, 90));
    painter.drawText(place(Part::Solo), Qt::AlignCenter, QStringLiteral("S"));
    // -60 .. 0 dBFS from the left to the right.
    paintMeter(painter, QRect(area.right() - MeterWidth + 3, area.top() + area.height() / 2 - 2, MeterWidth - 5, 5), channel.level);
}

void TrackHeaders::paintOutput(QPainter& painter, const QRect& area, const Output& output) {
    painter.fillRect(area, QColor(32, 38, 42));
    painter.fillRect(QRect(area.left(), area.top(), PatchWidth, area.height()), QColor(28, 34, 38));
    painter.setPen(QColor(96, 178, 190));
    painter.drawText(QRect(area.left() + 4, area.top(), 48, area.height()), Qt::AlignVCenter | Qt::AlignRight,
                     QStringLiteral("▸ ") + output.label);
    const QRect meter(area.left() + 58, area.top() + area.height() / 2 - 3, area.width() - 58 - 14, 7);
    paintMeter(painter, meter, output.level);
    if (output.hold > 0.001F) {
        painter.fillRect(QRect(meter.left() + static_cast<int>(static_cast<float>(meter.width() - 2) * meterShare(output.hold)),
                               meter.top(), 2, meter.height()),
                         output.hold > 1.0F ? QColor(232, 96, 88) : QColor(236, 220, 130));
    }
    painter.fillRect(QRect(meter.right() + 4, meter.top(), 7, 7), output.clipped ? QColor(255, 64, 56) : QColor(62, 40, 42));
}

void TrackHeaders::paint(QPainter& painter, const QRect& area, const TimelineTrack& track, const State& state) {
    const bool video = track.type == TimelineTrackType::Video;
    const auto place = [&area](Part part) { return rectOf(part, area.height()).translated(area.topLeft()); };
    painter.fillRect(area, state.highlighted ? QColor(60, 81, 99) : QColor(43, 45, 50));
    painter.fillRect(QRect(area.left(), area.top(), PatchWidth, area.height()), QColor(36, 38, 42));

    if (state.patched || state.patchHover) {
        const QColor colour = video ? QColor(92, 168, 230) : QColor(180, 140, 226);
        if (state.patched) {
            painter.fillRect(place(Part::Patch), colour);
        } else {
            painter.setPen(QPen(colour, 1, Qt::DashLine));
            painter.drawRect(place(Part::Patch).adjusted(0, 0, -1, -1));
        }
        painter.setPen(state.patched ? QColor(20, 22, 26) : colour);
        painter.drawText(place(Part::Patch), Qt::AlignCenter, video ? QStringLiteral("V1") : QStringLiteral("A1"));
    }

    painter.setPen(QColor(193, 198, 205));
    if (state.expandable) {
        painter.drawText(place(Part::Expand), Qt::AlignCenter, state.expanded ? QStringLiteral("▾") : QStringLiteral("▸"));
    }
    const QRect name = place(Part::Name);
    painter.drawText(name, Qt::AlignVCenter | Qt::AlignLeft,
                     painter.fontMetrics().elidedText(QString::fromStdString(track.name), Qt::ElideRight, name.width()));

    paintButton(painter, place(Part::Mute), state.muted, QColor(232, 96, 88));
    if (video) {
        paintEye(painter, place(Part::Mute), state.muted);
    } else {
        painter.drawText(place(Part::Mute), Qt::AlignCenter, QStringLiteral("M"));
    }
    paintButton(painter, place(Part::Solo), state.solo, QColor(240, 200, 90));
    painter.drawText(place(Part::Solo), Qt::AlignCenter, QStringLiteral("S"));
    paintButton(painter, place(Part::Lock), track.locked, QColor(240, 180, 60));
    paintLock(painter, place(Part::Lock), track.locked);
    if (video) {
        return;
    }
    paintButton(painter, place(Part::Arm), state.armed, state.recording ? QColor(255, 48, 48) : QColor(214, 92, 92));
    painter.drawText(place(Part::Arm), Qt::AlignCenter, QStringLiteral("R"));
    for (int channel = 0; state.armed && channel < 2; ++channel) {
        paintMeter(painter, QRect(area.left() + ContentLeft, area.bottom() - 3 + 2 * channel, area.width() - ContentLeft - 4, 1),
                   state.input[static_cast<std::size_t>(channel)]);
    }
}
