#include "OfxInstance.h"

#include "OfxBinary.h"
#include "OfxObjects.h"

#include "backend/Concurrency/Parallel.h"
#include "backend/OpenFx/OfxRecipe.h"

#include <QCoreApplication>
#include <QHash>
#include <QScopeGuard>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace {

constexpr const char* OutputClip = kOfxImageEffectOutputClipName;

QString text(const char* source) { return QCoreApplication::translate("OpenFx", source); }
bool done(OfxStatus status) { return status == kOfxStatOK || status == kOfxStatReplyDefault; }

OfxStatus act(OfxPlugin* plugin, const char* action, OfxEffect* effect, OfxProperties* in = nullptr, OfxProperties* out = nullptr) {
    return plugin->mainEntry(action, effect ? effect->handle() : nullptr, in ? in->handle() : nullptr, out ? out->handle() : nullptr);
}

// --- Describing -------------------------------------------------------------

void prepareDescription(OfxEffect* effect, const QString& file, const OfxPlugin& plugin) {
    OfxProperties& p = effect->properties;
    p.set(kOfxPropType, kOfxTypeImageEffect);
    for (const char* name : {kOfxPropLabel, kOfxPropShortLabel, kOfxPropLongLabel}) {
        p.set(name, plugin.pluginIdentifier);
    }
    p.set(kOfxPropVersion, {static_cast<int>(plugin.pluginVersionMajor), static_cast<int>(plugin.pluginVersionMinor)});
    p.set(kOfxPropVersionLabel, "");
    p.set(kOfxPropPluginDescription, "");
    p.setEmpty(kOfxImageEffectPropSupportedContexts);
    p.setEmpty(kOfxImageEffectPropSupportedPixelDepths);
    p.set(kOfxImageEffectPluginPropGrouping, "");
    p.set(kOfxImageEffectPluginPropSingleInstance, 0);
    p.set(kOfxImageEffectPluginRenderThreadSafety, kOfxImageEffectRenderInstanceSafe);
    p.set(kOfxImageEffectPluginPropHostFrameThreading, 0);
    p.set(kOfxImageEffectPluginPropOverlayInteractV1, static_cast<void*>(nullptr));
    p.set(kOfxImageEffectPropSupportsMultiResolution, 1);
    p.set(kOfxImageEffectPropSupportsTiles, 1);
    p.set(kOfxImageEffectPropTemporalClipAccess, 0);
    p.set(kOfxImageEffectPluginPropFieldRenderTwiceAlways, 1);
    p.set(kOfxImageEffectPropSupportsMultipleClipDepths, 0);
    p.set(kOfxImageEffectPropSupportsMultipleClipPARs, 0);
    p.setEmpty(kOfxImageEffectPropClipPreferencesSlaveParam);
    p.set(kOfxPluginPropFilePath, file.toUtf8().constData()); // of the bundle
}

QString bundleOf(const QString& file) {
    const qsizetype end = file.indexOf(QLatin1String(".ofx.bundle"), 0, Qt::CaseInsensitive);
    return end < 0 ? file : file.left(end + 11);
}

QString labelOf(const OfxProperties& properties) {
    for (const char* name : {kOfxPropLabel, kOfxPropShortLabel, kOfxPropLongLabel, kOfxPropName}) {
        if (const std::string label = properties.text(name); !label.empty()) {
            return QString::fromStdString(label);
        }
    }
    return {};
}

// The best it offers: with a picture to work on if it can.
std::string contextOf(const OfxProperties& properties) {
    for (const char* context : {kOfxImageEffectContextFilter, kOfxImageEffectContextGeneral, kOfxImageEffectContextGenerator, kOfxImageEffectContextTransition}) {
        if (properties.holds(kOfxImageEffectPropSupportedContexts, context)) {
            return context;
        }
    }
    return {};
}

const char* depthOf(const OfxProperties& properties) {
    for (const char* depth : {kOfxBitDepthFloat, kOfxBitDepthShort, kOfxBitDepthByte}) {
        if (properties.holds(kOfxImageEffectPropSupportedPixelDepths, depth)) {
            return depth;
        }
    }
    return nullptr;
}

const char* componentsOf(const OfxClip& clip) {
    const bool mask = clip.properties.integer(kOfxImageClipPropIsMask) != 0;
    if (mask && clip.properties.holds(kOfxImageEffectPropSupportedComponents, kOfxImageComponentAlpha)) {
        return kOfxImageComponentAlpha;
    }
    for (const char* components : {kOfxImageComponentRGBA, kOfxImageComponentRGB, kOfxImageComponentAlpha}) {
        if (clip.properties.holds(kOfxImageEffectPropSupportedComponents, components)) {
            return components;
        }
    }
    return clip.properties.count(kOfxImageEffectPropSupportedComponents) == 0 ? kOfxImageComponentRGBA : nullptr;
}

