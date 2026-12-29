#include "EffectLibrary.h"

#include "backend/Effects/Kernels/VectorBlur.h"
#include "backend/Effects/Channels/ChannelRouting.h"
#include "backend/Effects/Motion/Retime.h"

#include <QCoreApplication>

#include <cmath>

namespace EffectLibrary {

namespace {

QString tr(const char* text) {
    return QCoreApplication::translate("Effects", text);
}

// The order of MotionValues::FlowIndex.
std::vector<EffectParameter> flowParameters() {
    return {choice(QStringLiteral("resolution"), tr("Vector Resolution"), {tr("Full"), tr("Half"), tr("Quarter")}, 1),
            stepped(number(QStringLiteral("smoothness"), tr("Smoothness"), 0.05F, 20.0F, 1.0F), 0.05F, 0.05F, 5.0F),
            stepped(number(QStringLiteral("warps"), tr("Warps per Level"), 1.0F, 10.0F, 3.0F), 1.0F),
            stepped(number(QStringLiteral("occlusion"), tr("Occlusion Threshold"), 0.1F, 50.0F, 1.5F, tr("px")), 0.1F, 0.1F, 10.0F)};
}

} // namespace

// Flow and Retime read other frames of their input: GraphCompiler puts their
// passes together (ChannelRole::Flow, Retime). Here they say what they are.
void addMotionEffects(EffectCatalog& catalog) {
    const auto compiled = [](const std::vector<float>&, const EffectContext&, EffectChain*) { return true; };
    auto flow = std::make_unique<DefinedEffect>(MotionValues::Flow, tr("Optical Flow"), EffectCategory::Motion, flowParameters(), compiled, true);
    flow->setChannelRole(ChannelRole::Flow);
    flow->setPorts({{EffectPorts::Main, tr("Input"), EffectStream::Image, true}}, EffectStream::Image);
    flow->setNote(tr("Adds the layers velocity (pixels to the next frame), velocityback and occlusion."));
    catalog.add(std::move(flow));

    const QString timing = QStringLiteral("timing");
    std::vector<EffectParameter> parameters{
        choice(timing, tr("Timing"), {tr("Speed"), tr("Source Frame")}),
        visibleIf(stepped(number(QStringLiteral("speed"), tr("Speed"), 0.0F, 1000.0F, 50.0F, tr("%")), 1.0F, 0.0F, 400.0F), timing, {0}),
        visibleIf(stepped(number(QStringLiteral("start"), tr("Start Frame"), 0.0F, 1000000.0F, 0.0F), 1.0F, 0.0F, 1000.0F), timing, {0}),
        visibleIf(stepped(number(QStringLiteral("source"), tr("Source Frame"), 0.0F, 1000000.0F, 0.0F), 0.1F, 0.0F, 1000.0F), timing, {1}),
        stepped(number(QStringLiteral("rate"), tr("Footage Rate (0 = Timeline)"), 0.0F, 240.0F, 0.0F, tr("fps")), 1.0F, 0.0F, 120.0F)};
    for (EffectParameter& parameter : inSection(tr("Optical Flow"), flowParameters())) {
        parameters.push_back(std::move(parameter));
    }
    for (EffectParameter& parameter :
         inSection(tr("Artifacts"), {number(QStringLiteral("suppression"), tr("Artifact Suppression"), 0.0F, 1.0F, 0.5F),
                                     choice(QStringLiteral("fallback"), tr("Fallback Blend"), {tr("Crossfade"), tr("Nearest frame")})})) {
        parameters.push_back(std::move(parameter));
    }
    auto retime = std::make_unique<DefinedEffect>(MotionValues::RetimeNode, tr("OpticalFlow Retime"), EffectCategory::Motion,
                                                  std::move(parameters), compiled, true);
    retime->setChannelRole(ChannelRole::Retime);
    retime->setPorts({{EffectPorts::Main, tr("Input"), EffectStream::Image, true}}, EffectStream::Image);
    catalog.add(std::move(retime));

    // Other frames as they are: a clean plate from before the actor came, the frame
    // before for a clone.
    const auto shown = [&](const QString& id, const QString& name, std::vector<EffectParameter> own, const QString& note) {
        auto effect = std::make_unique<DefinedEffect>(id, name, EffectCategory::Motion, std::move(own), compiled, true);
        effect->setChannelRole(ChannelRole::Frame);
        effect->setPorts({{EffectPorts::Main, tr("Input"), EffectStream::Image, true}}, EffectStream::Image);
        effect->setNote(note);
        catalog.add(std::move(effect));
    };
    shown(MotionValues::FrameHold, tr("Frame Hold"),
          {stepped(number(QStringLiteral("frame"), tr("Frame"), 0.0F, 1000000.0F, 0.0F), 1.0F, 0.0F, 1000.0F),
           stepped(number(QStringLiteral("every"), tr("Step (0 = One Frame)"), 0.0F, 10000.0F, 0.0F), 1.0F, 0.0F, 100.0F)},
          tr("Everything before it at one frame. With a step the picture moves on every so many frames."));
    shown(MotionValues::TimeOffset, tr("Time Offset"),
          {stepped(number(QStringLiteral("frames"), tr("Frames (−1 = the one before)"), -1000000.0F, 1000000.0F, -1.0F), 1.0F, -100.0F, 100.0F)},
          tr("Everything before it so many frames later or earlier."));

    EffectParameter layer = text(QStringLiteral("vectors"), tr("Vectors"), QStringLiteral("velocity.X"));
    layer.panel = true;
    auto blur = std::make_unique<DefinedEffect>(
        QStringLiteral("motion.vectorblur"), tr("VectorBlur"), EffectCategory::Motion,
        std::vector<EffectParameter>{
            layer, stepped(number(QStringLiteral("angle"), tr("Shutter Angle"), 0.0F, 360.0F, 180.0F, tr("°")), 1.0F),
            stepped(number(QStringLiteral("offset"), tr("Shutter Offset"), -180.0F, 180.0F, 0.0F, tr("°")), 1.0F),
            stepped(number(QStringLiteral("samples"), tr("Samples"), 8.0F, 32.0F, 16.0F), 1.0F),
            number(QStringLiteral("softness"), tr("Softness"), 0.0F, 1.0F, 0.25F),
            number(QStringLiteral("scale"), tr("Vector Scale"), -10.0F, 10.0F, 1.0F),
            stepped(number(QStringLiteral("longest"), tr("Longest Blur"), 0.0F, VectorBlur::MaximumLength, 200.0F, tr("px")), 1.0F)},
        [](const std::vector<float>& v, const EffectContext& context, EffectChain* chain) {
            // Current: the vectors. Held: the picture.
            VectorBlur::Settings settings;
            settings.channelX = ChannelRouting::Copy::Pick::parse(context.text).channel;
            settings.channelY = std::min(settings.channelX + 1, 3);
            const float open = v[0] / 360.0F;
            settings.shutter = open * v[4];
            settings.middle = open > 0.0F ? std::clamp(v[1] / v[0], -1.0F, 1.0F) : 0.0F;
            settings.samples = static_cast<int>(std::lround(v[2]));
            settings.softness = v[3];
            settings.longest = v[5];
            return VectorBlur::append(chain, settings);
        },
        true); // follows the vectors of a film
    blur->setPorts({{EffectPorts::Main, tr("Input"), EffectStream::Image, true},
                    {EffectPorts::Second, tr("Vectors"), EffectStream::Image, false, false, std::nullopt, -1, true},
                    {EffectPorts::Mask, tr("Mask"), EffectStream::Mask, false}},
                   EffectStream::Image);
    blur->setChannelRole(ChannelRole::Velocity);
    catalog.add(std::move(blur));
}

} // namespace EffectLibrary
