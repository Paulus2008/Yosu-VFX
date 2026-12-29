#include "RotoStroke.h"

#include "backend/Effects/Stack/EffectChain.h"

#include <QJsonArray>

#include <algorithm>
#include <cmath>
#include <tuple>

namespace {

auto fieldsOf(const RotoStroke& s) {
    return std::tie(s.name, s.layer, s.visible, s.follow, s.tool, s.points, s.size, s.hardness, s.opacity, s.colour, s.blend, s.range,
                    s.first, s.last, s.source, s.frameOffset, s.offsetX, s.offsetY, s.rotation, s.scale);
}

template <typename Enum>
Enum enumOf(const QJsonValue& value, int last) {
    return static_cast<Enum>(std::clamp(value.toInt(), 0, last));
}

} // namespace

bool RotoStroke::operator==(const RotoStroke& o) const { return fieldsOf(*this) == fieldsOf(o); }

QJsonObject RotoStroke::toJson() const {
    const auto real = [](float value) { return static_cast<double>(value); };
    QJsonArray at;
    for (const Point& p : points) {
        at.append(real(p.x));
        at.append(real(p.y));
        at.append(real(p.pressure));
    }
    return {{QStringLiteral("name"), name},
            {QStringLiteral("layer"), layer},
            {QStringLiteral("visible"), visible},
            {QStringLiteral("follow"), follow},
            {QStringLiteral("tool"), static_cast<int>(tool)},
            {QStringLiteral("points"), at},
            {QStringLiteral("size"), real(size)},
            {QStringLiteral("hardness"), real(hardness)},
            {QStringLiteral("opacity"), real(opacity)},
            {QStringLiteral("colour"), QJsonArray{real(colour[0]), real(colour[1]), real(colour[2])}},
            {QStringLiteral("blend"), blend},
            {QStringLiteral("range"), static_cast<int>(range)},
            {QStringLiteral("first"), static_cast<double>(first)},
            {QStringLiteral("last"), static_cast<double>(last)},
            {QStringLiteral("source"), static_cast<int>(source)},
            {QStringLiteral("frameOffset"), frameOffset},
            {QStringLiteral("offset"), QJsonArray{real(offsetX), real(offsetY)}},
            {QStringLiteral("rotation"), real(rotation)},
            {QStringLiteral("scale"), real(scale)}};
}

std::optional<RotoStroke> RotoStroke::fromJson(const QJsonObject& object) {
    RotoStroke s;
    bool finite = true;
    const auto real = [&finite](const QJsonValue& value, double fallback) {
        const double number = value.toDouble(fallback);
        finite = finite && std::isfinite(number);
        return static_cast<float>(number);
    };
    const auto field = [&object](const char* key) { return object.value(QLatin1String(key)); };
    s.name = field("name").toString();
    s.layer = std::max(0, field("layer").toInt());
    s.visible = field("visible").toBool(true);
    s.follow = field("follow").toBool();
    s.tool = enumOf<Tool>(field("tool"), 3);
    const QJsonArray at = field("points").toArray();
    for (qsizetype i = 0; i + 2 < at.size(); i += 3) {
        s.points.push_back({real(at[i], 0.0), real(at[i + 1], 0.0), std::max(real(at[i + 2], 1.0), 0.0F)});
    }
    s.size = std::max(real(field("size"), 0.05), 0.0F);
    s.hardness = std::clamp(real(field("hardness"), 0.7), 0.0F, 1.0F);
    s.opacity = std::clamp(real(field("opacity"), 1.0), 0.0F, 1.0F);
    const QJsonArray colour = field("colour").toArray();
    for (qsizetype i = 0; i < 3; ++i) {
        s.colour[static_cast<std::size_t>(i)] = real(colour.at(i), 1.0);
    }
    s.blend = std::clamp(field("blend").toInt(), 0, MergeModeCount - 1);
    s.range = enumOf<Range>(field("range"), 2);
    s.first = static_cast<std::int64_t>(field("first").toDouble());
    s.last = static_cast<std::int64_t>(field("last").toDouble());
    s.source = enumOf<Source>(field("source"), 2);
    s.frameOffset = field("frameOffset").toInt();
    s.offsetX = real(field("offset").toArray().at(0), 0.0);
    s.offsetY = real(field("offset").toArray().at(1), 0.0);
    s.rotation = real(field("rotation"), 0.0);
    s.scale = std::max(real(field("scale"), 1.0), 0.01F);
    return finite && !s.points.empty() ? std::make_optional(std::move(s)) : std::nullopt;
}
