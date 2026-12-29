#include "TextSetting.h"

#include <QFont>
#include <QFontDatabase>
#include <QFontMetricsF>
#include <QGlyphRun>
#include <QTextLayout>

#include <algorithm>

namespace {

// Set large, so positions are exact; everything is divided by it.
constexpr double SetSize = 1000.0;

struct Metrics {
    double ascent = 0.0;
    double descent = 0.0;
    double spacing = 0.0;
};
Metrics metricsOf(const QFont& font, double lineSpacing) {
    const QFontMetricsF metrics(font);
    return {metrics.ascent() / SetSize, metrics.descent() / SetSize, metrics.lineSpacing() / SetSize * lineSpacing};
}

// What stands in a line side by side.
struct Part {
    QString text;
    int alignment = 1;
    double x = 0.0;
    bool aside = false;
};
struct Line {
    std::vector<Part> parts;
    double size = 1.0;
    double picture = 0.0; // its height, instead of parts
};

Line lineOf(const QString& text, const TextStyle& style) {
    if (style.columns < 0.0F) {
        return {{{text, style.alignment}}};
    }
    const QString content = text.trimmed();
    if (content == QLatin1String("[logo]")) {
        return {{}, 1.0, style.picture};
    }
    if (content.startsWith(QLatin1Char('#'))) {
        return {{{content.mid(1).trimmed(), style.alignment}}, style.heading};
    }
    const qsizetype tab = text.indexOf(QLatin1Char('\t'));
    const qsizetype gap = tab >= 0 ? tab : text.indexOf(QLatin1Char('|'));
    if (gap < 0) {
        return {{{content, style.alignment}}};
    }
    const double half = 0.5 * style.columns;
    return {{{text.left(gap).trimmed(), 2, -half, true}, {text.mid(gap + 1).trimmed(), 0, half}}};
}

} // namespace

TextSetting TextSetting::of(const TextStyle& style) {
    TextSetting setting;
    QFont font(style.family.isEmpty() ? QFontDatabase::systemFont(QFontDatabase::GeneralFont).family() : style.family);
    font.setPixelSize(static_cast<int>(SetSize));
    font.setBold(style.bold);
    font.setItalic(style.italic);
    font.setHintingPreference(QFont::PreferNoHinting);
    if (style.tracking != 0.0F) {
        font.setLetterSpacing(QFont::AbsoluteSpacing, style.tracking * SetSize);
    }
    if (style.wordSpacing != 0.0F) {
        font.setWordSpacing(style.wordSpacing * SetSize);
    }
    QFont headingFont = font;
    headingFont.setBold(true);
    const Metrics plain = metricsOf(font, style.lineSpacing);
    const Metrics large = metricsOf(headingFont, style.lineSpacing);

    std::vector<Glyph>& glyphs = setting.glyphs;
    double end = 0.0; // of the descent of the line before
    bool first = true;
    for (const QString& text : style.text.split(QLatin1Char('\n'))) {
        const Line line = lineOf(text, style);
        const Metrics& metrics = line.size != 1.0 ? large : plain;
        const double room = first ? 0.0 : (metrics.spacing - metrics.ascent - metrics.descent) * line.size;
        first = false;
        if (line.picture > 0.0) {
            setting.pictures.push_back(end + room + 0.5 * line.picture);
            end += room + line.picture;
            ++setting.lines;
            continue;
        }
        const double base = end + room + metrics.ascent * line.size;
        end = base + metrics.descent * line.size;
        for (const Part& part : line.parts) {
            QTextLayout setter(part.text, line.size != 1.0 ? headingFont : font);
            setter.beginLayout();
            QTextLine set = setter.createLine();
            if (set.isValid()) {
                set.setLineWidth(1e7);
            }
            setter.endLayout();
            if (!set.isValid()) {
                continue;
            }
            // The last letter is not followed by room.
            const double width = (set.naturalTextWidth() / SetSize - style.tracking) * line.size;
            const double left = part.x - (part.alignment == 0 ? 0.0 : part.alignment == 1 ? width / 2.0 : width);
            const std::size_t begin = glyphs.size();
            for (const QGlyphRun& run : setter.glyphRuns()) {
                const QList<quint32> indexes = run.glyphIndexes();
                const QList<QPointF> positions = run.positions();
                for (qsizetype i = 0; i < indexes.size(); ++i) {
                    glyphs.push_back({run.rawFont(), indexes[i],
                                      QPointF(left + (positions[i].x() - set.x()) / SetSize * line.size,
                                              base + (positions[i].y() - set.ascent()) / SetSize * line.size),
                                      setting.lines, static_cast<float>(line.size), part.aside});
                }
            }
            std::stable_sort(glyphs.begin() + static_cast<std::ptrdiff_t>(begin), glyphs.end(),
                             [](const Glyph& a, const Glyph& b) { return a.position.x() < b.position.x(); });
        }
        ++setting.lines;
    }
    // The block, from its first ascent to its last descent, about y = 0.
    setting.height = end;
    for (Glyph& glyph : glyphs) {
        glyph.position.ry() -= 0.5 * end;
    }
    for (double& picture : setting.pictures) {
        picture -= 0.5 * end;
    }
    return setting;
}