bool describe(OfxPlugin* plugin, const QString& file, std::string* context, OfxEffect* described, QString* refusal) {
    OfxEffect first;
    prepareDescription(&first, bundleOf(file), *plugin);
    if (const OfxStatus status = act(plugin, kOfxActionDescribe, &first); !done(status)) {
        *refusal = text("The plugin does not describe itself (%1).").arg(status);
        return false;
    }
    *context = context->empty() ? contextOf(first.properties) : *context;
    if (context->empty()) {
        *refusal = text("The plugin is for a use this program does not offer.");
        return false;
    }
    described->inherit(first);
    OfxProperties in;
    in.set(kOfxImageEffectPropContext, context->c_str());
    if (const OfxStatus status = act(plugin, kOfxImageEffectActionDescribeInContext, described, &in); !done(status)) {
        *refusal = text("The plugin does not describe itself (%1).").arg(status);
        return false;
    }
    if (!depthOf(described->properties)) {
        *refusal = text("The plugin has no pixel format in common with this program.");
    } else if (OfxClip* output = described->clip(OutputClip); !output || !componentsOf(*output)) {
        *refusal = text("The plugin does not put out a picture.");
    }
    return refusal->isEmpty();
}

using Kind = OfxParameterInfo::Kind;
using Unit = OfxParameterInfo::Unit;

// How the values of a place are measured; its default may be a share of the picture.
std::array<Unit, 4> unitsOf(const OfxProperties& properties) {
    const std::string type = properties.text(kOfxParamPropDoubleType);
    if (type == kOfxParamDoubleTypeX || type == kOfxParamDoubleTypeXAbsolute) return {Unit::Width};
    if (type == kOfxParamDoubleTypeY || type == kOfxParamDoubleTypeYAbsolute) return {Unit::Height};
    if (type == kOfxParamDoubleTypeXY || type == kOfxParamDoubleTypeXYAbsolute) return {Unit::Width, Unit::Height};
    return {};
}

// Null for what no user sets.
bool isShown(const OfxParameter& parameter) {
    return (OfxParameter::dimensionOf(parameter.type) > 0 || parameter.type == kOfxParamTypeString) && parameter.properties.integer(kOfxParamPropSecret) == 0 &&
           parameter.properties.text(kOfxParamPropStringMode) != kOfxParamStringIsLabel;
}

OfxParameterInfo infoOf(const OfxParameter& parameter, const QHash<QString, QString>& groups) {
    // Sizes of pictures are not known here: absolute places are those in Full HD.
    constexpr double Width = 1920.0;
    constexpr double Height = 1080.0;
    constexpr double Most = 1.0e6; // floats of a node still count whole steps there
    const OfxProperties& p = parameter.properties;
    OfxParameterInfo info;
    info.name = parameter.name;
    info.label = labelOf(p);
    info.hint = QString::fromStdString(p.text(kOfxParamPropHint));
    info.group = groups.value(QString::fromStdString(p.text(kOfxParamPropParent)));
    info.animates = p.integer(kOfxParamPropAnimates, 0, 1) != 0;
    if (parameter.type == kOfxParamTypeString) {
        const std::string mode = p.text(kOfxParamPropStringMode);
        info.kind = mode == kOfxParamStringIsFilePath ? Kind::File : Kind::String;
        info.multiline = mode == kOfxParamStringIsMultiLine || mode == kOfxParamStringIsRichTextFormat;
        info.text = QString::fromStdString(p.text(kOfxParamPropDefault));
        info.dimension = 0;
        return info;
    }
    info.dimension = OfxParameter::dimensionOf(parameter.type);
    info.kind = parameter.type == kOfxParamTypeBoolean  ? Kind::Boolean
                : parameter.type == kOfxParamTypeChoice ? Kind::Choice
                : parameter.type == kOfxParamTypeRGB || parameter.type == kOfxParamTypeRGBA ? Kind::Color
                : OfxParameter::isWhole(parameter.type) ? Kind::Integer : Kind::Double;
    if (info.kind == Kind::Choice) {
        for (int option = 0; option < p.count(kOfxParamPropChoiceOption); ++option) {
            info.choices.append(QString::fromStdString(p.text(kOfxParamPropChoiceOption, option)));
        }
    }
    info.units = info.kind == Kind::Double ? unitsOf(p) : std::array<Unit, 4>{};
    const bool share = p.text(kOfxParamPropDefaultCoordinateSystem) == kOfxParamCoordinatesNormalised;
    for (int index = 0; index < info.dimension; ++index) {
        const auto at = static_cast<std::size_t>(index);
        const double size = info.units[at] == Unit::Width ? Width : info.units[at] == Unit::Height ? Height : 1.0;
        const auto limited = [&](const char* name, double otherwise) {
            const double value = p.number(name, index, otherwise);
            const double most = size > 1.0 ? 100.0 : Most;
            return std::isfinite(value) ? std::clamp(value / size, -most, most) : otherwise;
        };
        info.parts[at] = QString::fromStdString(p.text(kOfxParamPropDimensionLabel, index));
        info.minimum[at] = limited(kOfxParamPropMin, -Most);
        info.maximum[at] = limited(kOfxParamPropMax, Most);
        info.value[at] = std::clamp(p.number(kOfxParamPropDefault, index) / (share ? 1.0 : size), info.minimum[at], info.maximum[at]);
        info.shownMinimum[at] = std::max(info.minimum[at], limited(kOfxParamPropDisplayMin, info.minimum[at]));
        info.shownMaximum[at] = std::min(info.maximum[at], limited(kOfxParamPropDisplayMax, info.maximum[at]));
    }
    info.step = info.units[0] == Unit::Plain ? p.number(kOfxParamPropIncrement) : 0.0;
    info.decimals = info.kind == Kind::Integer ? 0 : info.units[0] == Unit::Plain ? std::clamp(p.integer(kOfxParamPropDigits, 0, 2), 0, 5) : 4;
    return info;
}

