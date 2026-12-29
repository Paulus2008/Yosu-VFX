#include "TextFields.h"

#include "backend/Time/TimeText.h"

#include <cmath>

namespace {

const QLatin1String Timecode("{timecode}");
const QLatin1String Number("{number");

QString written(double number, const QString& how) {
    if (!std::isfinite(number)) {
        return {};
    }
    const QChar mark = how.isEmpty() ? QChar() : how.front();
    if (mark.isDigit()) {
        return QString::number(number, 'f', std::min(mark.digitValue(), 6));
    }
    QString digits = QString::number(std::abs(std::round(number)), 'f', 0);
    if (!mark.isNull()) {
        for (qsizetype at = digits.size() - 3; at > 0; at -= 3) {
            digits.insert(at, mark);
        }
    }
    return std::round(number) < 0.0 ? QLatin1Char('-') + digits : digits;
}

} // namespace

QString TextFields::filled(const QString& text, double number, std::int64_t frame, const FrameRate& rate) {
    if (!text.contains(QLatin1Char('{'))) {
        return text;
    }
    QString all = text;
    if (all.contains(Timecode)) {
        all.replace(Timecode, frameTimecode(frame, rate));
    }
    for (qsizetype at = all.indexOf(Number); at >= 0; at = all.indexOf(Number, at)) {
        const qsizetype after = at + Number.size();
        const qsizetype end = all.indexOf(QLatin1Char('}'), after);
        const QString how = end > after + 1 && all[after] == QLatin1Char(':') ? all.mid(after + 1, end - after - 1) : QString();
        if (end < 0 || (end != after && (how.size() != 1 || !QStringLiteral("0123456789,.' ").contains(how.front())))) {
            at = after; // not a field
            continue;
        }
        const QString value = written(number, how);
        all.replace(at, end + 1 - at, value);
        at += value.size();
    }
    return all;
}

bool TextFields::usesTime(const QString& text) { return text.contains(Timecode); }
