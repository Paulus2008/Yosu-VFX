#include "ChannelRouting.h"

namespace ChannelRouting {

namespace {

constexpr QLatin1Char Separator(';');

} // namespace

QStringList channelNames() {
    return {QStringLiteral("R"), QStringLiteral("G"), QStringLiteral("B"), QStringLiteral("A")};
}

// in 1;in 2;out 1;out 2;ten routes as digits ("01234567").
Shuffle Shuffle::parse(const QString& text) {
    Shuffle result;
    const QStringList parts = text.split(Separator);
    if (parts.size() < 5) {
        return result;
    }
    const auto named = [](const QString& name) { return name.trimmed().isEmpty() ? Rgba : name.trimmed(); };
    result.in = {named(parts[0]), named(parts[1])};
    result.out = {named(parts[2]), named(parts[3])};
    for (int i = 0; i < Outputs && i < parts[4].size(); ++i) {
        if (const int route = parts[4].at(i).digitValue(); route >= 0 && route < Routes) {
            result.route[static_cast<std::size_t>(i)] = route;
        }
    }
    return result;
}

QString Shuffle::toString() const {
    QString digits;
    for (const int value : route) {
        digits += QString::number(value);
    }
    return QStringList{in[0], in[1], out[0], out[1], digits}.join(Separator);
}

int Shuffle::outputOf(const QString& layer) const {
    const QString& name = layer.isEmpty() ? Rgba : layer;
    return out[0] == name ? 0 : out[1] == name ? 1 : -1;
}

Copy::Pick Copy::Pick::parse(const QString& name) {
    const qsizetype dot = name.lastIndexOf(QLatin1Char('.'));
    if (dot <= 0 || dot + 2 != name.size()) {
        return {name.trimmed(), 0};
    }
    const QChar letter = name.at(dot + 1).toUpper();
    const auto isOne = [letter](const char* letters) { return QLatin1StringView(letters).contains(letter); };
    return {name.left(dot).trimmed(), isOne("AW") ? 3 : isOne("BZ") ? 2 : isOne("GYV") ? 1 : 0};
}

QString Copy::Pick::toString() const {
    return layer.isEmpty() ? QString() : layer + QLatin1Char('.') + channelNames().at(channel);
}

Copy Copy::parse(const QString& text) {
    Copy result;
    const QStringList parts = text.split(Separator);
    for (std::size_t i = 0; i < result.picks.size() && i < static_cast<std::size_t>(parts.size()); ++i) {
        result.picks[i] = Pick::parse(parts[static_cast<qsizetype>(i)]);
    }
    return result;
}

QString Copy::toString() const {
    QStringList parts;
    for (const Pick& pick : picks) {
        parts.append(pick.toString());
    }
    return parts.join(Separator);
}

} // namespace ChannelRouting
