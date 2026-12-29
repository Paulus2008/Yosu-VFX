#include "EffectCatalog.h"

#include "ClipLook.h"

#include "Library/EffectLibrary.h"

#include "backend/OpenFx/OfxRecipe.h"
#include "backend/Scene3D/Graph/SceneParameters.h"

#include <QCoreApplication>
#include <QStringList>

#include <algorithm>
#include <atomic>

QString effectCategoryName(EffectCategory category) {
    switch (category) {
    case EffectCategory::Color: return QCoreApplication::translate("Effects", "Color");
    case EffectCategory::BlurSharpen: return QCoreApplication::translate("Effects", "Blur & Sharpen");
    case EffectCategory::Stylize: return QCoreApplication::translate("Effects", "Stylize");
    case EffectCategory::Overlay: return QCoreApplication::translate("Effects", "Overlay");
    case EffectCategory::Text: return QCoreApplication::translate("Effects", "Text");
    case EffectCategory::Composite: return QCoreApplication::translate("Effects", "Composite");
    case EffectCategory::Deep: return QCoreApplication::translate("Effects", "Deep");
    case EffectCategory::Transform:
        return QCoreApplication::translate("Effects", "Transform & Tracking");
    case EffectCategory::Motion: return QCoreApplication::translate("Effects", "Motion & Time");
    case EffectCategory::Mask: return QCoreApplication::translate("Effects", "Mask");
    case EffectCategory::Keying: return QCoreApplication::translate("Effects", "Keying");
    case EffectCategory::Transition: return QCoreApplication::translate("Effects", "Transition");
    case EffectCategory::Scene3D: return QCoreApplication::translate("Effects", "3D");
    case EffectCategory::Simulation: return QCoreApplication::translate("Effects", "Simulation");
    case EffectCategory::Plugin: return QCoreApplication::translate("Effects", "OpenFX");
    }
    return {};
}

QStringList alphaSettingNames() {
    const auto text = [](const char* name) { return QCoreApplication::translate("Effects", name); };
    return {text("Auto"), text("Premultiplied"), text("Straight")};
}

QString effectCategoryId(EffectCategory category) {
    switch (category) {
    case EffectCategory::Color: return QStringLiteral("color");
    case EffectCategory::BlurSharpen: return QStringLiteral("blur");
    case EffectCategory::Stylize: return QStringLiteral("stylize");
    case EffectCategory::Overlay: return QStringLiteral("overlay");
    case EffectCategory::Text: return QStringLiteral("text");
    case EffectCategory::Composite: return QStringLiteral("composite");
    case EffectCategory::Deep: return QStringLiteral("deep");
    case EffectCategory::Transform: return QStringLiteral("transform");
    case EffectCategory::Motion: return QStringLiteral("motion");
    case EffectCategory::Mask: return QStringLiteral("mask");
    case EffectCategory::Keying: return QStringLiteral("key");
    case EffectCategory::Transition: return QStringLiteral("transition");
    case EffectCategory::Scene3D: return QStringLiteral("scene3d");
    case EffectCategory::Simulation: return QStringLiteral("simulation");
    case EffectCategory::Plugin: return QStringLiteral("plugin");
    }
    return {};
}

const std::vector<EffectCategory>& effectCategories() {
    static const std::vector<EffectCategory> categories{
        EffectCategory::Color, EffectCategory::BlurSharpen, EffectCategory::Stylize,
        EffectCategory::Overlay, EffectCategory::Text, EffectCategory::Composite, EffectCategory::Deep, EffectCategory::Transform,
        EffectCategory::Motion, EffectCategory::Mask, EffectCategory::Keying, EffectCategory::Scene3D, EffectCategory::Simulation,
        EffectCategory::Plugin, EffectCategory::Transition};
    return categories;
}

std::vector<float> EffectDefinition::defaultValues() const {
    std::vector<float> values;
    for (const EffectParameter& parameter : parameters()) {
        if (parameter.kind == EffectParameter::Kind::Color) {
            values.insert(values.end(), parameter.defaultColor.begin(),
                          parameter.defaultColor.end());
        } else if (parameter.floatCount() > 0) {
            values.push_back(parameter.defaultValue);
        }
    }
    return values;
}

bool EffectDefinition::showsWords() const {
    const std::vector<EffectParameter> all = parameters();
    return std::any_of(all.begin(), all.end(), [](const EffectParameter& each) { return each.multiline || each.panel || each.words; });
}

