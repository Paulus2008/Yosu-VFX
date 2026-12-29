#include "CaptionPicture.h"

#include "backend/Effects/Templates/GraphWriter.h"
#include "backend/Text/TextLayout.h"

#include <QStringList>

namespace {

constexpr float LineHeight = 1.25F; // em, about what fonts have

} // namespace

QString CaptionPicture::broken(const QString& text, int lineLength) {
    QStringList lines;
    for (const QString& line : text.split(QLatin1Char('\n'))) {
        QString current;
        for (const QString& word : line.split(QLatin1Char(' '), Qt::SkipEmptyParts)) {
            if (!current.isEmpty() && current.size() + 1 + word.size() > lineLength) {
                lines.append(current);
                current.clear();
            }
            current += current.isEmpty() ? word : QLatin1Char(' ') + word;
        }
        lines.append(current);
    }
    return lines.join(QLatin1Char('\n'));
}

EffectStack CaptionPicture::graph(const QString& text, const CaptionStyle& style, const QSize& size, const FrameRate& rate) {
    GraphWriter w(size, rate);
    const QString words = broken(text.trimmed(), style.lineLength);
    const float height = style.size * LineHeight * static_cast<float>(words.count(QLatin1Char('\n')) + 1);
    const float side = 0.5F * w.width() - style.margin;
    const float x = style.alignment == 0 ? -side : style.alignment == 2 ? side : 0.0F;
    const float y = style.place == CaptionStyle::Place::Bottom ? 540.0F - style.margin - 0.5F * height
                    : style.place == CaptionStyle::Place::Top  ? -540.0F + style.margin + 0.5F * height
                                                               : 0.0F;
    const int node = w.words(words, style.size, x, y,
                             {{"bold", style.bold ? 1.0F : 0.0F}, {"italic", style.italic ? 1.0F : 0.0F}, {"alignment", static_cast<float>(style.alignment)},
                              {"outlineWidth", style.outline}, {"shadowOpacity", style.shadow}, {"shadowX", 0.0F}, {"shadowY", 3.0F}, {"shadowBlur", 6.0F}});
    w.font(node, style.font);
    w.colour(node, "fill", style.colour);
    int below = EffectStack::MediaIn;
    if (style.box > 0.0F) {
        TextStyle set;
        set.text = words;
        set.family = style.font;
        set.bold = style.bold;
        set.italic = style.italic;
        set.alignment = style.alignment;
        QRectF area;
        for (const TextLayout::Glyph& glyph : TextLayout::of(set)->glyphs) {
            area = area.united(glyph.area);
        }
        const auto left = static_cast<float>(area.left()) * style.size;
        const auto wide = static_cast<float>(area.width()) * style.size;
        const float room = 0.35F * style.size;
        below = w.over(below, w.solid({0.0F, 0.0F, 0.0F}, style.box), w.rectangle({x + left + 0.5F * wide, y, wide + 2.0F * room, height + room}));
    }
    w.wire(below, node);
    return w.take(node);
}
