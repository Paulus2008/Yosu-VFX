#include "EffectLibrary.h"

#include "backend/Effects/Stack/SubnetGraph.h"

#include <QObject>

// VFX containers and the two ends of the graph inside them (Stack/SubnetGraph.h). None
// builds passes: a compiled graph has no containers any more.
namespace EffectLibrary {
namespace {

QString tr(const char* text) { return QObject::tr(text); }

std::unique_ptr<DefinedEffect> node(const QString& id, const char* name, std::vector<EffectParameter> parameters, const char* note) {
    auto effect = std::make_unique<DefinedEffect>(id, tr(name), EffectCategory::Composite, std::move(parameters),
                                                  [](const std::vector<float>&, const EffectContext&, EffectChain*) { return true; });
    effect->setGroup(tr("Container"));
    effect->setNote(tr(note));
    return effect;
}

EffectParameter ownText(const char* id) {
    EffectParameter parameter = text(QString::fromLatin1(id), QString(), QString());
    parameter.panel = true;
    return parameter;
}

} // namespace

void addSubnetEffects(EffectCatalog& catalog) {
    // The ports of a node are those it was wired with (EffectStack::portsOf).
    const EffectDefinition::InputList ports{SubnetGraph::MostSlots, {0, QStringLiteral("%1"), EffectStream::Image, false}, EffectPorts::Count, 1, 0};
    const std::vector<EffectPort> picture{{EffectPorts::Main, tr("Image"), EffectStream::Image, false}};

    auto container = node(SubnetGraph::ContainerId, "VFX Subnet",
                          {toggle(QStringLiteral("autoRebake"), tr("Auto-Rebake on Change"), true), ownText("frozen")},
                          "A graph of its own: double-click to enter, \"Clip Graph\" leads back. Drop a wire on a free \"+\" to make a port of its kind. "
                          "Bake Container stores its pictures (32 bit float, every layer) and deep samples; from then on they are "
                          "read instead of computed, until something the container depends on changes.");
    container->setPorts(picture, EffectStream::Image);
    container->setInputList(ports);
    catalog.add(std::move(container));

    auto input = node(SubnetGraph::InputId, "Subnet Input", {ownText("ports")},
                      "What is wired into the container. Drag a wire from the \"+\" to an input: the container gets a port of that kind.");
    input->setPorts({}, EffectStream::Image);
    catalog.add(std::move(input));

    auto output = node(SubnetGraph::OutputId, "Subnet Output", {ownText("ports")},
                       "What leaves the container. Drop a picture, mask, scene, deep stream, camera, motion or curve on the \"+\": the container "
                       "puts it out under the name of its source.");
    output->setPorts(picture, EffectStream::Image);
    output->setInputList(ports);
    catalog.add(std::move(output));
}

} // namespace EffectLibrary
