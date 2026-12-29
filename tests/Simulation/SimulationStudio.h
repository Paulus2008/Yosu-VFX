#pragma once

// Graphs with a Simulation Subnet, from the node to the pixel.

#include "Support/TestCheck.h"

#include "backend/Effects/Stack/EffectStack.h"
#include "backend/Effects/Stack/SimulationGraph.h"
#include "backend/RenderCore/Scene3D/SceneFrameSource.h"
#include "backend/Scene3D/Graph/SceneRecipe.h"
#include "backend/Simulation/SimulationStore.h"

#include <QTemporaryDir>

#include <algorithm>
#include <cstring>

namespace simstudio {

using namespace fxtest;

inline int addNode(EffectStack& stack, const char* effect, int container = 0) {
    EffectInstance node = EffectStack::instanceOf(QLatin1String(effect));
    require(!node.effectId.isEmpty(), QStringLiteral("the catalog has %1").arg(QLatin1String(effect)));
    node.container = container;
    return stack.instances()[static_cast<std::size_t>(stack.addUnconnected(std::move(node)))].nodeId;
}
inline int inside(const EffectStack& stack, int container, const char* effect) {
    for (const int index : stack.nodesIn(container)) {
        const EffectInstance& node = stack.instances()[static_cast<std::size_t>(index)];
        if (node.effectId == QLatin1String(effect)) {
            return node.nodeId;
        }
    }
    return EffectStack::Unconnected;
}
inline void set(EffectStack& stack, int node, int index, float value) {
    EffectInstance copy = stack.instances()[static_cast<std::size_t>(stack.indexOfNode(node))];
    copy.completeValues();
    copy.values[static_cast<std::size_t>(index)] = value;
    stack.setValues(stack.indexOfNode(node), copy.values);
}
inline int outputOf(int subnet, SimulationOutput output) { return EffectStack::endpointOf(subnet, static_cast<int>(output)); }

inline EffectContext contextAt(qint64 frame, bool draft = false) {
    EffectContext context;
    context.frame = context.sourceFrame = frame;
    context.totalFrames = 100;
    context.pictureAspect = 16.0F / 9.0F;
    context.pictureSize = QSize(320, 180);
    context.rate = {25, 1};
    context.draft = draft;
    context.clip = QStringLiteral("clip.mov");
    return context;
}
inline std::shared_ptr<const SimulationRecipe> simulationAt(const EffectStack& stack, int subnet, const EffectContext& context) {
    std::size_t node = 0;
    const std::shared_ptr<const SceneRecipe> recipe = stack.simulationOf(subnet, context, &node);
    return recipe ? recipe->nodes[node].simulation : nullptr;
}

struct Studio { // from the node to the pixel
    QTemporaryDir directory;
    SimulationStore store{directory.path()};
    std::unique_ptr<SceneFrameSource> frames;
    explicit Studio(const std::shared_ptr<VulkanContext>& context)
        : frames(std::make_unique<SceneFrameSource>(nullptr, VulkanContext::Queue::Graphics, context, store)) {
        SceneFrameSource::Settings settings;
        settings.renderSize = QSize(320, 180);
        frames->setSettings(settings);
    }
    QImage picture(EffectStack stack, int endpoint, const EffectContext& context) {
        require(stack.connect(endpoint, EffectStack::MediaOut), "the output is a picture");
        const EffectChain chain = stack.chain(context);
        require(chain.media().size() == 1, "one picture");
        const auto frame = frames->frame(chain.media()[0]);
        check(frames->lastError().isEmpty(), frames->lastError());
        require(frame != nullptr, "a frame");
        QString error;
        return frame->deviceImage->readback(&error).convertToFormat(QImage::Format_RGBA32FPx4);
    }
};
inline float mostOf(const QImage& image, int channel) {
    float most = 0.0F;
    for (int y = 0; y < image.height(); ++y) {
        const auto* row = reinterpret_cast<const float*>(image.constScanLine(y));
        for (int x = 0; x < image.width(); ++x) {
            most = std::max(most, row[x * 4 + channel]);
        }
    }
    return most;
}
inline bool sameBits(const QImage& a, const QImage& b) {
    return a.sizeInBytes() == b.sizeInBytes() && std::memcmp(a.constBits(), b.constBits(), static_cast<std::size_t>(a.sizeInBytes())) == 0;
}

} // namespace simstudio
