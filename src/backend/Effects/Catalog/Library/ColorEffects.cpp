#include "EffectLibrary.h"

#include "backend/Effects/Grading/ColorCorrection.h"
#include "backend/Effects/Grading/GradeCurves.h"

#include <QCoreApplication>

namespace EffectLibrary {

namespace {

QString tr(const char* text) {
    return QCoreApplication::translate("Effects", text);
}

// Only the used part of WorkingEffectOps::packed(): count, then the ops.
EffectPass colorOpsPass(const WorkingEffectOps& ops) {
    const WorkingEffectOps::Buffer packed = ops.packed();
    const auto floats = static_cast<std::size_t>(1 + ops.size() * WorkingEffectOps::FloatsPerOp);
    return {EffectKernel::ColorOps,
            std::vector<float>(packed.begin(), packed.begin() + static_cast<std::ptrdiff_t>(floats))};
}

// Film Curves: how far each of its five points leaves the straight line.
struct FilmCurve {
    static constexpr float At[] = {0.0F, 0.28F, 0.42F, 0.6F, 1.0F}; // ACEScct: 18 % grey is 0.41, white 0.55
    std::array<float, 3> shadows{};
    std::array<float, 3> middle{};
    std::array<float, 3> highlights{};
    float contrast = 0.0F;
    float fade = 0.0F;

    GradeCurves curves() const {
        GradeCurves result;
        if (contrast != 0.0F || fade != 0.0F) {
            result.setPoints(GradeCurveKind::Luma, {{0.0F, fade * 0.12F}, {At[1], At[1] - 0.09F * contrast + fade * 0.05F}, {At[2], At[2]},
                                                    {At[3], At[3] + 0.06F * contrast}, {1.0F, 1.0F}});
        }
        for (std::size_t c = 0; c < 3; ++c) {
            if (shadows[c] == 0.0F && middle[c] == 0.0F && highlights[c] == 0.0F) {
                continue;
            }
            result.setPoints(static_cast<GradeCurveKind>(static_cast<int>(GradeCurveKind::Red) + static_cast<int>(c)),
                             {{0.0F, std::max(0.0F, 0.4F * shadows[c])}, {At[1], At[1] + shadows[c]}, {At[2], At[2] + middle[c]}, {At[3], At[3] + highlights[c]},
                              {1.0F, std::min(1.0F, 1.0F + highlights[c])}});
        }
        return result;
    }
};

std::vector<EffectParameter> filmCurveParameters() {
    const auto balance = [](const char* id, const QString& label) {
        const auto one = [&](const char* colour, const QString& name) {
            return stepped(number(QLatin1String(id) + QLatin1String(colour), label + QLatin1Char(' ') + name, -0.2F, 0.2F, 0.0F), 0.005F, -0.1F, 0.1F);
        };
        return std::vector<EffectParameter>{one("Red", tr("Red")), one("Green", tr("Green")), one("Blue", tr("Blue"))};
    };
    std::vector<EffectParameter> all = inSection(tr("Tone"), {number(QStringLiteral("contrast"), tr("Contrast"), -1.0F, 1.0F, 0.0F),
                                                              number(QStringLiteral("fade"), tr("Lifted Blacks"), 0.0F, 1.0F, 0.0F),
                                                              choice(QStringLiteral("scale"), tr("Working Space"), {tr("Scene-Linear (as ACEScct)"), tr("Log or Display")})});
    for (const auto& [id, label] : {std::pair("shadows", tr("Shadows")), std::pair("middle", tr("Midtones")), std::pair("highlights", tr("Highlights"))}) {
        for (EffectParameter& parameter : inSection(label, balance(id, label))) {
            all.push_back(std::move(parameter));
        }
    }
    return all;
}

} // namespace

void addColorEffects(EffectCatalog& catalog) {
    EffectParameter offset = color(QStringLiteral("offset"), tr("Offset"), {0.0F, 0.0F, 0.0F});
    offset.minimum = -1.0F;
    EffectParameter power = color(QStringLiteral("power"), tr("Power (gamma)"), {1.0F, 1.0F, 1.0F}, 4.0F);
    power.minimum = 0.1F;
    // Appended after the original 13 values (lift, then the highlight
    // roll-off), so values of earlier projects keep their meaning.
    EffectParameter lift = color(QStringLiteral("lift"), tr("Lift"), {0.0F, 0.0F, 0.0F}, 0.5F);
    lift.minimum = -0.5F;
    catalog.add(std::make_unique<DefinedEffect>(
        ColorCorrection::effectId(), tr("Color Correction"), EffectCategory::Color,
        std::vector<EffectParameter>{
            number(QStringLiteral("exposure"), tr("Exposure"), -6.0F, 6.0F, 0.0F, tr("stops")),
            number(QStringLiteral("contrast"), tr("Contrast"), 0.25F, 4.0F, 1.0F),
            number(QStringLiteral("pivot"), tr("Contrast pivot"), 0.01F, 1.0F, 0.18F),
            number(QStringLiteral("saturation"), tr("Saturation"), 0.0F, 3.0F, 1.0F),
            color(QStringLiteral("slope"), tr("Slope (gain)"), {1.0F, 1.0F, 1.0F}, 4.0F),
            offset, power, lift,
            number(QStringLiteral("softClip"), tr("Soft Clip"), 0.0F, 1.0F, 0.0F),
            number(QStringLiteral("clipLevel"), tr("Clip Level"), 0.25F, 8.0F, 1.0F)},
        [](const std::vector<float>& values, const EffectContext&, EffectChain* chain) {
            const WorkingEffectOps ops = ColorCorrection::fromValues(values).ops();
            return ops.isEmpty() || chain->append(colorOpsPass(ops));
        }));

    // The look of a print in one node: the curves of the Color page, by a few values.
    auto film = std::make_unique<DefinedEffect>(
        QStringLiteral("color.film"), tr("Film Curves"), EffectCategory::Color, filmCurveParameters(),
        [](const std::vector<float>& v, const EffectContext&, EffectChain* chain) {
            const FilmCurve film{{v[3], v[4], v[5]}, {v[6], v[7], v[8]}, {v[9], v[10], v[11]}, v[0], v[1]};
            const GradeCurves curves = film.curves();
            return curves.isIdentity() || chain->append({EffectKernel::GradeCurves, curves.program(v[2] < 0.5F)});
        });
    film->setNote(tr("Contrast, lifted blacks and a color each for shadows, midtones and highlights, as smooth curves in ACEScct."));
    catalog.add(std::move(film));

    catalog.add(std::make_unique<DefinedEffect>(
        QStringLiteral("color.blackWhite"), tr("Black & White"), EffectCategory::Color,
        std::vector<EffectParameter>{
            number(QStringLiteral("amount"), tr("Amount"), 0.0F, 1.0F, 1.0F),
            color(QStringLiteral("tint"), tr("Tint"), {1.0F, 1.0F, 1.0F}, 2.0F)},
        [](const std::vector<float>& v, const EffectContext&, EffectChain* chain) {
            return chain->append({EffectKernel::Monochrome,
                                  {v[0], Rec709Luma[0], Rec709Luma[1], Rec709Luma[2],
                                   v[1], v[2], v[3]}});
        }));
}

} // namespace EffectLibrary
