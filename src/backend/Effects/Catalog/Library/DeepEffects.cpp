#include "EffectLibrary.h"

#include "backend/Deep/DeepRecipe.h"

#include <QObject>

#include <algorithm>
#include <array>
#include <cmath>

// Deep nodes: pictures with any number of samples per pixel. A node says which step
// of a DeepRecipe it is (EffectDefinition::deepNode); the graph compiler strings the
// steps together and the GPU runs them (RenderCore/Deep).

namespace EffectLibrary {
namespace {

QString tr(const char* text) { return QObject::tr(text); }

using Values = std::vector<float>;

void add(EffectCatalog& catalog, const char* id, const char* name, std::vector<EffectParameter> parameters,
         std::vector<EffectPort> ports, DefinedEffect::DeepBuilder builder, const QString& note = {}) {
    auto node = std::make_unique<DefinedEffect>(
        QString::fromLatin1(id), tr(name), EffectCategory::Deep, std::move(parameters),
        [](const Values&, const EffectContext&, EffectChain*) { return true; }, true);
    node->setPorts(std::move(ports), EffectStream::Deep);
    node->setDeep(std::move(builder));
    node->setNote(note);
    catalog.add(std::move(node));
}

EffectPort deepIn(int index = EffectPorts::Main, const char* label = "Deep") {
    return {index, tr(label), EffectStream::Deep, true};
}

// Saturation (greys stay, by Rec. 709 weights), then the hue turned around grey.
std::array<float, 9> saturationAndHue(float saturation, float degrees) {
    constexpr std::array<float, 3> Weights{0.2126F, 0.7152F, 0.0722F};
    const float angle = degrees * 3.14159265358979F / 180.0F;
    const float c = std::cos(angle);
    const float along = (1.0F - c) / 3.0F;
    const float s = std::sin(angle) / std::sqrt(3.0F);
    const float hue[3][3] = {{c + along, along - s, along + s}, {along + s, c + along, along - s}, {along - s, along + s, c + along}};
    std::array<float, 9> result{};
    for (std::size_t row = 0; row < 3; ++row) {
        for (std::size_t column = 0; column < 3; ++column) { // the rows of `hue` sum to 1
            result[row * 3 + column] = hue[row][column] * saturation + Weights[column] * (1.0F - saturation);
        }
    }
    return result;
}

EffectParameter spaceName(const char* id, const char* label, int line) {
    EffectParameter parameter = text(QString::fromLatin1(id), tr(label), QString());
    parameter.line = line;
    parameter.section = tr("Color Space");
    return parameter;
}

} // namespace

void addDeepEffects(EffectCatalog& catalog) {
    add(catalog, "deep.read", "Deep Read",
        {file(QStringLiteral("file"), tr("Deep EXR (empty: the clip)"), tr("OpenEXR (*.exr);;All files (*)"))}, {},
        [](const Values&, const EffectContext&, DeepRecipeNode* node) { node->op = DeepOp::File; },
        tr("The samples of a deep EXR, in scanlines or tiles. A number in the name as %04d or #### reads a sequence."));

    add(catalog, "deep.fromimage", "Deep From Image",
        {choice(QStringLiteral("distance"), tr("Distance"), {tr("depth.Z"), tr("Constant")}),
         visibleIf(number(QStringLiteral("constant"), tr("Constant Distance"), 0.001F, 100000.0F, 10.0F, QStringLiteral("m")),
                   QStringLiteral("distance"), {1}),
         stepped(number(QStringLiteral("offset"), tr("Offset"), -10000.0F, 10000.0F, 0.0F, QStringLiteral("m")), 0.1F, -10.0F, 10.0F),
         stepped(number(QStringLiteral("thickness"), tr("Thickness"), 0.0F, 10000.0F, 0.0F, QStringLiteral("m")), 0.1F, 0.0F, 10.0F)},
        {{EffectPorts::Main, tr("Picture"), EffectStream::Image, true}, {EffectPorts::Second, tr("Depth"), EffectStream::Image, false}},
        [](const Values& v, const EffectContext&, DeepRecipeNode* node) {
            node->op = DeepOp::Picture;
            node->values[DeepPictureValues::Offset] = v[2];
            node->values[DeepPictureValues::Thickness] = v[3];
            node->constantDistance = v[0] > 0.5F ? v[1] : 0.0F;
        },
        tr("One sample per pixel at the layer depth.Z of Depth, or of the picture itself while Depth is open. "
           "Where there is no distance the sample lies behind everything."));

    std::vector<EffectParameter> grade{
        number(QStringLiteral("exposure"), tr("Exposure"), -10.0F, 10.0F, 0.0F, QStringLiteral("EV")),
        color(QStringLiteral("gain"), tr("Gain"), {1.0F, 1.0F, 1.0F}, 8.0F),
        color(QStringLiteral("lift"), tr("Lift"), {0.0F, 0.0F, 0.0F}),
        number(QStringLiteral("gamma"), tr("Gamma"), 0.1F, 5.0F, 1.0F),
        number(QStringLiteral("saturation"), tr("Saturation"), 0.0F, 4.0F, 1.0F),
        number(QStringLiteral("hue"), tr("Hue"), -180.0F, 180.0F, 0.0F, QStringLiteral("°")),
        number(QStringLiteral("temperature"), tr("Temperature"), -1.0F, 1.0F, 0.0F),
        number(QStringLiteral("tint"), tr("Tint"), -1.0F, 1.0F, 0.0F),
        spaceName("from", "From", 0),
        spaceName("to", "To", 1)};
    add(catalog, "deep.colorcorrect", "Deep Color Correct", std::move(grade), {deepIn()},
        [](const Values& v, const EffectContext& context, DeepRecipeNode* node) {
            namespace At = DeepGradeValues;
            node->op = DeepOp::Grade;
            const float exposure = std::exp2(v[0]);
            // Warm: red up and blue down. Tint: magenta up, green down.
            const std::array<float, 3> balance{std::exp2(0.5F * v[10] + 0.25F * v[11]), std::exp2(-0.5F * v[11]),
                                               std::exp2(-0.5F * v[10] + 0.25F * v[11])};
            for (std::size_t c = 0; c < 3; ++c) {
                node->values[At::Gain + c] = v[1 + c] * exposure * balance[c];
                node->values[At::Lift + c] = v[4 + c];
                node->values[At::Power + c] = 1.0F / std::max(v[7], 0.01F);
            }
            const std::array<float, 9> matrix = saturationAndHue(v[8], v[9]);
            std::copy(matrix.begin(), matrix.end(), node->values.begin() + At::Matrix);
            node->from = context.text.section(QLatin1Char('\n'), 0, 0).trimmed().toStdString();
            node->to = context.text.section(QLatin1Char('\n'), 1, 1).trimmed().toStdString();
        },
        tr("Grades the straight color of every sample; distances and alpha stay. From and To are names of the OCIO "
           "configuration (both empty: no conversion)."));

    add(catalog, "deep.recolor", "Deep Recolor", {toggle(QStringLiteral("alpha"), tr("Take Alpha Too"))},
        {deepIn(), {EffectPorts::Second, tr("Picture"), EffectStream::Image, true}},
        [](const Values& v, const EffectContext&, DeepRecipeNode* node) {
            node->op = DeepOp::Recolor;
            node->values[0] = v[0];
        },
        tr("The colors of a picture graded in 2D onto the samples it came from."));

    add(catalog, "deep.merge", "Deep Merge", {choice(QStringLiteral("operation"), tr("Operation"), {tr("Over"), tr("Holdout")})},
        {deepIn(EffectPorts::Main, "A"), {EffectPorts::Second, tr("B"), EffectStream::Deep, false}},
        [](const Values& v, const EffectContext&, DeepRecipeNode* node) { node->op = v[0] > 0.5F ? DeepOp::Holdout : DeepOp::Merge; },
        tr("Over: the samples of both by distance. Holdout: A where B does not cover it. Volumes that overlap are cut "
           "where one begins or ends."));

    add(catalog, "deep.transform", "Deep Transform",
        {stepped(number(QStringLiteral("x"), tr("X"), -16384.0F, 16384.0F, 0.0F, QStringLiteral("px")), 1.0F, -1000.0F, 1000.0F),
         stepped(number(QStringLiteral("y"), tr("Y"), -16384.0F, 16384.0F, 0.0F, QStringLiteral("px")), 1.0F, -1000.0F, 1000.0F),
         stepped(number(QStringLiteral("offsetZ"), tr("Z Offset"), -10000.0F, 10000.0F, 0.0F, QStringLiteral("m")), 0.1F, -10.0F, 10.0F),
         number(QStringLiteral("scaleZ"), tr("Z Scale"), 0.001F, 1000.0F, 1.0F),
         addedLater(number(QStringLiteral("scale"), tr("Scale"), 0.01F, 100.0F, 1.0F), 1.0F)},
        {deepIn()},
        [](const Values& v, const EffectContext& context, DeepRecipeNode* node) {
            namespace At = DeepPlaceValues;
            node->op = DeepOp::Place;
            const float aspect = context.pictureAspect > 0.0F ? context.pictureAspect : 16.0F / 9.0F;
            const float height = context.pictureSize.isEmpty() ? 1080.0F * context.pixelScale : static_cast<float>(context.pictureSize.height());
            const float width = context.pictureSize.isEmpty() ? height * aspect : static_cast<float>(context.pictureSize.width());
            node->values[At::Right] = v[0] / width;
            node->values[At::Up] = v[1] / height;
            node->values[At::Scale] = v[3];
            node->values[At::Offset] = v[2];
            node->values[At::Size] = v[4];
        },
        tr("Moves by any share of a pixel and scales about the middle. Samples that come to lie over two pixels are in both, "
           "each with its share of the alpha: flat it is what a 2D transform gives."));

    add(catalog, "deep.crop", "Deep Crop",
        {number(QStringLiteral("near"), tr("Near"), 0.0F, 100000.0F, 0.0F, QStringLiteral("m")),
         number(QStringLiteral("far"), tr("Far"), 0.0F, 100000.0F, 100000.0F, QStringLiteral("m"))},
        {deepIn()},
        [](const Values& v, const EffectContext&, DeepRecipeNode* node) {
            node->op = DeepOp::Crop;
            node->values[0] = v[0];
            node->values[1] = v[1];
        },
        tr("Keeps what lies between Near and Far; volumes are cut there."));

    // Not a step: its input as a picture. Every picture port does the same.
    auto flat = std::make_unique<DefinedEffect>(
        QStringLiteral("deep.toimage"), tr("Deep To Image"), EffectCategory::Deep, std::vector<EffectParameter>{},
        [](const Values&, const EffectContext&, EffectChain*) { return true; }, true);
    flat->setPorts({deepIn()}, EffectStream::Image);
    flat->setNote(tr("The samples as a camera sees them, in 32 bit, with the distance of the nearest as layer depth.Z "
                     "and what it carries of a 3D render as normal.XYZ, position.XYZ and velocity.XY."));
    catalog.add(std::move(flat));
}

} // namespace EffectLibrary
