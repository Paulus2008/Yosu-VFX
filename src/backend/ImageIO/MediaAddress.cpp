#include "MediaAddress.h"

#include <QFileInfo>
#include <QStringList>

#include <algorithm>
#include <iterator>

namespace {

constexpr QLatin1Char Separator('|');
const QString MissingNames[] = {QStringLiteral("hold"), QStringLiteral("black"), QStringLiteral("checkerboard"),
                                QStringLiteral("error")};

} // namespace

MediaAddress MediaAddress::parse(const QString& address) {
    MediaAddress result;
    const qsizetype end = address.indexOf(Separator);
    result.path = address.left(end);
    if (end < 0) {
        return result;
    }
    for (const QString& entry : address.mid(end + 1).split(Separator)) {
        const QString key = entry.section(QLatin1Char('='), 0, 0);
        const QString value = entry.section(QLatin1Char('='), 1);
        if (key == QLatin1String("baked")) {
            result.baked = true;
        } else if (key == QLatin1String("layer")) {
            result.layer = value;
        } else if (key == QLatin1String("missing")) {
            const auto* found = std::find(std::begin(MissingNames), std::end(MissingNames), value);
            result.missing = found == std::end(MissingNames) ? Missing::Hold
                                                             : static_cast<Missing>(found - std::begin(MissingNames));
        } else if (key == QLatin1String("rate")) {
            result.rate = FrameRate(value.section(QLatin1Char('-'), 0, 0).toInt(),
                                    value.section(QLatin1Char('-'), 1, 1).toInt());
        } else if (key == QLatin1String("range")) {
            result.first = value.section(QLatin1Char('-'), 0, 0).toInt();
            result.last = value.section(QLatin1Char('-'), 1, 1).toInt();
        }
    }
    return result;
}

QString MediaAddress::toString() const {
    QString text = path;
    const auto add = [&text](const char* key, const QString& value) {
        text += Separator + QLatin1String(key) + QLatin1Char('=') + value;
    };
    if (missing != Missing::Hold) {
        add("missing", MissingNames[static_cast<int>(missing)]);
    }
    if (rate.isValid()) {
        add("rate", QStringLiteral("%1-%2").arg(rate.num).arg(rate.den));
    }
    if (hasRange()) {
        add("range", QStringLiteral("%1-%2").arg(first).arg(last));
    }
    if (baked) {
        add("baked", QStringLiteral("1"));
    }
    if (!layer.isEmpty()) {
        add("layer", layer);
    }
    return text;
}

QString MediaAddress::sourceOf(const QString& address) {
    return address.contains(Separator) ? withLayer(address, {}) : address;
}

QString MediaAddress::withLayer(const QString& address, const QString& layer) {
    MediaAddress changed = parse(address);
    changed.layer = layer;
    return changed.toString();
}

QString MediaAddress::displayName(const QString& address) {
    const MediaAddress parsed = parse(address);
    const QString name = QFileInfo(parsed.path).fileName();
    return parsed.layer.isEmpty() ? name : QStringLiteral("%1 [%2]").arg(name, parsed.layer);
}
