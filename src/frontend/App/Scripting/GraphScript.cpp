#include "GraphScript.h"

#include "ScriptArguments.h"

#include <algorithm>

namespace {

QString tr(const char* text) { return QCoreApplication::translate("GraphScript", text); }

const EffectDefinition* definitionOf(const EffectInstance& node) { return EffectCatalog::instance().find(node.effectId); }

QJsonValue nameOf(int endpoint) {
    return endpoint == EffectStack::MediaIn ? QJsonValue(QStringLiteral("in")) : endpoint == EffectStack::Unconnected ? QJsonValue() : QJsonValue(endpoint);
}

int indexOf(const EffectStack& graph, const QJsonValue& node) {
    const int index = node.isDouble() ? graph.indexOfNode(node.toInt(-1)) : -1;
    if (index < 0) {
        throw ScriptError{tr("There is no node %1.").arg(node.toVariant().toString())};
    }
    return index;
}

// "in", "out" or the id of a node.
int endpointOf(const EffectStack& graph, const QJsonValue& value) {
    if (value.toString() == QLatin1String("in")) {
        return EffectStack::MediaIn;
    }
    if (value.toString() == QLatin1String("out")) {
        return EffectStack::MediaOut;
    }
    indexOf(graph, value);
    return value.toInt();
}

int portOf(const EffectStack& graph, int target, const ScriptArguments& of) {
    if (!of.has("port")) {
        return EffectPorts::Main;
    }
    const QJsonValue wanted = of.value("port");
    for (const EffectPort& port : graph.portsOf(target)) {
        if (wanted.isString() ? port.label.compare(wanted.toString(), Qt::CaseInsensitive) == 0 : port.index == wanted.toInt(-1)) {
            return port.index;
        }
    }
    throw ScriptError{tr("There is no input %1.").arg(wanted.toVariant().toString())};
}

int add(EffectStack& graph, const ScriptArguments& of) {
    const QString id = of.text("effect");
    EffectInstance node = EffectStack::instanceOf(id);
    if (node.effectId.isEmpty()) {
        throw ScriptError{tr("There is no node \"%1\"; yosu.effects() lists them.").arg(id)};
    }
    if (!of.on("connect", true)) {
        return graph.instances()[static_cast<std::size_t>(graph.addUnconnected(std::move(node)))].nodeId;
    }
    graph.append(std::move(node));
    return graph.instances().back().nodeId;
}

// A number, the name of a choice or True / False of a switch.
float numberOf(const EffectParameter& parameter, const QJsonValue& value) {
    double number = NAN;
    if (value.isString()) {
        number = static_cast<double>(parameter.choices.indexOf(value.toString()));
        if (number < 0.0) {
            throw ScriptError{tr("\"%1\" is one of: %2").arg(parameter.id, parameter.choices.join(QStringLiteral(", ")))};
        }
    } else if (value.isBool()) {
        number = value.toBool() ? 1.0 : 0.0;
    } else if (value.isDouble()) {
        number = value.toDouble();
    }
    const float most = parameter.kind == EffectParameter::Kind::Choice ? static_cast<float>(parameter.choices.size() - 1) : parameter.maximum;
    if (!std::isfinite(number) || number < parameter.minimum || number > most) {
        throw ScriptError{tr("\"%1\" must lie between %2 and %3.").arg(parameter.id).arg(parameter.minimum).arg(most)};
    }
    return static_cast<float>(number);
}

QString lineOf(const QString& text, int line) { return line < 0 ? text : text.split(QLatin1Char('\n')).value(line); }

void set(EffectStack& graph, const ScriptArguments& of, std::int64_t origin) {
    const int index = indexOf(graph, of.value("node"));
    const EffectInstance& node = graph.instances()[static_cast<std::size_t>(index)];
    const EffectDefinition* effect = definitionOf(node);
    const QString name = of.text("parameter");
    if (name == QLatin1String("media") && effect && effect->usesMedia()) {
        graph.setMedia(index, of.text("value"));
        return;
    }
    int at = 0;
    for (const EffectParameter& parameter : effect ? effect->parameters() : std::vector<EffectParameter>()) {
        if (parameter.id != name) {
            at += parameter.floatCount();
            continue;
        }
        if (parameter.kind == EffectParameter::Kind::Font) {
            graph.setFont(index, of.text("value"));
            return;
        }
        if (parameter.kind == EffectParameter::Kind::Text) {
            const QString text = of.text("value");
            if (parameter.line < 0) {
                graph.setText(index, text);
                return;
            }
            if (text.contains(QLatin1Char('\n'))) {
                throw ScriptError{tr("\"%1\" is a single line.").arg(name)};
            }
            QStringList lines = node.text.split(QLatin1Char('\n'));
            while (lines.size() <= parameter.line) {
                lines.append(QString());
            }
            lines[parameter.line] = text;
            graph.setText(index, lines.join(QLatin1Char('\n')));
            return;
        }
        QJsonArray values = parameter.kind == EffectParameter::Kind::Color ? of.value("value").toArray() : QJsonArray{of.value("value")};
        if (values.size() != parameter.floatCount()) {
            throw ScriptError{tr("\"%1\" is a color: (red, green, blue).").arg(name)};
        }
        const bool keyed = of.has("frame");
        if (keyed && !parameter.keyed) {
            throw ScriptError{tr("\"%1\" takes no keyframes.").arg(name)};
        }
        const std::int64_t frame = keyed ? origin + of.whole("frame") : 0;
        for (int channel = 0; channel < parameter.floatCount(); ++channel) {
            const float value = numberOf(parameter, values.at(channel));
            const EffectAnimation& animation = graph.instances()[static_cast<std::size_t>(index)].animation;
            if (keyed && !animation.isAnimated(at + channel)) {
                graph.toggleKey(index, at + channel, frame);
            } else if (!keyed && animation.isAnimated(at + channel)) {
                throw ScriptError{tr("\"%1\" is animated: say for which frame.").arg(name)};
            }
            graph.editValue(index, at + channel, value, frame, true);
        }
        return;
    }
    throw ScriptError{tr("%1 has no parameter \"%2\".").arg(node.effectId, name)};
}

QJsonValue apply(EffectStack& graph, const ScriptArguments& of, std::int64_t origin) {
    const QString what = of.text("do");
    if (what == QLatin1String("add")) {
        return add(graph, of);
    }
    if (what == QLatin1String("set")) {
        set(graph, of, origin);
    } else if (what == QLatin1String("remove")) {
        graph.remove(indexOf(graph, of.value("node")));
    } else if (what == QLatin1String("enable")) {
        graph.setEnabled(indexOf(graph, of.value("node")), of.on("on"));
    } else if (what == QLatin1String("connect")) {
        const int source = endpointOf(graph, of.value("source"));
        const int target = endpointOf(graph, of.value("target"));
        if (!graph.connect(source, target, portOf(graph, target, of))) {
            throw ScriptError{tr("These two cannot be connected: another kind of data, or a loop.")};
        }
    } else if (what == QLatin1String("disconnect")) {
        const int target = endpointOf(graph, of.value("target"));
        graph.disconnect(target, portOf(graph, target, of));
    } else {
        throw ScriptError{tr("There is no edit \"%1\".").arg(what)};
    }
    return true;
}

} // namespace

