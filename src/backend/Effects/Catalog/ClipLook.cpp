#include "ClipLook.h"

#include "backend/Effects/Catalog/Library/EffectLibrary.h"
#include "backend/Effects/Stack/EffectStack.h"
#include "backend/Geometry/Transform2D.h"

#include <QCoreApplication>

#include <algorithm>
#include <array>
#include <cmath>

namespace ClipLook {

namespace {

using namespace EffectLibrary;

constexpr float MaximumLength = 16384.0F; // px

QString tr(const char* text) { return QCoreApplication::translate("Effects", text); }

std::unique_ptr<const EffectDefinition> picture() {
    const auto length = [](const char* id, const QString& label) {
        return stepped(number(QLatin1String(id), label, -MaximumLength, MaximumLength, 0.0F, tr("px")), 1.0F, -1920.0F, 1920.0F);
    };
    const auto percent = [](const char* id, const QString& label, float maximum, float value) {
        return stepped(number(QLatin1String(id), label, 0.0F, maximum, value, QStringLiteral("%")), 1.0F, 0.0F,
                       std::min(maximum, 400.0F));
    };
    std::vector<EffectParameter> parameters = inSection(
        tr("Transform"),
        {length("positionX", tr("Position X")), length("positionY", tr("Position Y")),
         toggle(QStringLiteral("scaleLink"), tr("Lock Proportions"), true),
         percent("scaleX", tr("Scale X"), 10000.0F, 100.0F),
         visibleIf(percent("scaleY", tr("Scale Y"), 10000.0F, 100.0F), QStringLiteral("scaleLink"), {0}),
         stepped(number(QStringLiteral("rotation"), tr("Rotation"), -3600.0F, 3600.0F, 0.0F, QStringLiteral("°")), 1.0F,
                 -180.0F, 180.0F),
         length("anchorX", tr("Anchor X")), length("anchorY", tr("Anchor Y")),
         toggle(QStringLiteral("flipX"), tr("Flip Horizontal")),
         toggle(QStringLiteral("flipY"), tr("Flip Vertical"))});
    for (EffectParameter& each :
         inSection(tr("Cropping"),
                   {percent("cropLeft", tr("Left"), 100.0F, 0.0F), percent("cropRight", tr("Right"), 100.0F, 0.0F),
                    percent("cropTop", tr("Top"), 100.0F, 0.0F), percent("cropBottom", tr("Bottom"), 100.0F, 0.0F),
                    stepped(number(QStringLiteral("cropSoftness"), tr("Edge Softness"), 0.0F, 1000.0F, 0.0F, tr("px")), 1.0F, 0.0F, 200.0F)})) {
        parameters.push_back(std::move(each));
    }
    for (EffectParameter& each :
         inSection(tr("Composite"), {percent("opacity", tr("Opacity"), 100.0F, 100.0F),
                                     choice(QStringLiteral("blend"), tr("Blend Mode"), mergeModeNames())})) {
        parameters.push_back(std::move(each));
    }
    // M_fit (PictureWindow): how the file fills the canvas before the rest.
    EffectParameter scaling = addedLater(choice(QStringLiteral("scaling"), tr("Scaling"),
                                                {tr("Fit"), tr("Fill"), tr("Stretch"), tr("None (1:1)")}), 0.0F);
    scaling.section = tr("Transform");
    parameters.push_back(std::move(scaling));
    return std::make_unique<DefinedEffect>(QLatin1String(PictureId), tr("Clip"), EffectCategory::Transform,
                                           std::move(parameters),
                                           [](const std::vector<float>&, const EffectContext&, EffectChain*) {
                                               return true; // a stage of the composition, no passes of its own
                                           });
}

std::unique_ptr<const EffectDefinition> sound() {
    return std::make_unique<DefinedEffect>(
        QLatin1String(SoundId), tr("Clip"), EffectCategory::Transform,
        inSection(tr("Volume"), {stepped(number(QStringLiteral("volume"), tr("Volume"), LevelAutomation::MinimumDb, 24.0F,
                                                0.0F, QStringLiteral("dB")),
                                         0.5F)}),
        [](const std::vector<float>&, const EffectContext&, EffectChain*) { return true; });
}

} // namespace

const EffectDefinition* find(const QString& id) {
    static const std::unique_ptr<const EffectDefinition> both[]{picture(), sound()};
    return id == QLatin1String(PictureId) ? both[0].get() : id == QLatin1String(SoundId) ? both[1].get() : nullptr;
}

EffectInstance blank(bool isPicture) {
    EffectInstance look;
    look.effectId = QLatin1String(isPicture ? PictureId : SoundId);
    look.values = find(look.effectId)->defaultValues();
    look.nodeId = 1;
    return look;
}

QJsonObject toJson(const EffectInstance& look) {
    const EffectDefinition* definition = find(look.effectId);
    QJsonObject values;
    const std::vector<EffectParameter> parameters = definition->parameters();
    const std::vector<float> all = definition->normalizedValues(look.values);
    for (std::size_t i = 0; i < parameters.size(); ++i) { // one float each
        if (all[i] != parameters[i].defaultValue) {
            values.insert(parameters[i].id, static_cast<double>(all[i]));
        }
    }
    QJsonObject object{{QStringLiteral("id"), look.effectId}, {QStringLiteral("values"), values}};
    if (!look.animation.isEmpty()) {
        object.insert(QStringLiteral("animation"), look.animation.toJson());
    }
    return object;
}

bool fromJson(const QJsonObject& object, EffectInstance* look) {
    const QString id = object.value(QStringLiteral("id")).toString();
    const EffectDefinition* definition = find(id);
    if (!definition) {
        return false;
    }
    *look = blank(id == QLatin1String(PictureId));
    const QJsonObject values = object.value(QStringLiteral("values")).toObject();
    const std::vector<EffectParameter> parameters = definition->parameters();
    for (std::size_t i = 0; i < parameters.size(); ++i) {
        look->values[i] = static_cast<float>(values.value(parameters[i].id).toDouble(parameters[i].defaultValue));
    }
    look->values = definition->normalizedValues(look->values);
    look->animation = EffectAnimation::fromJson(object.value(QStringLiteral("animation")).toArray());
    return true;
}

bool isBlank(const EffectInstance& look) {
    const EffectDefinition* definition = find(look.effectId);
    return !definition || (look.animation.isEmpty() && look.links.isEmpty() &&
                           definition->normalizedValues(look.values) == definition->defaultValues());
}

LayerLook pictureAt(const EffectInstance& node, std::int64_t frame, const QSize& timeline) {
    LayerLook look;
    if (node.effectId != QLatin1String(PictureId)) {
        return look;
    }
    const std::vector<float> v = find(node.effectId)->normalizedValues(node.valuesAt(frame));
    const double height = std::max(1, timeline.height());
    look.crop = {v[CropLeft] / 100.0F, v[CropRight] / 100.0F, v[CropTop] / 100.0F, v[CropBottom] / 100.0F};
    look.softness = v[CropSoftness] / static_cast<float>(height);
    look.opacity = v[Opacity] / 100.0F;
    look.blend = static_cast<MergeMode>(static_cast<int>(v[Blend]));
    look.fit = static_cast<MediaFit>(static_cast<int>(v[Scaling]));
    const auto scale = [](float percent, float flipped) { return (flipped > 0.5F ? -1.0 : 1.0) * percent / 100.0; };
    Transform2D transform;
    transform.positionX = v[PositionX];
    transform.positionY = v[PositionY];
    transform.anchorX = v[AnchorX];
    transform.anchorY = v[AnchorY];
    transform.rotation = v[Rotation];
    transform.scaleX = scale(v[ScaleX], v[FlipX]);
    transform.scaleY = scale(v[ScaleLink] > 0.5F ? v[ScaleX] : v[ScaleY], v[FlipY]);
    const Matrix2D m = transform.toLayerMatrix();
    look.sampling = {m.a, m.b, m.tx / height, m.c, m.d, m.ty / height, 0.0, 0.0, 1.0};
    return look;
}

bool isHidden(const EffectInstance& look, std::int64_t frame, const PictureShape& picture, const QSize& timeline) {
    if (look.effectId != QLatin1String(PictureId)) {
        return false;
    }
    LayerLook shown = pictureAt(look, frame, timeline);
    shown.pixelAspect = picture.pixelAspect;
    return shown.isHidden(picture, timeline);
}

bool showsBelow(const EffectInstance& look) {
    return look.effectId == QLatin1String(PictureId) && !isBlank(look);
}

LevelAutomation volumeOf(const EffectInstance& look, std::int64_t distance) {
    const EffectDefinition* definition = find(QLatin1String(SoundId));
    if (look.effectId != QLatin1String(SoundId)) {
        return LevelAutomation(0.0F, definition->parameters()[Volume].maximum);
    }
    KeyframeTrack keys;
    if (const KeyframeTrack* track = look.animation.track(Volume)) {
        keys = *track;
        keys.shift(INT64_MIN / 2, distance);
    }
    return LevelAutomation(definition->normalizedValues(look.values)[Volume], definition->parameters()[Volume].maximum,
                           std::move(keys));
}

} // namespace ClipLook