OfxPluginInfo infoOf(OfxPlugin* plugin, const QString& file) {
    OfxPluginInfo info;
    info.file = file;
    info.id = plugin->pluginIdentifier;
    info.major = static_cast<int>(plugin->pluginVersionMajor);
    info.minor = static_cast<int>(plugin->pluginVersionMinor);
    info.label = QString::fromStdString(info.id);
    OfxEffect effect;
    if (!describe(plugin, file, &info.context, &effect, &info.refusal)) {
        return info;
    }
    info.label = labelOf(effect.properties);
    info.temporal = effect.properties.integer(kOfxImageEffectPropTemporalClipAccess) != 0;
    info.group = QString::fromStdString(effect.properties.text(kOfxImageEffectPluginPropGrouping));
    info.description = QString::fromStdString(effect.properties.text(kOfxPropPluginDescription));
    for (const OfxClip& clip : effect.clips) {
        if (clip.name != OutputClip) {
            const bool mask = clip.properties.integer(kOfxImageClipPropIsMask) != 0;
            info.clips.push_back({clip.name, labelOf(clip.properties), mask || clip.properties.integer(kOfxImageClipPropOptional) != 0, mask});
        }
    }
    QHash<QString, QString> groups;
    for (const OfxParameter& parameter : effect.parameters) {
        if (parameter.type == kOfxParamTypeGroup) {
            groups.insert(QString::fromStdString(parameter.name), labelOf(parameter.properties));
        }
    }
    for (const OfxParameter& parameter : effect.parameters) {
        if (isShown(parameter)) {
            info.parameters.push_back(infoOf(parameter, groups));
        }
    }
    return info;
}

// --- Pictures in other formats ------------------------------------------------

int channelsOf(std::string_view components) { return components == kOfxImageComponentRGBA ? 4 : components == kOfxImageComponentRGB ? 3 : 1; }
int bytesOf(std::string_view depth) { return depth == kOfxBitDepthFloat ? 4 : depth == kOfxBitDepthShort ? 2 : 1; }

template <typename Whole>
Whole wholeOf(float value) {
    constexpr float Most = sizeof(Whole) == 2 ? 65535.0F : 255.0F;
    return static_cast<Whole>(value > 0.0F ? std::min(value, 1.0F) * Most + 0.5F : 0.0F); // NaN: 0
}

// A row of RGBA floats into (`out`) or out of a row of a plugin.
template <typename Sample>
void copyRow(float* rgba, Sample* samples, int width, int channels, bool out) {
    constexpr float Scale = std::is_same_v<Sample, float> ? 1.0F : sizeof(Sample) == 2 ? 1.0F / 65535.0F : 1.0F / 255.0F;
    for (int x = 0; x < width; ++x, rgba += 4, samples += channels) {
        if (out) {
            for (int channel = 0; channel < channels; ++channel) {
                const float value = rgba[channels == 1 ? 3 : channel];
                if constexpr (std::is_same_v<Sample, float>) {
                    samples[channel] = value;
                } else {
                    samples[channel] = wholeOf<Sample>(value);
                }
            }
        } else if (channels == 1) {
            rgba[0] = rgba[1] = rgba[2] = rgba[3] = static_cast<float>(samples[0]) * Scale;
        } else {
            rgba[3] = 1.0F;
            for (int channel = 0; channel < channels; ++channel) {
                rgba[channel] = static_cast<float>(samples[channel]) * Scale;
            }
        }
    }
}

} // namespace

