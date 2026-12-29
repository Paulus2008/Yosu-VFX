#include "OfxPlugin.h"

#include <QJsonArray>

#include <algorithm>
#include <cmath>

namespace {

QJsonArray numbers(const std::array<double, 4>& values) {
    QJsonArray array;
    for (const double value : values) {
        array.append(std::isfinite(value) ? value : 0.0);
    }
    return array;
}

std::array<double, 4> numbers(const QJsonValue& json) {
    std::array<double, 4> values{};
    const QJsonArray array = json.toArray();
    for (std::size_t index = 0; index < values.size(); ++index) {
        values[index] = array.at(static_cast<qsizetype>(index)).toDouble();
    }
    return values;
}

} // namespace

QJsonObject OfxPluginInfo::toJson() const {
    QJsonArray inputs;
    for (const OfxClipInfo& clip : clips) {
        inputs.append(QJsonObject{{QStringLiteral("name"), QString::fromStdString(clip.name)}, {QStringLiteral("label"), clip.label},
                                  {QStringLiteral("optional"), clip.optional}, {QStringLiteral("mask"), clip.mask}});
    }
    QJsonArray settings;
    for (const OfxParameterInfo& each : parameters) {
        QJsonArray parts;
        QJsonArray units;
        for (std::size_t index = 0; index < each.parts.size(); ++index) {
            parts.append(each.parts[index]);
            units.append(static_cast<int>(each.units[index]));
        }
        settings.append(QJsonObject{{QStringLiteral("name"), QString::fromStdString(each.name)},
                                    {QStringLiteral("kind"), static_cast<int>(each.kind)},
                                    {QStringLiteral("label"), each.label},
                                    {QStringLiteral("hint"), each.hint},
                                    {QStringLiteral("group"), each.group},
                                    {QStringLiteral("dimension"), each.dimension},
                                    {QStringLiteral("parts"), parts},
                                    {QStringLiteral("value"), numbers(each.value)},
                                    {QStringLiteral("minimum"), numbers(each.minimum)},
                                    {QStringLiteral("maximum"), numbers(each.maximum)},
                                    {QStringLiteral("shownMinimum"), numbers(each.shownMinimum)},
                                    {QStringLiteral("shownMaximum"), numbers(each.shownMaximum)},
                                    {QStringLiteral("units"), units},
                                    {QStringLiteral("step"), each.step},
                                    {QStringLiteral("decimals"), each.decimals},
                                    {QStringLiteral("animates"), each.animates},
                                    {QStringLiteral("multiline"), each.multiline},
                                    {QStringLiteral("choices"), QJsonArray::fromStringList(each.choices)},
                                    {QStringLiteral("text"), each.text}});
    }
    return {{QStringLiteral("file"), file},
            {QStringLiteral("id"), QString::fromStdString(id)},
            {QStringLiteral("major"), major},
            {QStringLiteral("minor"), minor},
            {QStringLiteral("label"), label},
            {QStringLiteral("group"), group},
            {QStringLiteral("description"), description},
            {QStringLiteral("context"), QString::fromStdString(context)},
            {QStringLiteral("temporal"), temporal},
            {QStringLiteral("clips"), inputs},
            {QStringLiteral("parameters"), settings},
            {QStringLiteral("refusal"), refusal}};
}

OfxPluginInfo OfxPluginInfo::fromJson(const QJsonObject& json) {
    OfxPluginInfo info;
    info.file = json[QStringLiteral("file")].toString();
    info.id = json[QStringLiteral("id")].toString().toStdString();
    info.major = json[QStringLiteral("major")].toInt(1);
    info.minor = json[QStringLiteral("minor")].toInt();
    info.label = json[QStringLiteral("label")].toString();
    info.group = json[QStringLiteral("group")].toString();
    info.description = json[QStringLiteral("description")].toString();
    info.context = json[QStringLiteral("context")].toString().toStdString();
    info.temporal = json[QStringLiteral("temporal")].toBool();
    info.refusal = json[QStringLiteral("refusal")].toString();
    for (const QJsonValue& value : json[QStringLiteral("clips")].toArray()) {
        const QJsonObject clip = value.toObject();
        info.clips.push_back({clip[QStringLiteral("name")].toString().toStdString(), clip[QStringLiteral("label")].toString(),
                              clip[QStringLiteral("optional")].toBool(), clip[QStringLiteral("mask")].toBool()});
    }
    for (const QJsonValue& value : json[QStringLiteral("parameters")].toArray()) {
        const QJsonObject from = value.toObject();
        OfxParameterInfo each;
        each.name = from[QStringLiteral("name")].toString().toStdString();
        each.kind = static_cast<OfxParameterInfo::Kind>(std::clamp(from[QStringLiteral("kind")].toInt(), 0, static_cast<int>(OfxParameterInfo::Kind::File)));
        each.label = from[QStringLiteral("label")].toString();
        each.hint = from[QStringLiteral("hint")].toString();
        each.group = from[QStringLiteral("group")].toString();
        each.dimension = std::clamp(from[QStringLiteral("dimension")].toInt(1), 1, 4);
        for (std::size_t index = 0; index < each.parts.size(); ++index) {
            const auto at = static_cast<qsizetype>(index);
            each.parts[index] = from[QStringLiteral("parts")].toArray().at(at).toString();
            each.units[index] = static_cast<OfxParameterInfo::Unit>(std::clamp(from[QStringLiteral("units")].toArray().at(at).toInt(), 0, 2));
        }
        each.value = numbers(from[QStringLiteral("value")]);
        each.minimum = numbers(from[QStringLiteral("minimum")]);
        each.maximum = numbers(from[QStringLiteral("maximum")]);
        each.shownMinimum = numbers(from[QStringLiteral("shownMinimum")]);
        each.shownMaximum = numbers(from[QStringLiteral("shownMaximum")]);
        each.step = from[QStringLiteral("step")].toDouble();
        each.decimals = from[QStringLiteral("decimals")].toInt(-1);
        each.animates = from[QStringLiteral("animates")].toBool(true);
        each.multiline = from[QStringLiteral("multiline")].toBool();
        for (const QJsonValue& choice : from[QStringLiteral("choices")].toArray()) {
            each.choices.append(choice.toString());
        }
        each.text = from[QStringLiteral("text")].toString();
        info.parameters.push_back(std::move(each));
    }
    return info;
}