QString EffectDefinition::defaultText() const {
    for (const EffectParameter& parameter : parameters()) {
        if (parameter.kind == EffectParameter::Kind::Text) {
            return parameter.defaultText;
        }
    }
    return {};
}

MathFrame EffectContext::mathFrame() const {
    MathFrame result;
    result.frame = static_cast<float>(sourceFrame);
    result.time = static_cast<float>(static_cast<double>(sourceFrame) / std::max(rate.framesPerSecond(), 1e-3));
    if (!pictureSize.isEmpty()) {
        result.width = static_cast<float>(pictureSize.width());
        result.height = static_cast<float>(pictureSize.height());
    }
    return result;
}

std::vector<float> EffectDefinition::completedValues(std::vector<float> values) const {
    std::size_t index = 0;
    for (const EffectParameter& parameter : parameters()) {
        for (int component = 0; component < parameter.floatCount(); ++component, ++index) {
            if (index >= values.size()) {
                values.push_back(parameter.kind == EffectParameter::Kind::Color
                                     ? parameter.defaultColor[static_cast<std::size_t>(component)]
                                     : parameter.missingValue.value_or(parameter.defaultValue));
            }
        }
    }
    return values;
}

std::vector<float> EffectDefinition::normalizedValues(const std::vector<float>& values) const {
    std::vector<float> result = completedValues(values);
    std::size_t index = 0;
    for (const EffectParameter& parameter : parameters()) {
        for (int component = 0; component < parameter.floatCount(); ++component, ++index) {
            float value = result[index];
            if (parameter.kind == EffectParameter::Kind::Choice) {
                const float last = static_cast<float>(std::max<qsizetype>(parameter.choices.size(), 1) - 1);
                value = std::clamp(std::round(value), 0.0F, last);
            } else {
                value = std::clamp(value, parameter.minimum, parameter.maximum);
            }
            result[index] = value;
        }
    }
    result.resize(index);
    return result;
}

EffectCatalog::EffectCatalog() {
    EffectLibrary::addColorEffects(*this);
    EffectLibrary::addBlurSharpenEffects(*this);
    EffectLibrary::addStylizeEffects(*this);
    EffectLibrary::addOverlayEffects(*this);
    EffectLibrary::addTextEffects(*this);
    EffectLibrary::addCreditEffects(*this);
    EffectLibrary::addCompositeEffects(*this);
    EffectLibrary::addChannelEffects(*this);
    EffectLibrary::addCryptomatteEffect(*this);
    EffectLibrary::addDeepEffects(*this);
    EffectLibrary::addTransformEffects(*this);
    EffectLibrary::addWarpEffects(*this);
    EffectLibrary::addDefocusEffects(*this);
    EffectLibrary::addMotionEffects(*this);
    EffectLibrary::addPaintEffects(*this);
    EffectLibrary::addPlanarEffects(*this);
    EffectLibrary::addMaskEffects(*this);
    EffectLibrary::addKeyingEffects(*this);
    EffectLibrary::addTransitionEffects(*this);
    EffectLibrary::addScene3DEffects(*this);
    EffectLibrary::addSimulationEffects(*this);
    EffectLibrary::addSubnetEffects(*this);
}

const EffectCatalog& EffectCatalog::instance() {
    static const EffectCatalog catalog;
    return catalog;
}

void EffectCatalog::add(std::unique_ptr<const EffectDefinition> effect) {
    if (effect && !find(effect->id())) {
        effects_.push_back(std::move(effect));
    }
}

namespace {
struct PublishedPlugins {
    std::vector<std::unique_ptr<const EffectDefinition>> nodes;
    int revision = 0;
};
std::atomic<const PublishedPlugins*> published{nullptr};
} // namespace

void EffectCatalog::publishPlugins(std::vector<std::unique_ptr<const EffectDefinition>> nodes) {
    // Older ones stay: graphs and threads may still hold a definition of them.
    static std::vector<std::unique_ptr<const PublishedPlugins>> all;
    all.push_back(std::make_unique<const PublishedPlugins>(PublishedPlugins{std::move(nodes), static_cast<int>(all.size()) + 1}));
    published.store(all.back().get(), std::memory_order_release);
}

int EffectCatalog::revision() noexcept {
    const PublishedPlugins* now = published.load(std::memory_order_acquire);
    return now ? now->revision : 0;
}