QJsonArray GraphScript::catalog() {
    QJsonArray effects;
    for (const EffectDefinition* effect : EffectCatalog::instance().all()) {
        QJsonArray ports;
        for (const EffectPort& port : effect->inputPorts()) {
            ports.append(QJsonObject{{QStringLiteral("index"), port.index}, {QStringLiteral("name"), port.label}, {QStringLiteral("required"), port.required}});
        }
        QJsonArray parameters;
        for (const EffectParameter& parameter : effect->parameters()) {
            QJsonObject each{{QStringLiteral("id"), parameter.id}, {QStringLiteral("name"), parameter.label}};
            switch (parameter.kind) {
            case EffectParameter::Kind::Text: each.insert(QStringLiteral("type"), QStringLiteral("text")); break;
            case EffectParameter::Kind::Font: each.insert(QStringLiteral("type"), QStringLiteral("font")); break;
            case EffectParameter::Kind::Color:
                each.insert(QStringLiteral("type"), QStringLiteral("colour"));
                each.insert(QStringLiteral("default"), QJsonArray{parameter.defaultColor[0], parameter.defaultColor[1], parameter.defaultColor[2]});
                break;
            case EffectParameter::Kind::Choice:
                each.insert(QStringLiteral("type"), QStringLiteral("choice"));
                each.insert(QStringLiteral("choices"), QJsonArray::fromStringList(parameter.choices));
                each.insert(QStringLiteral("default"), parameter.choices.value(static_cast<int>(parameter.defaultValue)));
                break;
            case EffectParameter::Kind::Number:
                each.insert(QStringLiteral("type"), QStringLiteral("number"));
                each.insert(QStringLiteral("default"), parameter.defaultValue);
                each.insert(QStringLiteral("minimum"), parameter.minimum);
                each.insert(QStringLiteral("maximum"), parameter.maximum);
                break;
            }
            parameters.append(each);
        }
        effects.append(QJsonObject{{QStringLiteral("id"), effect->id()},
                                   {QStringLiteral("name"), effect->name()},
                                   {QStringLiteral("category"), effectCategoryName(effect->category())},
                                   {QStringLiteral("ports"), ports},
                                   {QStringLiteral("parameters"), parameters}});
    }
    return effects;
}

