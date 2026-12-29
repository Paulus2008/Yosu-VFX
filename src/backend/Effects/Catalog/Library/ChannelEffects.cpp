#include "EffectLibrary.h"

#include "backend/Effects/Channels/ChannelRouting.h"
#include "backend/Effects/Channels/CryptoOutput.h"

#include <QCoreApplication>

namespace EffectLibrary {

namespace {

QString tr(const char* text) {
    return QCoreApplication::translate("Effects", text);
}

// The routing as the text of the node, edited in its own panel.
EffectParameter routing(const QString& defaultText) {
    EffectParameter parameter = text(QStringLiteral("routing"), tr("Channels"), defaultText);
    parameter.panel = true;
    return parameter;
}

// What a chain cannot say in passes alone: which layers of its inputs a node
// reads. EffectStack compiles them (GraphCompiler::compileShuffle/Copy).
// They follow a layer of a film, so the chain is made for every frame.
std::unique_ptr<DefinedEffect> router(const char* id, const char* name, const QString& defaultText, ChannelRole role) {
    auto effect = std::make_unique<DefinedEffect>(
        QString::fromLatin1(id), tr(name), EffectCategory::Composite, std::vector<EffectParameter>{routing(defaultText)},
        [](const std::vector<float>&, const EffectContext&, EffectChain*) { return true; }, true);
    effect->setChannelRole(role);
    return effect;
}

} // namespace

void addChannelEffects(EffectCatalog& catalog) {
    // Shuffle: the channels of two input layers to those of two output layers.
    // In 2 comes from the second input, or from the first while that is open.
    auto shuffle = router("composite.shuffle", "Shuffle", ChannelRouting::Shuffle().toString(), ChannelRole::Shuffle);
    shuffle->setPorts({{EffectPorts::Main, tr("In 1"), EffectStream::Image, true},
                       {EffectPorts::Second, tr("In 2"), EffectStream::Image, false}},
                      EffectStream::Image);
    catalog.add(std::move(shuffle));

    // ChannelCopy: single channels of B into the picture of A.
    auto copy = router("composite.channelcopy", "Channel Copy", ChannelRouting::Copy().toString(), ChannelRole::Copy);
    copy->setPorts({{EffectPorts::Main, tr("A"), EffectStream::Image, true},
                    {EffectPorts::Second, tr("B"), EffectStream::Image, false}},
                   EffectStream::Image);
    catalog.add(std::move(copy));
}

void addCryptomatteEffect(EffectCatalog& catalog) {
    EffectParameter output = choice(QStringLiteral("output"), tr("Output"), {tr("Picture, matte as alpha"), tr("Matte"), tr("Object colors")}, 0);
    auto crypto = std::make_unique<DefinedEffect>(
        QString::fromLatin1(CryptoNodeId), tr("Cryptomatte"), EffectCategory::Keying, std::vector<EffectParameter>{output, routing(QString())},
        [](const std::vector<float>&, const EffectContext&, EffectChain*) { return true; }, true);
    crypto->setChannelRole(ChannelRole::Crypto);
    catalog.add(std::move(crypto));
}

} // namespace EffectLibrary