const EffectCatalog::Nodes& EffectCatalog::plugins() noexcept {
    static const Nodes none;
    const PublishedPlugins* now = published.load(std::memory_order_acquire);
    return now ? now->nodes : none;
}

std::vector<const EffectDefinition*> EffectCatalog::all() const {
    std::vector<const EffectDefinition*> result;
    for (const Nodes* nodes : {&effects_, &plugins()}) {
        for (const auto& effect : *nodes) {
            result.push_back(effect.get());
        }
    }
    return result;
}

const EffectDefinition* EffectCatalog::find(const QString& id) const {
    for (const Nodes* nodes : {&effects_, &plugins()}) {
        for (const auto& effect : *nodes) {
            if (effect->id() == id) {
                return effect.get();
            }
        }
    }
    return ClipLook::find(id);
}

std::vector<const EffectDefinition*> EffectCatalog::inCategory(EffectCategory category) const {
    std::vector<const EffectDefinition*> result = all();
    result.erase(std::remove_if(result.begin(), result.end(), [category](const EffectDefinition* each) { return each->category() != category; }), result.end());
    return result;
}

EffectPort EffectDefinition::InputList::at(int slot) const {
    EffectPort made = port;
    made.index = first + slot;
    made.label = port.label.arg(number + slot);
    return made;
}
const EffectDefinition::InputList& EffectDefinition::inputList() const {
    static const InputList none;
    return none;
}

std::vector<OfxFrameInput> EffectDefinition::pluginFrames(const OfxRecipe&) const { return {}; }

std::vector<EffectPort> EffectDefinition::inputPorts() const {
    return {{EffectPorts::Main, QCoreApplication::translate("Effects", "Input"),
             EffectStream::Image, true},
            {EffectPorts::Mask, QCoreApplication::translate("Effects", "Mask"),
             EffectStream::Mask, false}};
}

bool EffectDefinition::hasPort(int index) const {
    return port(index).has_value();
}

std::optional<EffectPort> EffectDefinition::port(int index) const {
    for (const EffectPort& candidate : inputPorts()) {
        if (candidate.index == index) {
            return candidate;
        }
    }
    return std::nullopt;
}

std::vector<const EffectDefinition*> EffectCatalog::producersOf(EffectStream stream) const {
    std::vector<const EffectDefinition*> result = all();
    result.erase(std::remove_if(result.begin(), result.end(), [stream](const EffectDefinition* each) { return each->outputStream() != stream; }), result.end());
    return result;
}

namespace {

QString hintText(const char* text) {
    return QCoreApplication::translate("Effects", text);
}

QString namesOf(const std::vector<const EffectDefinition*>& definitions) {
    QStringList names;
    for (const EffectDefinition* definition : definitions) {
        names << definition->name();
    }
    return names.join(QStringLiteral(", "));
}

// What never goes into a picture or mask port.
QString rejectedData() {
    return hintText("Rejected: curves, motion, 3D scenes and camera tracks.");
}

} // namespace

