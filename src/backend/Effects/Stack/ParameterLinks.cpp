#include "ParameterLinks.h"

#include "MathCurve.h"

#include <QJsonObject>

#include <algorithm>

const ParameterLink* ParameterLinks::find(int valueIndex) const {
    const auto found = std::find_if(links_.begin(), links_.end(), [valueIndex](const ParameterLink& link) {
        return link.valueIndex == valueIndex;
    });
    return found == links_.end() ? nullptr : &*found;
}

void ParameterLinks::set(ParameterLink link) {
    remove(link.valueIndex);
    link.expression = link.expression.trimmed();
    if (link.valueIndex < 0 || (link.expression.isEmpty() && link.node <= 0)) {
        return;
    }
    const auto position = std::lower_bound(
        links_.begin(), links_.end(), link.valueIndex,
        [](const ParameterLink& entry, int wanted) { return entry.valueIndex < wanted; });
    links_.insert(position, std::move(link));
}

bool ParameterLinks::remove(int valueIndex) {
    const auto found = std::find_if(links_.begin(), links_.end(), [valueIndex](const ParameterLink& link) {
        return link.valueIndex == valueIndex;
    });
    if (found == links_.end()) {
        return false;
    }
    links_.erase(found);
    return true;
}

void ParameterLinks::removeNode(int node) {
    links_.erase(std::remove_if(links_.begin(), links_.end(),
                                [node](const ParameterLink& link) { return link.node == node; }),
                 links_.end());
}

float ParameterLinks::evaluate(const ParameterLink& link, float value, const MathFrame& frame,
                               QString* error) {
    if (link.expression.isEmpty()) {
        return value;
    }
    MathSymbols symbols = frameSymbols(frame);
    symbols.push_back({QStringLiteral("value"), value});
    const std::optional<MathCurve> program = MathCurve::compile(link.expression, symbols, error);
    return program ? (*program)(value) : value;
}

QJsonArray ParameterLinks::toJson() const {
    QJsonArray array;
    for (const ParameterLink& link : links_) {
        array.append(QJsonObject{{QStringLiteral("value"), link.valueIndex},
                                 {QStringLiteral("expression"), link.expression},
                                 {QStringLiteral("node"), link.node}});
    }
    return array;
}

ParameterLinks ParameterLinks::fromJson(const QJsonArray& array) {
    ParameterLinks links;
    for (const QJsonValue& entry : array) {
        const QJsonObject object = entry.toObject();
        links.set({object.value(QStringLiteral("value")).toInt(-1),
                   object.value(QStringLiteral("expression")).toString(),
                   object.value(QStringLiteral("node")).toInt(0)});
    }
    return links;
}
