#include "TextOutlines.h"

#include "backend/Scene3D/Model/Hash64.h"

#include <QHash>
#include <QMutex>
#include <QMutexLocker>
#include <QPainterPath>
#include <QTransform>

#include <algorithm>
#include <cmath>
#include <list>

namespace {

constexpr std::size_t Kept = 32;

void append(const QPainterPath& glyph, TextShape* shape) {
    const QPainterPath path = QTransform::fromScale(1.0, -1.0).map(glyph); // y up
    std::size_t first = shape->points.size() / 2;
    const auto close = [&] {
        std::vector<float>& p = shape->points;
        std::size_t count = p.size() / 2 - first;
        if (count > 1 && std::abs(p[first * 2] - p[p.size() - 2]) < 1e-6F && std::abs(p[first * 2 + 1] - p[p.size() - 1]) < 1e-6F) {
            p.resize(p.size() - 2);
            --count;
        }
        if (count < 3) {
            p.resize(first * 2);
        } else {
            shape->contourEnds.push_back(static_cast<std::uint32_t>(first + count));
        }
        first = p.size() / 2;
    };
    const auto add = [shape](const QPointF& p) {
        shape->points.push_back(static_cast<float>(p.x()));
        shape->points.push_back(static_cast<float>(p.y()));
    };
    QPointF pen;
    for (int i = 0; i < path.elementCount(); ++i) {
        const QPainterPath::Element element = path.elementAt(i);
        if (element.isCurveTo() && i + 2 < path.elementCount()) {
            const QPointF a = element;
            const QPointF b = path.elementAt(++i);
            const QPointF end = path.elementAt(++i);
            // How far a chord of the n-th part lies off a cubic (its second derivative).
            const QPointF bend1 = pen - 2.0 * a + b;
            const QPointF bend2 = a - 2.0 * b + end;
            const double bend = 6.0 * std::max(std::hypot(bend1.x(), bend1.y()), std::hypot(bend2.x(), bend2.y()));
            const int steps = std::clamp(static_cast<int>(std::ceil(std::sqrt(bend / (8.0 * TextOutlines::Tolerance)))), 1, 64);
            for (int step = 1; step <= steps; ++step) {
                const double t = static_cast<double>(step) / steps;
                const double u = 1.0 - t;
                add(u * u * u * pen + 3.0 * u * u * t * a + 3.0 * u * t * t * b + t * t * t * end);
            }
            pen = end;
            continue;
        }
        if (element.isMoveTo()) {
            close();
        }
        pen = element;
        add(pen);
    }
    close();
}

std::shared_ptr<const TextShape> made(const TextStyle& style) {
    auto shape = std::make_shared<TextShape>();
    const TextSetting setting = TextSetting::of(style);
    QHash<QString, TextShape::Glyph> known;
    float low[2]{1e30F, 1e30F};
    float high[2]{-1e30F, -1e30F};
    for (const TextSetting::Glyph& each : setting.glyphs) {
        const QString key = QStringLiteral("%1|%2|%3|%4").arg(each.font.familyName(), each.font.styleName()).arg(each.font.weight()).arg(each.index);
        auto letter = known.constFind(key);
        if (letter == known.constEnd()) {
            TextShape::Glyph fresh;
            fresh.firstContour = static_cast<std::uint32_t>(shape->contourEnds.size());
            const double scale = 1.0 / each.font.pixelSize();
            append(QTransform::fromScale(scale, scale).map(each.font.pathForGlyph(each.index)), shape.get());
            fresh.contours = static_cast<std::uint32_t>(shape->contourEnds.size()) - fresh.firstContour;
            letter = known.insert(key, fresh);
        }
        if (letter->contours == 0) {
            continue;
        }
        TextShape::Glyph glyph = *letter;
        glyph.x = static_cast<float>(each.position.x());
        glyph.y = static_cast<float>(-each.position.y());
        shape->glyphs.push_back(glyph);
        for (std::size_t p = shape->contourStart(glyph.firstContour); p < shape->contourEnds[glyph.firstContour + glyph.contours - 1]; ++p) {
            for (std::size_t axis = 0; axis < 2; ++axis) {
                const float at = shape->points[p * 2 + axis] + (axis == 0 ? glyph.x : glyph.y);
                low[axis] = std::min(low[axis], at);
                high[axis] = std::max(high[axis], at);
            }
        }
    }
    if (!shape->glyphs.empty()) {
        shape->left = low[0];
        shape->bottom = low[1];
        shape->right = high[0];
        shape->top = high[1];
    }
    Hasher64 hasher;
    hasher.addArray(shape->points);
    hasher.addArray(shape->contourEnds);
    hasher.addArray(shape->glyphs);
    shape->hash = hasher.value();
    return shape;
}

} // namespace

std::shared_ptr<const TextShape> TextOutlines::of(const TextStyle& style) {
    struct Entry {
        TextStyle style;
        std::shared_ptr<const TextShape> shape;
    };
    static QMutex mutex;
    static std::list<Entry> recent; // the last used first
    {
        const QMutexLocker lock(&mutex);
        const auto found = std::find_if(recent.begin(), recent.end(), [&style](const Entry& each) { return each.style == style; });
        if (found != recent.end()) {
            recent.splice(recent.begin(), recent, found);
            return recent.front().shape;
        }
    }
    std::shared_ptr<const TextShape> shape = made(style);
    const QMutexLocker lock(&mutex);
    recent.push_front({style, shape});
    if (recent.size() > Kept) {
        recent.pop_back();
    }
    return shape;
}
