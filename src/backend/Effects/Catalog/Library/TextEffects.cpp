#include "EffectLibrary.h"
#include "TransformMotion.h"

#include "backend/Effects/Catalog/TextValues.h"
#include "backend/Text/TextFields.h"
#include "backend/Text/TextProgram.h"

#include <QCoreApplication>

#include <cmath>

namespace EffectLibrary {

namespace {

QString tr(const char* text) {
    return QCoreApplication::translate("Effects", text);
}

// Colours above 1 glow in an HDR output.
constexpr float BrightestColour = 16.0F;

std::vector<EffectParameter> textParameters() {
    const auto pixels = [](const char* id, const QString& label, float value) {
        return stepped(number(QLatin1String(id), label, -16384.0F, 16384.0F, value, QStringLiteral("px")), 1.0F, -1000.0F, 1000.0F);
    };
    const auto share = [](const char* id, const QString& label, float value) {
        return number(QLatin1String(id), label, 0.0F, 1.0F, value);
    };
    // In the order of TextValues.
    std::vector<EffectParameter> all = inSection(
        tr("Typography"),
        {words(tr("Text"), tr("Title")), font(tr("Font")), toggle(QStringLiteral("bold"), tr("Bold")), toggle(QStringLiteral("italic"), tr("Italic")),
         stepped(number(QStringLiteral("size"), tr("Font Size"), 1.0F, 8192.0F, 120.0F, QStringLiteral("px")), 1.0F, 8.0F, 480.0F),
         choice(QStringLiteral("alignment"), tr("Alignment"), {tr("Left"), tr("Center"), tr("Right")}, 1),
         stepped(number(QStringLiteral("tracking"), tr("Tracking"), -0.5F, 4.0F, 0.0F, tr("em")), 0.01F, -0.2F, 1.0F),
         stepped(number(QStringLiteral("lineSpacing"), tr("Line Spacing"), 0.1F, 5.0F, 1.0F), 0.05F, 0.5F, 2.0F)});
    const auto add = [&all](const QString& title, std::vector<EffectParameter> group) {
        group = inSection(title, std::move(group));
        all.insert(all.end(), group.begin(), group.end());
    };
    add(tr("Transform"),
        {pixels("positionX", tr("Position X"), 0.0F), pixels("positionY", tr("Position Y"), 0.0F),
         stepped(number(QStringLiteral("rotation"), tr("Rotation"), -3600.0F, 3600.0F, 0.0F, QStringLiteral("°")), 1.0F, -180.0F, 180.0F),
         stepped(number(QStringLiteral("scale"), tr("Scale"), 0.0F, 100.0F, 1.0F), 0.05F, 0.0F, 4.0F),
         share("reveal", tr("Reveal"), 1.0F)}); // its style: at the end
    add(tr("Fill"),
        {color(QStringLiteral("fill"), tr("Color"), {1.0F, 1.0F, 1.0F}, BrightestColour),
         share("fillOpacity", tr("Opacity"), 1.0F),
         stepped(number(QStringLiteral("uvScale"), tr("UV Scale"), 0.01F, 100.0F, 1.0F), 0.05F, 0.1F, 4.0F),
         stepped(number(QStringLiteral("uvOffsetX"), tr("UV Offset X"), -10.0F, 10.0F, 0.0F), 0.01F, -1.0F, 1.0F),
         stepped(number(QStringLiteral("uvOffsetY"), tr("UV Offset Y"), -10.0F, 10.0F, 0.0F), 0.01F, -1.0F, 1.0F),
         number(QStringLiteral("uvRotation"), tr("UV Rotation"), -180.0F, 180.0F, 0.0F, QStringLiteral("°"))});
    add(tr("Outline"),
        {stepped(number(QStringLiteral("outlineWidth"), tr("Width"), 0.0F, 1000.0F, 0.0F, QStringLiteral("px")), 0.5F, 0.0F, 40.0F),
         color(QStringLiteral("outlineColor"), tr("Color"), {0.0F, 0.0F, 0.0F}, BrightestColour),
         share("outlineOpacity", tr("Opacity"), 1.0F),
         stepped(number(QStringLiteral("outlineSoftness"), tr("Softness"), 0.0F, 1000.0F, 0.0F, QStringLiteral("px")), 0.5F, 0.0F, 40.0F)});
    add(tr("Drop Shadow"),
        {share("shadowOpacity", tr("Opacity"), 0.0F), pixels("shadowX", tr("Offset X"), 6.0F), pixels("shadowY", tr("Offset Y"), 6.0F),
         stepped(number(QStringLiteral("shadowBlur"), tr("Blur Radius"), 0.0F, 1000.0F, 12.0F, QStringLiteral("px")), 1.0F, 0.0F, 100.0F),
         color(QStringLiteral("shadowColor"), tr("Color"), {0.0F, 0.0F, 0.0F}, BrightestColour)});
    // Shown with the others of its section, at the end of the values.
    add(tr("Transform"), {pixels("anchorX", tr("Anchor X"), 0.0F), pixels("anchorY", tr("Anchor Y"), 0.0F)});
    add(tr("Track"), {choice(QStringLiteral("trackMode"), tr("Track Mode"), {tr("Match Move"), tr("Stabilize")}),
                      pixels("trackX", tr("Offset X"), 0.0F), pixels("trackY", tr("Offset Y"), 0.0F)});
    const QString style = QStringLiteral("revealStyle");
    add(tr("Transform"),
        {choice(style, tr("Reveal Style"), {tr("Typewriter"), tr("Fade Letters"), tr("Rise Letters"), tr("Pop Words")}),
         visibleIf(stepped(number(QStringLiteral("revealOverlap"), tr("Letters / Words at Once"), 0.1F, 1000.0F, 3.0F), 0.5F, 1.0F, 20.0F), style, {1, 2, 3})});
    add(tr("Typography"), {stepped(number(QStringLiteral("number"), tr("Counter"), -1.0e9F, 1.0e9F, 0.0F), 1.0F, 0.0F, 1000.0F)});
    return all;
}

std::array<float, 4> colourAt(const std::vector<float>& v, int first, float opacity) {
    const auto at = static_cast<std::size_t>(first);
    return {v[at], v[at + 1], v[at + 2], opacity};
}

// On the stack: the background. Current: the filling picture (if wired).
bool buildText(const std::vector<float>& v, const EffectContext& context, EffectChain* chain) {
    using namespace TextValues;
    const std::shared_ptr<const TextLayout> layout =
        TextLayout::of({TextFields::filled(context.text, v[Number], context.sourceFrame, context.rate), context.font, v[Bold] > 0.5F, v[Italic] > 0.5F, static_cast<int>(std::lround(v[Alignment])),
                        v[Tracking], v[LineSpacing]});
    TextProgram::Settings settings;
    settings.size = v[Size];
    settings.position = QPointF(v[PositionX], v[PositionY]);
    settings.anchor = QPointF(v[AnchorX], v[AnchorY]);
    if (context.motion) {
        settings.motion = TransformMotion::applied(*context.motion, static_cast<int>(std::lround(v[TrackMode])), 1.0F);
        settings.motionOffset = QPointF(v[TrackX], v[TrackY]);
    }
    settings.pictureHeight = context.pictureSize.isEmpty() ? 1080.0 : context.pictureSize.height();
    settings.rotation = v[Rotation];
    settings.scale = v[Scale];
    settings.reveal = v[Reveal];
    settings.style = static_cast<TextProgram::RevealStyle>(std::lround(v[RevealStyle]));
    settings.overlap = v[RevealOverlap];
    settings.fill = colourAt(v, Fill, v[FillOpacity]);
    settings.outline = colourAt(v, Outline, v[OutlineOpacity]);
    settings.outlineWidth = v[OutlineWidth];
    settings.outlineSoftness = v[OutlineSoftness];
    settings.filled = context.plateWired;
    settings.uvScale = v[UvScale];
    settings.uvOffset = QPointF(v[UvX], v[UvY]);
    settings.uvRotation = v[UvRotation];
    const bool shown = !layout->glyphs.empty() && settings.scale > 0.0F && settings.reveal > 0.0F;
    if (!shown) {
        return chain->append({EffectKernel::Fill, {0.0F, 0.0F, 0.0F, 0.0F}}) && chain->append({EffectKernel::Merge, {0.0F, 1.0F}});
    }
    if (!chain->appendText(*layout, settings)) {
        return false;
    }
    if (v[ShadowOpacity] > 0.0F) {
        TextProgram::Settings shadow = settings;
        shadow.filled = false;
        shadow.position += QPointF(v[ShadowX], v[ShadowY]);
        shadow.fill = colourAt(v, Shadow, v[ShadowOpacity]);
        shadow.outline = colourAt(v, Shadow, v[OutlineOpacity] > 0.0F ? v[ShadowOpacity] : 0.0F);
        if (!chain->append({EffectKernel::Push, {}}) || !chain->appendText(*layout, shadow) || !chain->appendGaussian(v[ShadowBlur]) ||
            !chain->append({EffectKernel::Merge, {static_cast<float>(MergeMode::Under), 1.0F}})) {
            return false;
        }
    }
    return chain->append({EffectKernel::Merge, {static_cast<float>(MergeMode::Over), 1.0F}});
}

} // namespace

void addTextEffects(EffectCatalog& catalog) {
    auto text = std::make_unique<DefinedEffect>(QLatin1String(TextValues::EffectId), tr("Text"), EffectCategory::Text,
                                                textParameters(), buildText);
    text->setPorts({{EffectPorts::Main, tr("Background"), EffectStream::Image, false},
                    {EffectPorts::Second, tr("Fill Image"), EffectStream::Image, false},
                    {EffectPorts::Mask, tr("Mask"), EffectStream::Mask, false},
                    {EffectPorts::Motion, tr("Track"), EffectStream::Transform, false}},
                   EffectStream::Image);
    text->setNote(tr("Text over the Background. A picture or video at Fill Image fills the letters. A tracker at Track carries them along. "
                     "In the words {number} is the Counter ({number:2} with decimals, {number:,} with thousands apart), {timecode} the time."));
    catalog.add(std::move(text));
}

} // namespace EffectLibrary