QJsonObject GraphScript::describe(const EffectStack& graph) {
    QJsonArray nodes;
    for (const EffectInstance& node : graph.instances()) {
        QJsonObject inputs;
        for (const EffectPort& port : graph.portsOf(node.nodeId)) {
            inputs.insert(port.label, nameOf(node.inputAt(port.index)));
        }
        QJsonObject parameters;
        QJsonArray animated;
        if (const EffectDefinition* effect = definitionOf(node)) {
            const std::vector<float> values = effect->normalizedValues(node.values);
            int at = 0;
            for (const EffectParameter& parameter : effect->parameters()) {
                const float* value = values.data() + at;
                switch (parameter.kind) {
                case EffectParameter::Kind::Text: parameters.insert(parameter.id, lineOf(node.text, parameter.line)); break;
                case EffectParameter::Kind::Font: parameters.insert(parameter.id, node.font); break;
                case EffectParameter::Kind::Color: parameters.insert(parameter.id, QJsonArray{value[0], value[1], value[2]}); break;
                case EffectParameter::Kind::Choice: parameters.insert(parameter.id, parameter.choices.value(static_cast<int>(value[0]))); break;
                case EffectParameter::Kind::Number: parameters.insert(parameter.id, value[0]); break;
                }
                for (int channel = 0; channel < parameter.floatCount(); ++channel) {
                    if (node.animation.isAnimated(at + channel)) {
                        animated.append(parameter.id);
                        break;
                    }
                }
                at += parameter.floatCount();
            }
        }
        QJsonObject each{{QStringLiteral("id"), node.nodeId},       {QStringLiteral("effect"), node.effectId},     {QStringLiteral("enabled"), node.enabled},
                         {QStringLiteral("inputs"), inputs},        {QStringLiteral("parameters"), parameters},    {QStringLiteral("animated"), animated}};
        if (!node.media.isEmpty()) {
            each.insert(QStringLiteral("media"), node.media);
        }
        nodes.append(each);
    }
    return {{QStringLiteral("nodes"), nodes}, {QStringLiteral("output"), nameOf(graph.sourceOf(EffectStack::MediaOut))}, {QStringLiteral("connected"), graph.isConnected()}};
}

QJsonArray GraphScript::edit(EffectStack& graph, const QJsonArray& edits, std::int64_t origin) {
    QJsonArray results;
    for (const QJsonValue& each : edits) {
        const QJsonObject values = each.toObject();
        results.append(apply(graph, ScriptArguments(values, &results), origin));
    }
    return results;
}
