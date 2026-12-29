#include "CaptionText.h"

#include <QRegularExpression>
#include <QStringDecoder>
#include <QStringList>

#include <algorithm>
#include <cmath>

namespace {

QString decoded(const QByteArray& file) {
    if (const auto encoding = QStringConverter::encodingForData(file)) {
        QStringDecoder decoder(*encoding);
        return decoder.decode(file);
    }
    QStringDecoder utf8(QStringConverter::Utf8);
    const QString text = utf8.decode(file);
    return utf8.hasError() ? QString::fromLatin1(file) : text;
}

// "01:02:03,456", "02:03.456"
std::optional<double> secondsOf(const QString& text) {
    static const QRegularExpression form(QStringLiteral("^(?:(\\d+):)?(\\d{1,2}):(\\d{1,2})[,.](\\d{1,3})$"));
    const QRegularExpressionMatch match = form.match(text);
    if (!match.hasMatch()) {
        return std::nullopt;
    }
    return match.captured(1).toDouble() * 3600.0 + match.captured(2).toDouble() * 60.0 + match.captured(3).toDouble() +
           match.captured(4).leftJustified(3, QLatin1Char('0')).toDouble() / 1000.0;
}

QString plain(QString text) {
    static const QRegularExpression tag(QStringLiteral("<[^>\\n]*>|\\{\\\\[^}]*\\}"));
    text.remove(tag);
    const std::pair<const char*, const char*> entities[] = {{"&lt;", "<"}, {"&gt;", ">"}, {"&nbsp;", " "}, {"&lrm;", ""}, {"&rlm;", ""}, {"&amp;", "&"}};
    for (const auto& [name, character] : entities) {
        text.replace(QLatin1String(name), QLatin1String(character));
    }
    return text.trimmed();
}

QString timeText(double seconds, QLatin1Char separator) {
    const auto ms = std::max<qint64>(0, std::llround(seconds * 1000.0));
    const auto two = [](qint64 value) { return QStringLiteral("%1").arg(value, 2, 10, QLatin1Char('0')); };
    return two(ms / 3600000) + QLatin1Char(':') + two(ms / 60000 % 60) + QLatin1Char(':') + two(ms / 1000 % 60) + separator +
           QStringLiteral("%1").arg(ms % 1000, 3, 10, QLatin1Char('0'));
}

} // namespace

std::optional<TimedTexts> CaptionText::parse(const QByteArray& file) {
    QString text = decoded(file);
    text.replace(QStringLiteral("\r\n"), QStringLiteral("\n")).replace(QLatin1Char('\r'), QLatin1Char('\n'));
    const QStringList lines = text.split(QLatin1Char('\n'));
    const bool vtt = lines.front().startsWith(QLatin1String("WEBVTT"));
    TimedTexts result;
    for (qsizetype i = 0; i < lines.size(); ++i) {
        const qsizetype arrow = lines[i].indexOf(QLatin1String("-->"));
        if (arrow < 0) {
            continue;
        }
        const std::optional<double> start = secondsOf(lines[i].left(arrow).trimmed());
        const std::optional<double> end = secondsOf(lines[i].mid(arrow + 3).trimmed().section(QRegularExpression(QStringLiteral("\\s")), 0, 0));
        QStringList block;
        while (i + 1 < lines.size() && !lines[i + 1].trimmed().isEmpty()) {
            block.append(lines[++i].trimmed());
        }
        const QString words = plain(block.join(QLatin1Char('\n')));
        if (start && end && *end > *start && !words.isEmpty()) {
            result.push_back({*start, *end, words});
        }
    }
    if (result.empty() && !vtt) {
        return std::nullopt;
    }
    std::stable_sort(result.begin(), result.end(), [](const TimedText& a, const TimedText& b) { return a.start < b.start; });
    return result;
}

QByteArray CaptionText::write(const TimedTexts& texts, Form form) {
    const bool vtt = form == Form::WebVtt;
    const QLatin1Char separator(vtt ? '.' : ',');
    QString out = vtt ? QStringLiteral("WEBVTT\n\n") : QString();
    int number = 0;
    for (const TimedText& entry : texts) {
        // An empty line would end the block.
        QStringList lines = entry.text.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
        QString words = lines.join(QLatin1Char('\n'));
        if (vtt) {
            words.replace(QLatin1Char('&'), QLatin1String("&amp;")).replace(QLatin1Char('<'), QLatin1String("&lt;")).replace(QLatin1Char('>'), QLatin1String("&gt;"));
        }
        if (!words.isEmpty()) {
            out += QStringLiteral("%1\n%2 --> %3\n%4\n\n").arg(QString::number(++number), timeText(entry.start, separator), timeText(entry.end, separator), words);
        }
    }
    return out.toUtf8();
}
