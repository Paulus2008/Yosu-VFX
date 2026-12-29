#include "CryptomatteNames.h"

#include <QUrl>

#include <algorithm>

namespace {

using namespace Cryptomatte;

const QString MatteKey = QStringLiteral("?matte=");
const QString ColoursKey = QStringLiteral("?colours");
const QString PlaceKey = QStringLiteral("?place");

// MurmurHash3_x86_32 (Austin Appleby, public domain), seed 0.
std::uint32_t murmur(const QByteArray& bytes) noexcept {
    const auto rotate = [](std::uint32_t x, int by) { return x << by | x >> (32 - by); };
    const auto mix = [&](std::uint32_t k) { return rotate(k * 0xcc9e2d51U, 15) * 0x1b873593U; };
    const auto* data = reinterpret_cast<const std::uint8_t*>(bytes.constData());
    const auto size = static_cast<std::size_t>(bytes.size());
    std::uint32_t hash = 0;
    std::size_t at = 0;
    for (; at + 4 <= size; at += 4) {
        const std::uint32_t k = data[at] | std::uint32_t{data[at + 1]} << 8 | std::uint32_t{data[at + 2]} << 16 | std::uint32_t{data[at + 3]} << 24;
        hash = rotate(hash ^ mix(k), 13) * 5U + 0xe6546b64U;
    }
    std::uint32_t rest = 0;
    for (std::size_t index = 0; at + index < size; ++index) {
        rest |= std::uint32_t{data[at + index]} << (8 * index);
    }
    hash ^= mix(rest);
    hash ^= static_cast<std::uint32_t>(size);
    hash = (hash ^ hash >> 16) * 0x85ebca6bU;
    hash = (hash ^ hash >> 13) * 0xc2b2ae35U;
    return hash ^ hash >> 16;
}

} // namespace

std::uint32_t Cryptomatte::idOf(const QString& name) noexcept {
    std::uint32_t id = murmur(name.toUtf8());
    // Neither zero, a denormal, infinite nor "not a number".
    const std::uint32_t exponent = id >> 23 & 255U;
    if (exponent == 0U || exponent == 255U) {
        id ^= 1U << 23;
    }
    return id;
}

QString Cryptomatte::hexOf(std::uint32_t id) { return QStringLiteral("%1").arg(id, 8, 16, QLatin1Char('0')); }

QStringList Cryptomatte::setsOf(const QStringList& layers) {
    QStringList sets;
    for (const QString& layer : layers) {
        const QString set = layer.chopped(std::min<qsizetype>(2, layer.size()));
        if (layer.endsWith(QLatin1String("00")) && set.contains(QLatin1String("crypto"), Qt::CaseInsensitive) && !sets.contains(set)) {
            sets.append(set);
        }
    }
    return sets;
}

std::optional<Request> Request::parse(const QString& layer) {
    const qsizetype mark = layer.lastIndexOf(QLatin1Char('?'));
    if (mark <= 0) {
        return std::nullopt;
    }
    Request request{layer.left(mark), Kind::Matte, {}};
    const QString what = layer.mid(mark);
    if (what == ColoursKey || what == PlaceKey) {
        request.kind = what == ColoursKey ? Kind::Colours : Kind::Place;
        return request;
    }
    if (!what.startsWith(MatteKey)) {
        return std::nullopt;
    }
    for (const QString& entry : what.mid(MatteKey.size()).split(QLatin1Char(','), Qt::SkipEmptyParts)) {
        bool valid = false;
        const std::uint32_t id = entry.toUInt(&valid, 16);
        if (valid) {
            request.ids.push_back(id);
        }
    }
    std::sort(request.ids.begin(), request.ids.end());
    return request;
}

QString Request::toLayer() const {
    if (kind != Kind::Matte) {
        return set + (kind == Kind::Colours ? ColoursKey : PlaceKey);
    }
    // Sorted: the same objects are the same picture in the caches.
    std::vector<std::uint32_t> sorted = ids;
    std::sort(sorted.begin(), sorted.end());
    QStringList names;
    for (const std::uint32_t id : sorted) {
        names.append(hexOf(id));
    }
    return set + MatteKey + names.join(QLatin1Char(','));
}

// set;id=name;id=name, the names percent-encoded.
Selection Selection::parse(const QString& text) {
    Selection result;
    const QStringList parts = text.split(QLatin1Char(';'));
    result.set = parts.constFirst().trimmed();
    for (qsizetype index = 1; index < parts.size(); ++index) {
        bool valid = false;
        const std::uint32_t id = parts[index].section(QLatin1Char('='), 0, 0).toUInt(&valid, 16);
        if (valid) {
            result.objects.push_back({id, QUrl::fromPercentEncoding(parts[index].section(QLatin1Char('='), 1).toLatin1())});
        }
    }
    return result;
}

QString Selection::toString() const {
    QStringList parts{set};
    for (const Object& object : objects) {
        parts.append(hexOf(object.id) + QLatin1Char('=') + QString::fromLatin1(QUrl::toPercentEncoding(object.name)));
    }
    return parts.join(QLatin1Char(';'));
}

void Selection::toggle(const Object& object) {
    const auto found = std::find_if(objects.begin(), objects.end(), [&](const Object& each) { return each.id == object.id; });
    if (found != objects.end()) {
        objects.erase(found);
    } else {
        objects.push_back(object);
    }
}

std::vector<std::uint32_t> Selection::ids() const {
    std::vector<std::uint32_t> result;
    for (const Object& object : objects) {
        result.push_back(object.id);
    }
    return result;
}
