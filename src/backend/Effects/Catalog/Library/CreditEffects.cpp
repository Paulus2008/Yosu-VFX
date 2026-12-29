#include "EffectLibrary.h"

#include "backend/Effects/Catalog/TextValues.h"
#include "backend/Text/CreditRoll.h"
#include "backend/Text/TextProgram.h"

#include <QCoreApplication>

#include <cmath>

namespace EffectLibrary {

namespace {

QString tr(const char* text) {
    return QCoreApplication::translate("Effects", text);
}

std::vector<EffectParameter> creditParameters() {
    const auto pixels = [](const char* id, const QString& label, float least, float most, float value, float slider) {
        return stepped(number(QLatin1String(id), label, least, most, value, QStringLiteral("px")), 1.0F, std::max(least, -slider), slider);
    };
    const QString timing = QStringLiteral("timing");
    // In the order of CreditValues.
    std::vector<EffectParameter> all;
    const auto add = [&all](const QString& title, std::vector<EffectParameter> group) {
        for (EffectParameter& parameter : inSection(title, std::move(group))) {
            all.push_back(std::move(parameter));
        }
    };
    add(tr("Typography"),
        {words(tr("Credits"), tr("[logo]\n\n# CAST\n\nRole | First Last\nRole | First Last\n\n# CREW\n\nDirector | First Last\nCamera | First Last\nEditor | First Last\n\nThank you for watching")),
         font(tr("Font")), toggle(QStringLiteral("bold"), tr("Bold")), pixels("size", tr("Font Size"), 1.0F, 4096.0F, 46.0F, 200.0F),
         number(QStringLiteral("heading"), tr("Heading Size"), 0.5F, 6.0F, 1.5F),
         choice(QStringLiteral("alignment"), tr("Alignment"), {tr("Left"), tr("Center"), tr("Right")}, 1),
         stepped(number(QStringLiteral("tracking"), tr("Tracking"), -0.5F, 4.0F, 0.0F, tr("em")), 0.01F, -0.2F, 1.0F),
         stepped(number(QStringLiteral("lineSpacing"), tr("Line Spacing"), 0.1F, 5.0F, 1.2F), 0.05F, 0.5F, 3.0F),
         stepped(number(QStringLiteral("columns"), tr("Column Gap"), 0.0F, 40.0F, 1.2F, tr("em")), 0.1F, 0.0F, 6.0F),
         number(QStringLiteral("roleOpacity"), tr("Role Opacity"), 0.0F, 1.0F, 0.7F)});
    add(tr("Roll"),
        {choice(timing, tr("Timing"), {tr("Speed"), tr("As Long as the Clip")}),
         visibleIf(stepped(number(QStringLiteral("speed"), tr("Speed"), 1.0F, 20000.0F, 120.0F, tr("px/s")), 1.0F, 24.0F, 480.0F), timing, {0}),
         visibleIf(stepped(number(QStringLiteral("start"), tr("Start Frame"), -1000000.0F, 1.0e7F, 0.0F), 1.0F, 0.0F, 1000.0F), timing, {0}),
         toggle(QStringLiteral("wholePixels"), tr("Pixel-Step Locking"), true), pixels("positionX", tr("Position X"), -16384.0F, 16384.0F, 0.0F, 1000.0F),
         number(QStringLiteral("lean"), tr("3D Crawl Angle"), 0.0F, 80.0F, 0.0F, QStringLiteral("°"))});
    add(tr("Edges"),
        {pixels("fadeTop", tr("Fade at the Top"), 0.0F, 8192.0F, 110.0F, 600.0F), pixels("fadeBottom", tr("Fade at the Bottom"), 0.0F, 8192.0F, 110.0F, 600.0F)});
    add(tr("Logo"), {pixels("logoHeight", tr("Logo Height"), 0.0F, 8192.0F, 220.0F, 800.0F)});
    add(tr("Fill"), {color(QStringLiteral("fill"), tr("Color"), {1.0F, 1.0F, 1.0F}, 16.0F), number(QStringLiteral("opacity"), tr("Opacity"), 0.0F, 1.0F, 1.0F)});
    return all;
}

// The current picture fades out over `length` px at its upper or lower edge.
bool appendFade(EffectChain* chain, double length, double height, bool top) {
    if (!(length > 0.0)) {
        return true;
    }
    constexpr double Far = 8.0; // picture heights to the other edges of the box
    const double line = 0.5 * length / height;
    const auto middle = static_cast<float>(top ? line + 0.5 * Far : 1.0 - line - 0.5 * Far);
    return chain->append({EffectKernel::Push, {}}) &&
           chain->append({EffectKernel::MaskShape, {0.0F, 0.5F, middle, static_cast<float>(Far), static_cast<float>(Far), 1.0F, 0.0F, static_cast<float>(length),
                                                    0.0F, 1.0F, 0.0F, 0.0F, 1.0F, 0.0F}}) &&
           chain->append({EffectKernel::MaskApply, {}});
}

// On the stack: the background. Current: the logo (if wired).
bool buildCredits(const std::vector<float>& v, const EffectContext& context, EffectChain* chain) {
    using namespace CreditValues;
    const double size = std::max(1.0F, v[Size]);
    TextStyle style;
    style.text = context.text;
    style.family = context.font;
    style.bold = v[Bold] > 0.5F;
    style.alignment = static_cast<int>(std::lround(v[Alignment]));
    style.tracking = v[Tracking];
    style.lineSpacing = v[LineSpacing];
    style.columns = v[Columns];
    style.heading = v[Heading];
    style.picture = context.plateWired ? static_cast<float>(v[LogoHeight] / size) : 0.0F;
    const std::shared_ptr<const TextLayout> layout = TextLayout::of(style);

    const double height = context.pictureSize.isEmpty() ? 1080.0 : context.pictureSize.height();
    const bool fitted = v[Timing] > 0.5F && context.totalFrames > 0;
    CreditRoll roll;
    roll.pictureHeight = height;
    roll.blockHeight = layout->height * size;
    roll.speed = fitted ? 0.0 : static_cast<double>(v[Speed]) * context.pixelScale;
    roll.frames = context.totalFrames;
    roll.rate = context.rate;
    roll.wholePixels = v[WholePixels] > 0.5F;
    roll.unit = context.pixelScale;
    roll.lean = v[Lean];
    const double middle = roll.middle(fitted ? context.frame : std::max<qint64>(0, context.sourceFrame - std::llround(v[Start])));

    TextProgram::Settings settings;
    settings.size = static_cast<float>(size);
    settings.position = QPointF(v[PositionX], middle);
    settings.motion = roll.plane();
    settings.pictureHeight = height;
    settings.asideOpacity = v[RoleOpacity];
    settings.fill = {v[Fill], v[Fill + 1], v[Fill + 2], v[Opacity]};
    // Half a picture more on each side, for a raster with overscan.
    settings.shownFrom = (roll.upperEdge() - 0.5 * height - middle) / size;
    settings.shownTo = (height - middle) / size;

    const bool logo = style.picture > 0.0F && !layout->pictures.empty();
    if (logo) {
        const double share = v[LogoHeight] / height;
        const MotionMatrix place = MotionMatrix::translation(v[PositionX] / height, (middle + layout->pictures.front() * size) / height) *
                                   MotionMatrix::scaling(share, share);
        if (!chain->appendTransform(roll.plane() * place, 0, 1) || !chain->append({EffectKernel::Push, {}})) {
            return false;
        }
    }
    if (!chain->appendText(*layout, settings) || (logo && !chain->append({EffectKernel::Merge, {static_cast<float>(MergeMode::Over), 1.0F}}))) {
        return false;
    }
    return appendFade(chain, v[FadeTop], height, true) && appendFade(chain, v[FadeBottom], height, false) &&
           chain->append({EffectKernel::Merge, {static_cast<float>(MergeMode::Over), 1.0F}});
}

} // namespace

void addCreditEffects(EffectCatalog& catalog) {
    auto credits = std::make_unique<DefinedEffect>(QLatin1String(TextValues::Credits), tr("Scrolling Title"), EffectCategory::Text, creditParameters(),
                                                   buildCredits, true);
    credits->setPorts({{EffectPorts::Main, tr("Background"), EffectStream::Image, false},
                       {EffectPorts::Second, tr("Logo"), EffectStream::Image, false},
                       {EffectPorts::Mask, tr("Mask"), EffectStream::Mask, false}},
                      EffectStream::Image);
    credits->setNote(tr("Credits that roll up over the Background. \"Role | Name\" makes two columns, \"# Cast\" a heading, a line [logo] the place of "
                        "the picture at Logo. The place in every frame comes from the exact frame rate; Pixel-Step Locking moves by the same whole "
                        "number of pixels every frame, so nothing flickers."));
    catalog.add(std::move(credits));
}

} // namespace EffectLibrary