struct OfxInstance::State {
    std::shared_ptr<const OfxPluginInfo> info;
    std::shared_ptr<OfxBinary> binary;
    OfxPlugin* plugin = nullptr;
    OfxEffect effect;
    bool created = false;
    std::vector<OfxParameter*> parameters; // by info->parameters
    std::vector<OfxClip*> clips;           // by info->clips
    OfxClip* output = nullptr;
    std::string depth;
    bool strips = false; // several parts of a picture at once
    std::vector<std::vector<std::byte>> converted; // per clip, the output, the other frames

    void prepare(const OfxRecipe& recipe, double width, double height, double scale);
    bool setValues(const OfxRecipe& recipe, double width, double height, QString* error);
    OfxPicture view(const OfxPixels& pixels, const std::string& components, std::vector<std::byte>* buffer, bool filled) const;
    void takeBack(const OfxPixels& pixels) const;
};

OfxInstance::OfxInstance(std::unique_ptr<State> state) : state_(std::move(state)) {}

OfxInstance::~OfxInstance() {
    if (state_->created) {
        act(state_->plugin, kOfxActionDestroyInstance, &state_->effect);
    }
}

std::unique_ptr<OfxInstance> OfxInstance::create(std::shared_ptr<const OfxPluginInfo> info, QString* error) {
    auto state = std::make_unique<State>();
    state->info = std::move(info);
    state->binary = OfxBinary::load(state->info->file, error);
    state->plugin = state->binary ? state->binary->start(state->info->id, state->info->major, error) : nullptr;
    OfxEffect described;
    std::string context = state->info->context;
    QString refusal;
    if (!state->plugin || !describe(state->plugin, state->info->file, &context, &described, &refusal)) {
        *error = refusal.isEmpty() ? *error : refusal;
        return nullptr;
    }
    OfxEffect& effect = state->effect;
    effect.inherit(described);
    effect.properties.set(kOfxPropType, kOfxTypeImageEffectInstance);
    effect.properties.set(kOfxImageEffectPropContext, context.c_str());
    effect.properties.set(kOfxPropInstanceData, static_cast<void*>(nullptr));
    effect.properties.set(kOfxImageEffectPropProjectSize, {1920.0, 1080.0});
    effect.properties.set(kOfxImageEffectPropProjectOffset, {0.0, 0.0});
    effect.properties.set(kOfxImageEffectPropProjectExtent, {1920.0, 1080.0});
    effect.properties.set(kOfxImageEffectPropProjectPixelAspectRatio, 1.0);
    effect.properties.set(kOfxImageEffectInstancePropEffectDuration, 1.0);
    effect.properties.set(kOfxImageEffectInstancePropSequentialRender, 0);
    effect.properties.set(kOfxImageEffectPropFrameRate, 25.0);
    effect.properties.set(kOfxPropIsInteractive, 0);
    effect.parameterProperties.set(kOfxPropParamSetNeedsSyncing, 0);
    state->depth = depthOf(effect.properties);
    for (OfxParameter& parameter : effect.parameters) {
        parameter.properties.set(kOfxPropType, kOfxTypeParameterInstance);
        for (int index = 0; index < OfxParameter::dimensionOf(parameter.type); ++index) {
            parameter.value[static_cast<std::size_t>(index)] = parameter.properties.number(kOfxParamPropDefault, index);
        }
        if (OfxParameter::isText(parameter.type)) {
            parameter.text = parameter.properties.text(kOfxParamPropDefault);
        }
        if (parameter.properties.text(kOfxParamPropDefaultCoordinateSystem) == kOfxParamCoordinatesNormalised) {
            const std::array<Unit, 4> units = unitsOf(parameter.properties);
            for (std::size_t index = 0; index < units.size(); ++index) {
                parameter.value[index] *= units[index] == Unit::Width ? 1920.0 : units[index] == Unit::Height ? 1080.0 : 1.0;
            }
        }
    }
    for (OfxClip& clip : effect.clips) {
        const char* components = componentsOf(clip);
        OfxProperties& p = clip.properties;
        p.set(kOfxPropEffectInstance, static_cast<void*>(&effect));
        for (const char* name : {kOfxImageEffectPropComponents, kOfxImageClipPropUnmappedComponents}) {
            p.set(name, components ? components : kOfxImageComponentNone);
        }
        for (const char* name : {kOfxImageEffectPropPixelDepth, kOfxImageClipPropUnmappedPixelDepth}) {
            p.set(name, state->depth.c_str());
        }
        p.set(kOfxImageEffectPropPreMultiplication, kOfxImageUnPreMultiplied);
        p.set(kOfxImagePropPixelAspectRatio, 1.0);
        for (const char* name : {kOfxImageEffectPropFrameRate, kOfxImageEffectPropUnmappedFrameRate}) {
            p.set(name, 25.0);
        }
        for (const char* name : {kOfxImageEffectPropFrameRange, kOfxImageEffectPropUnmappedFrameRange}) {
            p.set(name, {0.0, 1.0});
        }
        p.set(kOfxImageClipPropFieldOrder, kOfxImageFieldNone);
        p.set(kOfxImageClipPropConnected, clip.name == OutputClip ? 1 : 0);
        p.set(kOfxImageClipPropContinuousSamples, 0);
    }
    state->output = effect.clip(OutputClip);
    for (const OfxClipInfo& clip : state->info->clips) {
        state->clips.push_back(effect.clip(clip.name));
    }
    for (const OfxParameterInfo& parameter : state->info->parameters) {
        state->parameters.push_back(effect.parameter(parameter.name));
    }
    state->converted.resize(state->clips.size() + 1);
    state->strips = effect.properties.text(kOfxImageEffectPluginRenderThreadSafety) == kOfxImageEffectRenderFullySafe &&
                    effect.properties.integer(kOfxImageEffectPluginPropHostFrameThreading) != 0 && effect.properties.integer(kOfxImageEffectPropSupportsTiles) != 0;
    if (const OfxStatus status = act(state->plugin, kOfxActionCreateInstance, &effect); !done(status)) {
        *error = effect.message.empty() ? text("%1 cannot be started (%2).").arg(state->info->label).arg(status) : QString::fromStdString(effect.message);
        return nullptr;
    }
    state->created = true;
    return std::unique_ptr<OfxInstance>(new OfxInstance(std::move(state)));
}

