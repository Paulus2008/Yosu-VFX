#pragma once

// Small effect graphs for the tests: nodes by id and parameter name, wires
// and the compiled chain.

#include "TestCheck.h"

#include "backend/Effects/Stack/EffectStack.h"

#include <utility>
#include <vector>

namespace fxtest {

inline int add(EffectStack& stack, const char* id, const std::vector<std::pair<const char*, float>>& values = {}) {
    EffectInstance instance = EffectStack::instanceOf(QString::fromLatin1(id));
    require(!instance.effectId.isEmpty(), QString::fromLatin1(id));
    for (const auto& [name, value] : values) {
        std::size_t index = 0;
        bool found = false;
        for (const EffectParameter& parameter : EffectCatalog::instance().find(instance.effectId)->parameters()) {
            if (parameter.id == QLatin1String(name)) {
                instance.values[index] = value;
                found = true;
            }
            index += static_cast<std::size_t>(parameter.floatCount());
        }
        require(found, QStringLiteral("%1 has no parameter %2").arg(QLatin1String(id), QLatin1String(name)));
    }
    return stack.instances()[static_cast<std::size_t>(stack.addUnconnected(std::move(instance)))].nodeId;
}

inline void wire(EffectStack& stack, int source, int target, int port = EffectPorts::Main) {
    require(stack.connect(source, target, port), QStringLiteral("The test graph could not be wired."));
}

inline EffectContext contextOf(const QSize& size) {
    EffectContext context{12, 48};
    context.pictureSize = size;
    context.pictureAspect = static_cast<float>(size.width()) / static_cast<float>(size.height());
    return context;
}

inline EffectChain chainOf(const EffectStack& stack, const QSize& size) {
    bool complete = false;
    EffectChain chain = stack.chain(contextOf(size), &complete);
    require(stack.isConnected() && complete, QStringLiteral("The test graph is incomplete."));
    return chain;
}

} // namespace fxtest