QString EffectCatalog::portHint(const EffectPort& port) const {
    QString body;
    switch (port.stream) {
    case EffectStream::Mask:
        body = hintText("Mask (yellow): where its alpha is 1 the node acts, where it is 0 not. Takes a mask node (%1) "
                        "or any picture, through its alpha: Media In, a media node, every effect, Merge, Render 3D. "
                        "Sources with alpha: ProRes 4444 and FFV1 with alpha, stills with alpha (PNG, TIFF, EXR), "
                        "Render 3D with a transparent background, the mask nodes; every other source is opaque and "
                        "masks nothing.")
                   .arg(namesOf(producersOf(EffectStream::Mask))) +
               QLatin1Char(' ') + rejectedData();
        break;
    case EffectStream::Image:
        body = hintText("Picture: Media In, a media node, any effect, Merge or Render 3D; a mask works as a "
                        "picture too.") +
               QLatin1Char(' ') + rejectedData();
        break;
    case EffectStream::Deep:
        body = hintText("Deep picture (blue): %1, or Render 3D with every surface it sees. Any other picture counts as "
                        "one sample per pixel at its layer depth.Z.")
                   .arg(namesOf(producersOf(EffectStream::Deep))) +
               QLatin1Char(' ') + rejectedData();
        break;
    case EffectStream::Curve:
        body = hintText("Curve (green): only %1.").arg(namesOf(producersOf(EffectStream::Curve)));
        break;
    case EffectStream::Transform:
        body = hintText("Motion (violet): only %1.").arg(namesOf(producersOf(EffectStream::Transform)));
        break;
    case EffectStream::CameraTrack:
        body = hintText("Camera track (pink): only %1. Pictures, masks and other data are rejected.")
                   .arg(namesOf(producersOf(EffectStream::CameraTrack)));
        break;
    case EffectStream::Particles:
    case EffectStream::Volume:
    case EffectStream::Rigid:
    case EffectStream::Liquid:
    case EffectStream::Deformable:
    case EffectStream::Field:
        body = (port.stream == EffectStream::Particles ? hintText("Particles (orange): only %1.")
                : port.stream == EffectStream::Volume  ? hintText("Volume (teal): only %1.")
                : port.stream == EffectStream::Rigid   ? hintText("Rigid bodies (brown): only %1.")
                : port.stream == EffectStream::Liquid  ? hintText("Liquid (light blue): only %1.")
                : port.stream == EffectStream::Field   ? hintText("Field (olive): only %1.")
                                                       : hintText("Deformables (rose): only %1."))
                   .arg(namesOf(producersOf(port.stream)));
        break;
    case EffectStream::Scene: {
        std::vector<const EffectDefinition*> sources;
        for (const auto& effect : effects_) {
            const std::optional<SceneOp> op = effect->sceneOp();
            const bool simulated = effect->simulationOp() && effect->outputStream() == EffectStream::Scene && !port.accepts;
            if (simulated || (op && (port.accepts ? *op == *port.accepts : !isSceneManager(*op)))) {
                sources.push_back(effect.get());
            }
        }
        body = port.accepts ? hintText("Takes only %1.").arg(namesOf(sources))
                            : hintText("3D scene: %1.").arg(namesOf(sources));
        break;
    }
    }
    if (port.derived) {
        body += QLatin1Char(' ') + hintText("Open: made from the picture itself. For parts of the screen that are covered in "
                                              "every frame, connect a clean reference picture here: the empty screen, as a "
                                              "still or a video, framed like the shot.");
    }
    switch (port.stream == EffectStream::Mask ? port.index : -1) {
    case EffectPorts::Garbage:
        body = hintText("Garbage matte: cuts away where its alpha is 1, before anything else counts.") + QLatin1Char(' ') + body;
        break;
    case EffectPorts::Holdout:
        body = hintText("Holdout matte: stays opaque where its alpha is 1.") + QLatin1Char(' ') + body;
        break;
    case EffectPorts::Core:
        body = hintText("Core matte: a hard key for the solid inside; the edge comes from this keyer.") + QLatin1Char(' ') + body;
        break;
    default: break;
    }
    const QString need = port.required ? hintText("required") : hintText("optional");
    return QStringLiteral("%1 (%2): %3").arg(port.label, need, body);
}

QString EffectCatalog::outputHint(EffectStream stream) const {
    switch (stream) {
    case EffectStream::Image:
        return hintText("Picture out: into picture ports, into yellow Mask ports (through its alpha) and Media Out.");
    case EffectStream::Mask:
        return hintText("Mask out (yellow): into Mask ports; as a picture also into picture ports.");
    case EffectStream::Deep:
        return hintText("Deep picture out (blue): into deep ports with every sample; into picture ports, mask ports and "
                        "Media Out as a camera sees it, with the layer depth.Z.");
    case EffectStream::Scene:
        return hintText("3D scene out: into Scene ports (Render 3D, Merge 3D, Transform 3D, a manager slot).");
    case EffectStream::Curve:
    case EffectStream::Transform:
    case EffectStream::CameraTrack:
    case EffectStream::Particles:
    case EffectStream::Volume:
    case EffectStream::Rigid:
    case EffectStream::Liquid:
    case EffectStream::Deformable:
    case EffectStream::Field: {
        QStringList targets;
        for (const auto& effect : effects_) {
            for (const EffectPort& port : effect->inputPorts()) {
                if (port.stream == stream) {
                    targets << QStringLiteral("%1 (%2)").arg(effect->name(), port.label);
                }
            }
        }
        return hintText("Data out: only into %1; every other port rejects it.").arg(targets.join(QStringLiteral(", ")));
    }
    }
    return {};
}