// The plugin is told of every value that is another one now, as if it had been edited.
bool OfxInstance::State::setValues(const OfxRecipe& recipe, double width, double height, QString* error) {
    std::vector<OfxParameter*> changed;
    std::size_t at = 0;
    std::size_t words = 0;
    for (std::size_t index = 0; index < parameters.size(); ++index) {
        const OfxParameterInfo& known = info->parameters[index];
        OfxParameter* parameter = parameters[index];
        std::array<double, 4> value{};
        std::string string;
        if (known.isText()) {
            string = words < recipe.texts.size() ? recipe.texts[words] : std::string();
            ++words;
        } else {
            for (std::size_t part = 0; part < static_cast<std::size_t>(known.dimension); ++part, ++at) {
                const double size = known.units[part] == Unit::Width ? width : known.units[part] == Unit::Height ? height : 1.0;
                value[part] = at < recipe.values.size() ? recipe.values[at] * size : 0.0;
            }
        }
        if (!parameter) {
            *error = text("%1 has changed since it was read.").arg(info->label);
            return false;
        }
        if (known.isText() ? parameter->text != string : parameter->value != value) {
            parameter->value = value;
            parameter->text = std::move(string);
            changed.push_back(parameter);
        }
    }
    if (changed.empty()) {
        return true;
    }
    OfxProperties in;
    in.set(kOfxPropChangeReason, kOfxChangeUserEdited);
    act(plugin, kOfxActionBeginInstanceChanged, &effect, &in);
    in.set(kOfxPropType, kOfxTypeParameter);
    in.set(kOfxPropTime, effect.time);
    in.set(kOfxImageEffectPropRenderScale, {effect.scale, effect.scale});
    for (const OfxParameter* parameter : changed) {
        in.set(kOfxPropName, parameter->name.c_str());
        act(plugin, kOfxActionInstanceChanged, &effect, &in);
    }
    OfxProperties end;
    end.set(kOfxPropChangeReason, kOfxChangeUserEdited);
    act(plugin, kOfxActionEndInstanceChanged, &effect, &end);
    return true;
}

// Floats with four channels are read where they are, others are copied into `buffer`.
OfxPicture OfxInstance::State::view(const OfxPixels& pixels, const std::string& components, std::vector<std::byte>* buffer, bool filled) const {
    OfxPicture picture;
    picture.width = pixels.width;
    picture.height = pixels.height;
    picture.depth = depth;
    picture.components = components;
    const int channels = channelsOf(components);
    const auto width = static_cast<std::size_t>(pixels.width);
    const std::size_t row = width * static_cast<std::size_t>(channels * bytesOf(depth));
    auto* top = reinterpret_cast<std::byte*>(pixels.data);
    if (channels != 4 || depth != kOfxBitDepthFloat) {
        buffer->resize(row * static_cast<std::size_t>(pixels.height));
        top = buffer->data();
        parallelFor(filled ? pixels.height : 0, [&](int from, int to) {
            for (int y = from; y < to; ++y) {
                float* rgba = pixels.data + static_cast<std::size_t>(y) * width * 4;
                std::byte* samples = top + static_cast<std::size_t>(y) * row;
                if (depth == kOfxBitDepthFloat) {
                    copyRow(rgba, reinterpret_cast<float*>(samples), pixels.width, channels, true);
                } else if (depth == kOfxBitDepthShort) {
                    copyRow(rgba, reinterpret_cast<std::uint16_t*>(samples), pixels.width, channels, true);
                } else {
                    copyRow(rgba, reinterpret_cast<std::uint8_t*>(samples), pixels.width, channels, true);
                }
            }
        });
    }
    picture.bottom = top + row * static_cast<std::size_t>(pixels.height - 1);
    picture.rowBytes = -static_cast<int>(row);
    return picture;
}

