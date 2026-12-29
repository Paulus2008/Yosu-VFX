#include "TextProgram.h"

#include "GlyphField.h"

#include "backend/Geometry/Transform2D.h"

#include <algorithm>
#include <cmath>

namespace TextProgram {

namespace {

using Texel = std::array<float, 4>;

constexpr float Outside = 1e6F;

Texel texelAt(const QImage& image, int x, int y) {
    const float* p = reinterpret_cast<const float*>(image.constScanLine(y)) + static_cast<std::ptrdiff_t>(x) * 4;
    return {p[0], p[1], p[2], p[3]};
}

float mixed(float a, float b, float t) { return a + (b - a) * t; }

float median(float a, float b, float c) { return std::max(std::min(a, b), std::min(std::max(a, b), c)); }

// The filling picture, bilinear and premultiplied; nothing beyond its edge.
Texel fillAt(const QImage& picture, float x, float y) {
    const float px = x - 0.5F;
    const float py = y - 0.5F;
    const float left = std::floor(px);
    const float top = std::floor(py);
    Texel sum{};
    for (int j = 0; j < 2; ++j) {
        for (int i = 0; i < 2; ++i) {
            const int tx = static_cast<int>(left) + i;
            const int ty = static_cast<int>(top) + j;
            if (tx < 0 || ty < 0 || tx >= picture.width() || ty >= picture.height()) {
                continue;
            }
            const float weight = (i == 0 ? 1.0F - (px - left) : px - left) * (j == 0 ? 1.0F - (py - top) : py - top);
            const Texel t = texelAt(picture, tx, ty);
            for (std::size_t c = 0; c < 3; ++c) {
                sum[c] += weight * t[c] * t[3];
            }
            sum[3] += weight * t[3];
        }
    }
    return sum;
}

struct Shown {
    QRectF area;
    QPointF atlas;
    double size = 1.0;
    double opacity = 1.0;
};

// How far unit `index` of `count` is, 0..1: they follow one another, `overlap`
// of them under way at a time.
double arrived(const Settings& settings, int index, int count) {
    const double under = std::clamp<double>(settings.overlap, 0.05, std::max(1, count));
    const double reveal = std::clamp<double>(settings.reveal, 0.0, 1.0);
    return std::clamp((reveal * (count - 1 + under) - index) / under, 0.0, 1.0);
}

// The glyphs that show, line after line (`ends`: the first one behind each).
std::vector<Shown> shownOf(const TextLayout& layout, const Settings& settings, std::vector<std::size_t>* ends) {
    const std::vector<TextLayout::Glyph>& glyphs = layout.glyphs;
    const auto typed = static_cast<std::size_t>(
        std::floor(std::clamp(settings.reveal, 0.0F, 1.0F) * static_cast<float>(glyphs.size()) + 1e-3F));
    const int words = glyphs.empty() ? 0 : glyphs.back().word + 1;
    std::vector<Shown> shown;
    shown.reserve(glyphs.size());
    QPointF middle; // of the word at `word`
    int word = -1;
    for (std::size_t line = 0; line < layout.lines.size(); ++line) {
        const std::size_t end = line + 1 < layout.lines.size() ? layout.lines[line + 1] : glyphs.size();
        for (std::size_t i = layout.lines[line]; i < end; ++i) {
            if (glyphs[i].area.bottom() < settings.shownFrom || glyphs[i].area.top() > settings.shownTo) {
                continue;
            }
            Shown glyph{glyphs[i].area, glyphs[i].atlas, glyphs[i].size, glyphs[i].aside ? settings.asideOpacity : 1.0};
            if (settings.style == RevealStyle::Type) {
                if (i >= typed) {
                    break;
                }
            } else if (settings.style == RevealStyle::Pop) {
                if (glyphs[i].word != word) {
                    word = glyphs[i].word;
                    QRectF area = glyphs[i].area;
                    for (std::size_t k = i + 1; k < end && glyphs[k].word == word; ++k) {
                        area = area.united(glyphs[k].area);
                    }
                    middle = area.center();
                }
                const double t = arrived(settings, word, words) - 1.0;
                const double grown = 1.0 + t * t * (2.7 * t + 1.7); // 0, beyond 1, 1
                glyph.size *= grown;
                glyph.opacity *= std::min(1.0, 3.0 * (t + 1.0));
                glyph.area = QRectF(middle + (glyph.area.topLeft() - middle) * grown, glyph.area.size() * grown);
            } else {
                const double t = arrived(settings, static_cast<int>(i), static_cast<int>(glyphs.size()));
                glyph.opacity *= t * t * (3.0 - 2.0 * t);
                if (settings.style == RevealStyle::Rise) {
                    glyph.area.translate(0.0, 0.5 * (1.0 - t) * (1.0 - t) * (1.0 - t));
                }
            }
            if (glyph.opacity > 0.0 && glyph.size > 1e-3) {
                shown.push_back(glyph);
            }
        }
        ends->push_back(shown.size());
    }
    return shown;
}

} // namespace

std::vector<float> build(const TextLayout& layout, const Settings& settings) {
    std::vector<float> p(HeaderFloats, 0.0F);
    const double size = std::max(1e-3F, settings.size);
    const double em = std::max(1e-3, size * settings.scale);
    Transform2D place;
    place.positionX = settings.position.x();
    place.positionY = settings.position.y();
    place.anchorX = settings.anchor.x();
    place.anchorY = settings.anchor.y();
    place.rotation = settings.rotation;
    place.scaleX = place.scaleY = em / size;
    const Matrix2D m = place.toLayerMatrix(); // px of the text at scale 1
    const auto put = [&p](int at, double value) { p[static_cast<std::size_t>(at)] = static_cast<float>(value); };
    put(Filled, settings.filled ? 1.0 : 0.0);
    // Pixel -> before the motion -> em; the third row of the first is 0 0 1.
    const double h = std::max(1.0, settings.pictureHeight);
    const MotionMatrix back = MotionMatrix::translation(settings.motionOffset.x() / h, settings.motionOffset.y() / h) * settings.motion;
    const MotionMatrix unmoved = back.inverse().value_or(MotionMatrix::identity());
    const MotionMatrix toEm = MotionMatrix{{m.a / size, m.b / size, m.tx / size, m.c / size, m.d / size, m.ty / size, 0.0, 0.0, 1.0}} *
                              MotionMatrix::scaling(h, h) * unmoved * MotionMatrix::scaling(1.0 / h, 1.0 / h);
    int entry = Matrix;
    for (const double value : toEm.m) {
        put(entry++, value);
    }
    const auto& e = toEm.m;
    const double determinant = e[0] * (e[4] * e[8] - e[5] * e[7]) - e[1] * (e[3] * e[8] - e[5] * e[6]) + e[2] * (e[3] * e[7] - e[4] * e[6]);
    const double texel = em / GlyphField::TexelsPerEm;
    put(Scale, 1.0 / (GlyphField::TexelsPerEm * std::sqrt(std::max(std::abs(determinant), 1e-18))));
    std::copy(settings.fill.begin(), settings.fill.end(), p.begin() + Fill);
    std::copy(settings.outline.begin(), settings.outline.end(), p.begin() + Outline);
    // As far as the fields know distances, half a pixel for the edge itself.
    const double reach = std::max(0.0, (GlyphField::Margin - 1) * texel - 0.5);
    const double width = std::clamp<double>(settings.outlineWidth * settings.scale, 0.0, reach);
    put(Width, width / texel);
    put(Softness, std::clamp<double>(settings.outlineSoftness * settings.scale, 0.0, 2.0 * (reach - width)) / texel);
    Transform2D fill;
    fill.rotation = settings.uvRotation;
    fill.scaleX = fill.scaleY = std::max(1e-3F, settings.uvScale);
    const Matrix2D uv = fill.toLayerMatrix();
    entry = Uv;
    for (const double value : {uv.a, uv.b, -settings.uvOffset.x(), uv.c, uv.d, -settings.uvOffset.y()}) {
        put(entry++, value);
    }

    std::vector<std::size_t> ends;
    const std::vector<Shown> shown = shownOf(layout, settings, &ends);
    struct Run {
        std::size_t first;
        std::size_t count;
    };
    std::vector<Run> runs;
    std::size_t begin = 0;
    for (const std::size_t end : ends) {
        for (std::size_t first = begin; first < end; first += RunGlyphs) {
            runs.push_back({first, std::min<std::size_t>(RunGlyphs, end - first)});
        }
        begin = end;
    }
    put(Runs, static_cast<double>(runs.size()));
    const std::size_t glyphs = p.size() + runs.size() * RunFloats;
    const auto append = [&p](const QRectF& area) {
        for (const double value : {area.left(), area.top(), area.right(), area.bottom()}) {
            p.push_back(static_cast<float>(value));
        }
    };
    p.reserve(glyphs + shown.size() * GlyphFloats);
    for (const Run& run : runs) {
        QRectF area = shown[run.first].area;
        for (std::size_t i = 1; i < run.count; ++i) {
            area = area.united(shown[run.first + i].area);
        }
        append(area);
        p.push_back(static_cast<float>(glyphs + run.first * GlyphFloats));
        p.push_back(static_cast<float>(run.count));
    }
    for (const Shown& glyph : shown) {
        append(glyph.area);
        for (const double value : {glyph.atlas.x(), glyph.atlas.y(), glyph.size, glyph.opacity}) {
            p.push_back(static_cast<float>(value));
        }
    }
    return p;
}

bool isValid(const std::vector<float>& p) noexcept {
    if (p.size() < HeaderFloats) {
        return false;
    }
    const float runs = p[Runs];
    if (!(runs >= 0.0F) || HeaderFloats + static_cast<double>(runs) * RunFloats > static_cast<double>(p.size())) {
        return false;
    }
    for (std::size_t run = 0; run < static_cast<std::size_t>(runs); ++run) {
        const float* r = p.data() + HeaderFloats + run * RunFloats;
        if (!(r[4] >= HeaderFloats) || !(r[5] >= 0.0F) ||
            static_cast<double>(r[4]) + static_cast<double>(r[5]) * GlyphFloats > static_cast<double>(p.size())) {
            return false;
        }
    }
    return true;
}

std::array<float, 4> shade(const std::vector<float>& p, const QImage& atlas, const QImage& picture, int x, int y) {
    const auto width = static_cast<float>(picture.width());
    const auto height = static_cast<float>(picture.height());
    const float px = static_cast<float>(x) + 0.5F - 0.5F * width;
    const float py = static_cast<float>(y) + 0.5F - 0.5F * height;
    const float z = p[Matrix + 6] * px + p[Matrix + 7] * py + p[Matrix + 8];
    if (!(z > 1e-6F)) {
        return {0.0F, 0.0F, 0.0F, 0.0F}; // behind the camera of a turned surface
    }
    const float ex = (p[Matrix] * px + p[Matrix + 1] * py + p[Matrix + 2]) / z;
    const float ey = (p[Matrix + 3] * px + p[Matrix + 4] * py + p[Matrix + 5]) / z;
    const float scale = p[Scale] * z * std::sqrt(z);
    float sharp = Outside; // of the letters
    float round = Outside; // the true distance
    float opacity = 1.0F;  // of the letter it is measured to
    const int runs = atlas.isNull() ? 0 : static_cast<int>(p[Runs]);
    for (int run = 0; run < runs; ++run) {
        const float* r = p.data() + HeaderFloats + static_cast<std::ptrdiff_t>(run) * RunFloats;
        if (ex < r[0] || ey < r[1] || ex >= r[2] || ey >= r[3]) {
            continue;
        }
        const float* g = p.data() + static_cast<std::ptrdiff_t>(r[4]);
        for (int glyph = 0; glyph < static_cast<int>(r[5]); ++glyph, g += GlyphFloats) {
            if (ex < g[0] || ey < g[1] || ex >= g[2] || ey >= g[3]) {
                continue;
            }
            const float perEm = static_cast<float>(GlyphField::TexelsPerEm) / g[6];
            const float u = (ex - g[0]) * perEm - 0.5F;
            const float v = (ey - g[1]) * perEm - 0.5F;
            const int columns = static_cast<int>((g[2] - g[0]) * perEm + 0.5F);
            const int rows = static_cast<int>((g[3] - g[1]) * perEm + 0.5F);
            const float left = std::floor(u);
            const float top = std::floor(v);
            const auto texel = [&](int dx, int dy) {
                return texelAt(atlas, static_cast<int>(g[4]) + std::clamp(static_cast<int>(left) + dx, 0, columns - 1),
                               static_cast<int>(g[5]) + std::clamp(static_cast<int>(top) + dy, 0, rows - 1));
            };
            const Texel a = texel(0, 0);
            const Texel b = texel(1, 0);
            const Texel c = texel(0, 1);
            const Texel d = texel(1, 1);
            Texel field;
            for (std::size_t i = 0; i < 4; ++i) {
                field[i] = mixed(mixed(a[i], b[i], u - left), mixed(c[i], d[i], u - left), v - top);
            }
            float distance = median(field[0], field[1], field[2]);
            if (distance * field[3] < 0.0F && std::abs(field[3]) > 1.0F) {
                distance = field[3]; // the channels crossed far from any edge
            }
            sharp = std::min(sharp, distance * g[6]);
            if (field[3] * g[6] < round) {
                round = field[3] * g[6];
                opacity = g[7];
            }
        }
    }
    const float inside = std::clamp(0.5F - sharp * scale, 0.0F, 1.0F);
    float fillAlpha = inside * p[Fill + 3];
    Texel fill{p[Fill] * fillAlpha, p[Fill + 1] * fillAlpha, p[Fill + 2] * fillAlpha, fillAlpha};
    if (p[Filled] > 0.5F && fillAlpha > 0.0F) {
        const Texel image = fillAt(picture, p[Uv] * px + p[Uv + 1] * py + (p[Uv + 2] + 0.5F) * width,
                                   p[Uv + 3] * px + p[Uv + 4] * py + (p[Uv + 5] + 0.5F) * height);
        for (std::size_t i = 0; i < 4; ++i) {
            fill[i] *= image[i];
        }
    }
    float outline = 0.0F;
    if (p[Width] > 0.0F && p[Outline + 3] > 0.0F) {
        const float edge = std::max(1.0F, p[Softness] * scale);
        // The letters belong to it, so a clear fill shows the outline alone
        // only where the letters are not.
        outline = std::clamp(0.5F - (round - p[Width]) * scale / edge, 0.0F, 1.0F);
        outline = std::max(outline - inside, 0.0F) * p[Outline + 3];
    }
    const float alpha = fill[3] + outline;
    if (alpha <= 0.0F) {
        return {0.0F, 0.0F, 0.0F, 0.0F};
    }
    return {(fill[0] + p[Outline] * outline) / alpha, (fill[1] + p[Outline + 1] * outline) / alpha,
            (fill[2] + p[Outline + 2] * outline) / alpha, alpha * opacity};
}

void place(std::vector<float>* parameters, const QPointF& shift, const QSize& raster, const QSize& format) {
    std::vector<float>& p = *parameters;
    const auto dx = static_cast<float>(shift.x());
    const auto dy = static_cast<float>(shift.y());
    for (std::size_t row = Matrix; row < Matrix + 9; row += 3) {
        p[row + 2] += p[row] * dx + p[row + 1] * dy;
    }
    p[Uv + 2] = (p[Uv] * dx + p[Uv + 1] * dy + p[Uv + 2] * static_cast<float>(format.width()) - dx) / static_cast<float>(raster.width());
    p[Uv + 5] = (p[Uv + 3] * dx + p[Uv + 4] * dy + p[Uv + 5] * static_cast<float>(format.height()) - dy) / static_cast<float>(raster.height());
}

} // namespace TextProgram
