#include "TimeText.h"

#include <QObject>
#include <QStringList>

#include <algorithm>

namespace {

// Frame numbers left out per minute (not in every tenth), 0 = non-drop.
std::int64_t droppedPerMinute(const FrameRate& rate) noexcept {
    const bool ntsc = rate.den == 1001;
    return ntsc && rate.num == 30000 ? 2 : ntsc && rate.num == 60000 ? 4 : 0;
}

// Frame of a timecode. A number that does not exist means the next one.
std::int64_t frameOfFields(std::int64_t seconds, std::int64_t frames, const FrameRate& rate, std::int64_t dropped) noexcept {
    const std::int64_t fps = rate.nominalFramesPerSecond();
    seconds += frames / fps;
    frames %= fps;
    const std::int64_t minutes = seconds / 60;
    if (minutes % 10 != 0 && seconds % 60 == 0) {
        frames = std::max(frames, dropped);
    }
    return seconds * fps + frames - dropped * (minutes - minutes / 10);
}

QString textOf(std::int64_t frame, const FrameRate& rate, std::int64_t dropped);
std::optional<TimecodeInput> read(const QString& text, const FrameRate& rate, std::int64_t dropped);

} // namespace

QString frameRateLabel(const FrameRate& rate) {
    if (rate.den == 1) {
        return QObject::tr("%1 fps").arg(rate.num);
    }
    return QObject::tr("%1 fps").arg(rate.framesPerSecond(), 0, 'f', 3);
}

QString frameRateConversionLabel(FrameRateConversion conversion) {
    switch (conversion) {
    case FrameRateConversion::Nearest:
        return QObject::tr("Nearest frame (repeat/drop, centered)");
    case FrameRateConversion::Blend:
        return QObject::tr("Frame blending");
    case FrameRateConversion::Hold:
        break;
    }
    return QObject::tr("Hold frame (repeat/drop)");
}

QString frameTimecode(std::int64_t frame, const FrameRate& rate) { return textOf(frame, rate, droppedPerMinute(rate)); }

namespace {

QString textOf(std::int64_t frame, const FrameRate& rate, std::int64_t dropped) {
    const std::int64_t fps = rate.nominalFramesPerSecond();
    std::int64_t safeFrame = std::max<std::int64_t>(0, frame);
    if (dropped > 0) {
        // Put the left out numbers back in: ten minutes hold one full
        // minute and nine short ones.
        const std::int64_t shortMinute = fps * 60 - dropped;
        const std::int64_t tenMinutes = shortMinute * 10 + dropped;
        const std::int64_t rest = safeFrame % tenMinutes;
        safeFrame += safeFrame / tenMinutes * 9 * dropped +
                     (rest >= fps * 60 ? (rest - fps * 60) / shortMinute + 1 : 0) * dropped;
    }
    return QStringLiteral("%1:%2:%3%4%5")
        .arg(safeFrame / (fps * 3600), 2, 10, QLatin1Char('0'))
        .arg((safeFrame / (fps * 60)) % 60, 2, 10, QLatin1Char('0'))
        .arg((safeFrame / fps) % 60, 2, 10, QLatin1Char('0'))
        .arg(QLatin1Char(dropped > 0 ? ';' : ':'))
        .arg(safeFrame % fps, 2, 10, QLatin1Char('0'));
}

} // namespace

TimecodeCount TimecodeCount::of(const FrameRate& rate, bool dropFrame, const QString& start) {
    TimecodeCount count{rate, dropFrame && usesDropFrame(rate), 0};
    if (const std::optional<TimecodeInput> input = count.parse(start); input && !input->relative) {
        count.start = input->frames;
    }
    return count;
}

QString TimecodeCount::at(std::int64_t frame) const {
    const std::int64_t dropped = dropFrame ? droppedPerMinute(rate) : 0;
    const std::int64_t day = frameOfFields(24 * 3600, 0, rate, dropped);
    return textOf(((start + frame) % day + day) % day, rate, dropped);
}

std::optional<TimecodeInput> TimecodeCount::parse(const QString& text) const {
    std::optional<TimecodeInput> input = read(text, rate, dropFrame ? droppedPerMinute(rate) : 0);
    if (input && !input->relative && input->frames >= start) {
        input->frames -= start;
    }
    return input;
}

std::int64_t TimecodeCount::frameOfSecond(std::int64_t second) const noexcept {
    return frameOfFields(second, 0, rate, dropFrame ? droppedPerMinute(rate) : 0) - start;
}

std::int64_t TimecodeCount::secondAt(std::int64_t frame) const noexcept {
    // Dropped numbers put the seconds at most a few frames per minute off: near, then on.
    std::int64_t second = (start + frame) / rate.nominalFramesPerSecond();
    while (frameOfSecond(second + 1) <= frame) {
        ++second;
    }
    return second;
}

bool usesDropFrame(const FrameRate& rate) noexcept {
    return droppedPerMinute(rate) > 0;
}

QString frameDeltaTimecode(std::int64_t frames, const FrameRate& rate) {
    return QLatin1Char(frames < 0 ? '-' : '+') + frameTimecode(frames < 0 ? -frames : frames, rate);
}

std::optional<TimecodeInput> parseTimecode(const QString& text, const FrameRate& rate) {
    return read(text, rate, droppedPerMinute(rate));
}

namespace {

std::optional<TimecodeInput> read(const QString& text, const FrameRate& rate, std::int64_t dropped) {
    QString digits = text.trimmed();
    TimecodeInput input;
    bool negative = false;
    if (digits.startsWith(QLatin1Char('+')) || digits.startsWith(QLatin1Char('-'))) {
        input.relative = true;
        negative = digits.front() == QLatin1Char('-');
        digits.remove(0, 1);
    }
    for (const char separator : {';', '.', ','}) {
        digits.replace(QLatin1Char(separator), QLatin1Char(':'));
    }
    const bool separated = digits.contains(QLatin1Char(':'));
    if (digits.isEmpty() || (!separated && digits.size() > 8)) {
        return std::nullopt;
    }
    std::int64_t fields[4] = {}; // frames, seconds, minutes, hours
    if (input.relative && !separated) {
        bool valid = false;
        fields[0] = digits.toInt(&valid);
        if (!valid) {
            return std::nullopt;
        }
    } else {
        if (!separated) {
            digits = digits.rightJustified(8, QLatin1Char('0'));
            digits = QStringList{digits.mid(0, 2), digits.mid(2, 2), digits.mid(4, 2), digits.mid(6, 2)}.join(QLatin1Char(':'));
        }
        const QStringList parts = digits.split(QLatin1Char(':'));
        if (parts.size() > 4) {
            return std::nullopt;
        }
        for (qsizetype index = 0; index < parts.size(); ++index) {
            const QString& part = parts.at(parts.size() - 1 - index);
            bool valid = part.isEmpty(); // "1:" = one second
            const int value = valid ? 0 : part.toInt(&valid);
            if (!valid || value < 0 || value > 99) {
                return std::nullopt;
            }
            fields[index] = value;
        }
    }
    const std::int64_t seconds = (fields[3] * 60 + fields[2]) * 60 + fields[1];
    input.frames = input.relative && !separated ? fields[0] : frameOfFields(seconds, fields[0], rate, dropped);
    if (negative) {
        input.frames = -input.frames;
    }
    return input;
}

} // namespace