void OfxInstance::State::takeBack(const OfxPixels& pixels) const {
    const OfxPicture& from = output->picture;
    const int channels = channelsOf(from.components);
    const bool premultiplied = from.premultiplied && channels == 4;
    const bool copied = from.depth != kOfxBitDepthFloat || channels != 4;
    parallelFor(copied || premultiplied ? pixels.height : 0, [&](int first, int last) {
        for (int y = first; y < last; ++y) {
            float* rgba = pixels.data + static_cast<std::size_t>(y) * static_cast<std::size_t>(pixels.width) * 4;
            std::byte* samples = static_cast<std::byte*>(from.bottom) + static_cast<std::ptrdiff_t>(pixels.height - 1 - y) * from.rowBytes;
            if (!copied) {
                // in place
            } else if (from.depth == kOfxBitDepthFloat) {
                copyRow(rgba, reinterpret_cast<float*>(samples), pixels.width, channels, false);
            } else if (from.depth == kOfxBitDepthShort) {
                copyRow(rgba, reinterpret_cast<std::uint16_t*>(samples), pixels.width, channels, false);
            } else {
                copyRow(rgba, reinterpret_cast<std::uint8_t*>(samples), pixels.width, channels, false);
            }
            for (int x = 0; premultiplied && x < pixels.width; ++x, rgba += 4) {
                if (rgba[3] > 0.0F) {
                    for (int channel = 0; channel < 3; ++channel) {
                        rgba[channel] /= rgba[3];
                    }
                }
            }
        }
    });
}

// Where and when it is.
void OfxInstance::State::prepare(const OfxRecipe& recipe, double width, double height, double scale) {
    effect.scale = scale;
    effect.time = recipe.frame;
    effect.first = recipe.first;
    effect.frames = recipe.frames;
    effect.message.clear();
    effect.properties.set(kOfxImageEffectPropProjectSize, {width, height});
    effect.properties.set(kOfxImageEffectPropProjectExtent, {width, height});
    effect.properties.set(kOfxImageEffectInstancePropEffectDuration, recipe.frames);
    effect.properties.set(kOfxImageEffectPropFrameRate, recipe.rate);
    for (std::size_t index = 0; index < clips.size(); ++index) {
        if (OfxClip* clip = clips[index]) {
            clip->properties.set(kOfxImageClipPropConnected, index < recipe.clips.size() && recipe.clips[index] >= 0 ? 1 : 0);
            clip->properties.set(kOfxImageEffectPropFrameRate, recipe.rate);
            clip->properties.set(kOfxImageEffectPropFrameRange, {recipe.first, recipe.first + std::max(0.0, recipe.frames - 1.0)});
        }
    }
}

std::vector<OfxFrameInput> OfxInstance::framesNeeded(const OfxRecipe& recipe, std::size_t most) {
    State& s = *state_;
    const double width = recipe.width > 0.0 ? recipe.width : 1920.0;
    const double height = recipe.height > 0.0 ? recipe.height : 1080.0;
    s.prepare(recipe, width, height, 1.0);
    QString error;
    if (!s.setValues(recipe, width, height, &error)) {
        return {};
    }
    constexpr const char* Range = "OfxImageClipPropFrameRange_";
    OfxProperties in;
    in.set(kOfxPropTime, recipe.frame);
    OfxProperties out;
    for (const OfxClipInfo& clip : s.info->clips) {
        out.set(Range + clip.name, {recipe.frame, recipe.frame});
    }
    std::vector<OfxFrameInput> wishes;
    if (act(s.plugin, kOfxImageEffectActionGetFramesNeeded, &s.effect, &in, &out) != kOfxStatOK) {
        return wishes; // the frame it renders
    }
    constexpr double Farthest = 1000.0; // a plugin that wants all frames gets the nearest
    for (std::size_t clip = 0; clip < s.info->clips.size(); ++clip) {
        const std::string name = Range + s.info->clips[clip].name;
        for (int range = 0; clip < recipe.clips.size() && recipe.clips[clip] >= 0 && range + 1 < out.count(name); range += 2) {
            const double from = std::max(out.number(name, range) - recipe.frame, -Farthest);
            const double to = std::min(out.number(name, range + 1) - recipe.frame, Farthest);
            for (int offset = static_cast<int>(std::floor(from)); offset <= static_cast<int>(std::ceil(to)); ++offset) {
                const bool known = std::any_of(wishes.begin(), wishes.end(), [&](const OfxFrameInput& wish) {
                    return wish.clip == static_cast<int>(clip) && wish.offset == offset;
                });
                if (offset != 0 && !known) {
                    wishes.push_back({static_cast<int>(clip), offset});
                }
            }
        }
    }
    std::stable_sort(wishes.begin(), wishes.end(), [](const OfxFrameInput& a, const OfxFrameInput& b) { return std::abs(a.offset) < std::abs(b.offset); });
    wishes.resize(std::min(wishes.size(), most));
    return wishes;
}

