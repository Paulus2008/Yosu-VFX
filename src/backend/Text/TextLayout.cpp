#include "TextLayout.h"

#include "GlyphField.h"

#include <QCryptographicHash>
#include <QHash>
#include <QMutex>
#include <QMutexLocker>
#include <QRawFont>
#include <QTransform>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <list>

namespace {

constexpr int AtlasWidth = 1024;
constexpr std::size_t KeptLayouts = 64;
constexpr qsizetype KeptFields = 4096;

std::atomic<int> made{0};

using FieldPtr = std::shared_ptr<const GlyphField>;

// (font, glyph) -> its field. The fonts of a fallback are fonts of their own.
FieldPtr fieldOf(const QRawFont& font, quint32 glyph) {
    static QMutex mutex;
    static QHash<QString, FieldPtr> fields;
    const QString key = QStringLiteral("%1|%2|%3|%4|%5")
                            .arg(font.familyName(), font.styleName())
                            .arg(font.weight())
                            .arg(static_cast<int>(font.style()))
                            .arg(glyph);
    {
        const QMutexLocker lock(&mutex);
        if (const FieldPtr known = fields.value(key)) {
            return known;
        }
    }
    const double scale = font.pixelSize() > 0.0 ? 1.0 / font.pixelSize() : 0.0;
    auto field = std::make_shared<const GlyphField>(
        GlyphField::of(QTransform::fromScale(scale, scale).map(font.pathForGlyph(glyph))));
    ++made;
    const QMutexLocker lock(&mutex);
    if (fields.size() >= KeptFields) {
        fields.clear();
    }
    fields.insert(key, field);
    return field;
}

struct Placed {
    FieldPtr field;
    QPointF position; // em
    int word = 0;
    float size = 1.0F;
    bool aside = false;
};

std::shared_ptr<const TextLayout> set(const TextStyle& style) {
    auto layout = std::make_shared<TextLayout>();
    const TextSetting setting = TextSetting::of(style);
    std::vector<Placed> placed;
    layout->lines.assign(setting.lines, 0);
    layout->height = setting.height;
    layout->pictures = setting.pictures;
    std::size_t line = 0;
    int word = 0;
    bool apart = false; // a space or a line end since the last letter
    for (const TextSetting::Glyph& glyph : setting.glyphs) {
        for (; line < glyph.line; ++line) {
            layout->lines[line + 1] = placed.size();
            apart = true;
        }
        FieldPtr field = fieldOf(glyph.font, glyph.index);
        if (field->size.isEmpty()) {
            apart = true;
            continue;
        }
        word += apart && !placed.empty() ? 1 : 0;
        apart = false;
        placed.push_back({std::move(field), glyph.position, word, glyph.size, glyph.aside});
    }
    for (; line + 1 < setting.lines; ++line) {
        layout->lines[line + 1] = placed.size();
    }
    // The fields in rows, the high ones first, each once.
    std::vector<const GlyphField*> used;
    for (const Placed& each : placed) {
        if (std::find(used.begin(), used.end(), each.field.get()) == used.end()) {
            used.push_back(each.field.get());
        }
    }
    std::stable_sort(used.begin(), used.end(), [](const GlyphField* a, const GlyphField* b) {
        return a->size.height() > b->size.height();
    });
    QHash<const GlyphField*, QPoint> places;
    QPoint pen;
    int row = 0;
    int widest = 1;
    for (const GlyphField* field : used) {
        if (pen.x() > 0 && pen.x() + field->size.width() > AtlasWidth) {
            pen = QPoint(0, pen.y() + row);
            row = 0;
        }
        places.insert(field, pen);
        pen.rx() += field->size.width();
        widest = std::max(widest, pen.x());
        row = std::max(row, field->size.height());
    }
    QImage atlas(widest, std::max(1, pen.y() + row), QImage::Format_RGBA32FPx4);
    // Far outside of everything where nothing is.
    for (int y = 0; y < atlas.height(); ++y) {
        std::fill_n(reinterpret_cast<float*>(atlas.scanLine(y)), static_cast<std::size_t>(atlas.width()) * 4,
                    static_cast<float>(GlyphField::Margin));
    }
    QCryptographicHash hash(QCryptographicHash::Md5);
    for (const GlyphField* field : used) {
        const QPoint at = places.value(field);
        const std::size_t line = static_cast<std::size_t>(field->size.width()) * 4;
        for (int y = 0; y < field->size.height(); ++y) {
            std::memcpy(reinterpret_cast<float*>(atlas.scanLine(at.y() + y)) + at.x() * 4,
                        field->texels.data() + static_cast<std::size_t>(y) * line, line * sizeof(float));
        }
        hash.addData(QByteArrayView(reinterpret_cast<const char*>(field->texels.data()),
                                    static_cast<qsizetype>(field->texels.size() * sizeof(float))));
    }
    layout->atlas = std::make_shared<const QImage>(std::move(atlas));
    layout->name = QStringLiteral("glyphs:") + QString::fromLatin1(hash.result().toHex());
    layout->glyphs.reserve(placed.size());
    for (const Placed& each : placed) {
        const double texel = each.size / static_cast<double>(GlyphField::TexelsPerEm);
        layout->glyphs.push_back({QRectF(each.position + each.field->origin * texel, QSizeF(each.field->size) * texel),
                                  QPointF(places.value(each.field.get())), each.word, each.size, each.aside});
    }
    return layout;
}

} // namespace

std::shared_ptr<const TextLayout> TextLayout::of(const TextStyle& style) {
    struct Entry {
        TextStyle style;
        std::shared_ptr<const TextLayout> layout;
    };
    static QMutex mutex;
    static std::list<Entry> recent; // the last used first
    const auto find = [&style] {
        const auto found = std::find_if(recent.begin(), recent.end(), [&style](const Entry& each) { return each.style == style; });
        if (found != recent.end()) {
            recent.splice(recent.begin(), recent, found);
            return recent.front().layout;
        }
        return std::shared_ptr<const TextLayout>();
    };
    {
        const QMutexLocker lock(&mutex);
        if (auto known = find()) {
            return known;
        }
    }
    std::shared_ptr<const TextLayout> layout = set(style);
    const QMutexLocker lock(&mutex);
    if (auto known = find()) {
        return known; // another thread was faster
    }
    recent.push_front({style, layout});
    if (recent.size() > KeptLayouts) {
        recent.pop_back();
    }
    return layout;
}

int TextLayout::fieldsMade() { return made; }