bool OfxInstance::render(const OfxRecipe& recipe, const std::vector<OfxPixels>& inputs, const std::vector<OfxPixels>& others, const OfxPixels& output,
                         const std::atomic<bool>& cancelled, QString* error) {
    State& s = *state_;
    OfxEffect& effect = s.effect;
    const double width = recipe.width > 0.0 ? recipe.width : output.width;
    const double height = recipe.height > 0.0 ? recipe.height : output.height;
    s.prepare(recipe, width, height, output.width / width);
    effect.aborted.store(cancelled.load());
    const auto failed = [&](const QString& reason) {
        const std::lock_guard<std::mutex> lock(effect.mutex);
        *error = QStringLiteral("%1: %2").arg(s.info->label, effect.message.empty() ? reason : QString::fromStdString(effect.message));
        return false;
    };
    // What is connected, and that it is.
    for (std::size_t index = 0; index < s.clips.size(); ++index) {
        OfxClip* clip = s.clips[index];
        const bool there = clip && index < inputs.size() && inputs[index].data;
        if (!there && !s.info->clips[index].optional) {
            return failed(text("nothing is connected to %1.").arg(s.info->clips[index].label));
        }
        if (clip) {
            clip->properties.set(kOfxImageClipPropConnected, there ? 1 : 0);
            clip->picture = there ? s.view(inputs[index], clip->properties.text(kOfxImageEffectPropComponents), &s.converted[index], true) : OfxPicture();
            clip->picture.identity = there ? std::to_string(recipe.hash) + '.' + std::to_string(index) : std::string();
        }
    }
    const std::size_t behind = s.clips.size() + 1; // the output has one, too
    s.converted.resize(behind + others.size());
    for (std::size_t index = 0; index < others.size() && index < recipe.others.size(); ++index) {
        const OfxFrameInput& other = recipe.others[index];
        OfxClip* clip = s.clips[static_cast<std::size_t>(other.clip)];
        if (clip && others[index].data) {
            OfxPicture picture = s.view(others[index], clip->properties.text(kOfxImageEffectPropComponents), &s.converted[behind + index], true);
            picture.identity = std::to_string(recipe.hash) + '.' + std::to_string(other.clip) + '.' + std::to_string(other.offset);
            clip->others.emplace_back(other.offset, std::move(picture));
        }
    }
    const auto forget = qScopeGuard([&effect] { // whatever way it ends
        for (OfxClip& clip : effect.clips) {
            clip.picture = {};
            clip.others.clear();
        }
    });
    if (!s.setValues(recipe, width, height, error)) {
        return false;
    }
    // What it makes of the alpha, and which channels it puts out.
    OfxProperties preferences;
    for (const OfxClip& clip : effect.clips) {
        preferences.set("OfxImageClipPropComponents_" + clip.name, clip.properties.text(kOfxImageEffectPropComponents).c_str());
        preferences.set("OfxImageClipPropDepth_" + clip.name, s.depth.c_str());
        preferences.set("OfxImageClipPropPAR_" + clip.name, 1.0);
    }
    preferences.set(kOfxImageEffectPropFrameRate, recipe.rate);
    preferences.set(kOfxImageClipPropFieldOrder, kOfxImageFieldNone);
    preferences.set(kOfxImageEffectPropPreMultiplication, kOfxImageUnPreMultiplied);
    preferences.set(kOfxImageClipPropContinuousSamples, 0);
    preferences.set(kOfxImageEffectFrameVarying, 0);
    act(s.plugin, kOfxImageEffectActionGetClipPreferences, &effect, nullptr, &preferences);
    std::string components = preferences.text(std::string("OfxImageClipPropComponents_") + OutputClip);
    if (!s.output->properties.holds(kOfxImageEffectPropSupportedComponents, components)) {
        components = componentsOf(*s.output);
    }
    const bool premultiplied = preferences.text(kOfxImageEffectPropPreMultiplication) == kOfxImagePreMultiplied;
    s.output->properties.set(kOfxImageEffectPropComponents, components.c_str());
    s.output->properties.set(kOfxImageEffectPropPreMultiplication, premultiplied ? kOfxImagePreMultiplied : kOfxImageUnPreMultiplied);

    OfxProperties in;
    in.set(kOfxPropTime, effect.time);
    in.set(kOfxImageEffectPropRenderScale, {effect.scale, effect.scale});
    in.set(kOfxImageEffectPropFieldToRender, kOfxImageFieldNone);
    // Where it puts out something; beyond the picture there is no place for it.
    OfxProperties region;
    region.set(kOfxImageEffectPropRegionOfDefinition, {0.0, 0.0, width, height});
    act(s.plugin, kOfxImageEffectActionGetRegionOfDefinition, &effect, &in, &region);
    const auto edge = [&](int index, int most, bool up) {
        const double value = region.number(kOfxImageEffectPropRegionOfDefinition, index, up ? most : 0.0) * effect.scale;
        return static_cast<int>(std::clamp(up ? std::ceil(value - 1e-6) : std::floor(value + 1e-6), 0.0, static_cast<double>(most)));
    };
    const std::array<int, 4> window{edge(0, output.width, false), edge(1, output.height, false), edge(2, output.width, true), edge(3, output.height, true)};
    const bool whole = window == std::array<int, 4>{0, 0, output.width, output.height};
    if (!whole) {
        std::fill_n(output.data, output.floats(), 0.0F);
    }
    if (window[0] >= window[2] || window[1] >= window[3]) {
        return true;
    }
    in.set(kOfxImageEffectPropRenderWindow, {window[0], window[1], window[2], window[3]});
    // It may say that it does nothing.
    OfxProperties identity;
    identity.set(kOfxPropName, "");
    identity.set(kOfxPropTime, effect.time);
    if (act(s.plugin, kOfxImageEffectActionIsIdentity, &effect, &in, &identity) == kOfxStatOK) {
        const std::string name = identity.text(kOfxPropName);
        for (std::size_t index = 0; index < s.clips.size() && index < inputs.size(); ++index) {
            if (s.info->clips[index].name == name && inputs[index].data && inputs[index].width == output.width && inputs[index].height == output.height) {
                std::memcpy(output.data, inputs[index].data, output.floats() * sizeof(float));
                return true;
            }
        }
    }
    std::vector<std::byte>& made = s.converted[s.clips.size()];
    s.output->picture = s.view(output, components, &made, false);
    s.output->picture.premultiplied = premultiplied;
    s.output->picture.identity = std::to_string(recipe.hash);
    if (!whole) {
        std::fill(made.begin(), made.end(), std::byte{0});
    }
    in.set(kOfxImageEffectPropSequentialRenderStatus, 0);
    in.set(kOfxImageEffectPropInteractiveRenderStatus, 0);
    in.set(kOfxImageEffectPropRenderQualityDraft, 0);
    in.set(kOfxPropIsInteractive, 0);
    OfxProperties sequence = in;
    sequence.set(kOfxImageEffectPropFrameRange, {effect.time, effect.time});
    sequence.set(kOfxImageEffectPropFrameStep, 1.0);
    act(s.plugin, kOfxImageEffectActionBeginSequenceRender, &effect, &sequence);
    std::atomic<OfxStatus> result{kOfxStatOK};
    const auto part = [&](int bottom, int top) {
        OfxProperties own = in;
        own.set(kOfxImageEffectPropRenderWindow, {window[0], bottom, window[2], top});
        if (cancelled.load(std::memory_order_relaxed)) {
            effect.aborted.store(true, std::memory_order_relaxed);
        }
        if (const OfxStatus status = act(s.plugin, kOfxImageEffectActionRender, &effect, &own); !done(status)) {
            result.store(status);
        }
    };
    if (s.strips) {
        parallelFor(window[3] - window[1], [&](int from, int to) { part(window[1] + from, window[1] + to); }, 32);
    } else {
        part(window[1], window[3]);
    }
    act(s.plugin, kOfxImageEffectActionEndSequenceRender, &effect, &sequence);
    {
        const std::lock_guard<std::mutex> lock(effect.mutex);
        effect.held.clear();
    }
    const bool rendered = result.load() == kOfxStatOK && !cancelled.load();
    if (rendered) {
        s.takeBack(output);
    }
    return rendered || failed(text("the picture could not be rendered (%1).").arg(result.load()));
}

std::vector<OfxPluginInfo> describeOfxBinary(const QString& file, QString* error) {
    std::vector<OfxPluginInfo> all;
    const std::shared_ptr<OfxBinary> binary = OfxBinary::load(file, error);
    for (OfxPlugin* plugin : binary ? binary->plugins() : std::vector<OfxPlugin*>()) {
        QString refusal;
        if (binary->start(plugin->pluginIdentifier, static_cast<int>(plugin->pluginVersionMajor), &refusal)) {
            all.push_back(infoOf(plugin, file));
        } else {
            OfxPluginInfo info;
            info.file = file;
            info.id = plugin->pluginIdentifier;
            info.major = static_cast<int>(plugin->pluginVersionMajor);
            info.label = QString::fromStdString(info.id);
            info.refusal = refusal;
            all.push_back(std::move(info));
        }
    }
    return all;
}
