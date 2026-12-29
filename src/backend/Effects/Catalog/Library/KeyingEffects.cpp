#include "EffectLibrary.h"

#include "backend/Effects/Kernels/KeyingBuilder.h"
#include "backend/Effects/Kernels/MaskOffset.h"
#include "backend/Effects/Stack/MatteRequest.h"
#include "backend/Effects/Stack/PlateRequest.h"

#include <QCoreApplication>
#include <QFileInfo>

#include <cmath>

namespace EffectLibrary {

namespace {

QString tr(const char* text) {
    return QCoreApplication::translate("Effects", text);
}

// Matte inputs of every keyer, joined with its key by the graph compiler
// (EffectKernel::MatteCombine): Core and Holdout keep, Garbage cuts.
std::vector<EffectPort> withMattes(std::vector<EffectPort> ports) {
    ports.push_back({EffectPorts::Garbage, tr("Garbage"), EffectStream::Mask, false});
    ports.push_back({EffectPorts::Holdout, tr("Holdout"), EffectStream::Mask, false});
    ports.push_back({EffectPorts::Core, tr("Core"), EffectStream::Mask, false});
    return ports;
}

EffectPort platePort(int index) {
    EffectPort port{index, tr("Clean Plate"), EffectStream::Image, false};
    port.derived = true;
    return port;
}

EffectParameter screenParameter() {
    return choice(QStringLiteral("screen"), tr("Screen"), {tr("Green"), tr("Blue"), tr("Red")});
}

// The current picture is the wired clean plate, else the picture to make it
// from (EffectPort::derived).
bool completePlate(float screen, const EffectContext& context, EffectChain* chain) {
    if (context.plateWired) {
        return true;
    }
    KeyingBuilder::PlateSettings settings;
    settings.screen = static_cast<KeyingBuilder::Screen>(static_cast<int>(screen));
    settings.erode *= context.pixelScale;
    return KeyingBuilder::appendCleanPlate(chain, settings, context.pictureSize);
}

// Where the footage of an analysis lies in the picture. "Original size"
// needs the size of the footage, which only the media node knows. Of the clip:
// MediaFit::InPlace.
MediaFit analysisFit(const EffectContext& context) {
    const auto fit = static_cast<MediaFit>(context.footage.fit);
    return fit == MediaFit::Original ? MediaFit::Fit : fit;
}

// Keyers: a mask from the picture. 1 = kept.
std::unique_ptr<DefinedEffect> keyer(const char* id, const char* name, std::vector<EffectParameter> parameters,
                                     DefinedEffect::Builder builder) {
    parameters.push_back(choice(QStringLiteral("invert"), tr("Invert"), {tr("Off"), tr("On")}));
    parameters.push_back(addedLater(maskOffsetParameter(QStringLiteral("offset"), 0.0F), 0.0F));
    parameters.push_back(addedLater(maskSoftnessParameter(QStringLiteral("edgeSoftness")), 0.0F));
    auto effect = std::make_unique<DefinedEffect>(
        QString::fromLatin1(id), tr(name), EffectCategory::Keying, std::move(parameters),
        [key = std::move(builder)](const std::vector<float>& v, const EffectContext& context, EffectChain* chain) {
            return key(v, context, chain) && MaskOffset::append(chain, v[v.size() - 2], v.back());
        });
    effect->setPorts(withMattes({{EffectPorts::Main, tr("Picture"), EffectStream::Image, true}}), EffectStream::Mask);
    return effect;
}

std::unique_ptr<DefinedEffect> lumaKeyer() {
    const QString limit = QStringLiteral("limit");
    return keyer(
        "mask.luma", "Luma Keyer",
        {number(QStringLiteral("low"), tr("Low"), 0.0F, 20.0F, 0.5F),
         number(QStringLiteral("lowSoftness"), tr("Low Softness"), 0.0F, 10.0F, 0.1F),
         choice(limit, tr("Upper Limit"), {tr("Off"), tr("On")}),
         visibleIf(number(QStringLiteral("high"), tr("High"), 0.0F, 20.0F, 1.0F), limit, {1}),
         visibleIf(number(QStringLiteral("highSoftness"), tr("High Softness"), 0.0F, 10.0F, 0.1F), limit,
                   {1})},
        [](const std::vector<float>& v, const EffectContext&, EffectChain* chain) {
            const float high = v[2] > 0.5F ? v[3] : 1e30F;
            return chain->append({EffectKernel::Keyer,
                                  {0.0F, Rec709Luma[0], Rec709Luma[1], Rec709Luma[2], v[0], v[1], high,
                                   v[4], v[5]}});
        });
}

std::unique_ptr<DefinedEffect> chromaKeyer() {
    return keyer(
        "mask.chroma", "Chroma Keyer",
        {color(QStringLiteral("key"), tr("Key Color"), {0.05F, 0.6F, 0.1F}),
         number(QStringLiteral("tolerance"), tr("Tolerance"), 0.0F, 1.0F, 0.15F),
         number(QStringLiteral("softness"), tr("Softness"), 0.0F, 1.0F, 0.15F)},
        [](const std::vector<float>& v, const EffectContext&, EffectChain* chain) {
            return chain->append(
                {EffectKernel::Keyer, {1.0F, v[0], v[1], v[2], v[3], v[4], 0.0F, 0.0F, v[5]}});
        });
}


std::unique_ptr<DefinedEffect> node(const char* id, const char* name, std::vector<EffectParameter> parameters,
                                    DefinedEffect::Builder builder, bool timeDependent = false) {
    return std::make_unique<DefinedEffect>(QString::fromLatin1(id), tr(name), EffectCategory::Keying,
                                           std::move(parameters), std::move(builder), timeDependent);
}

// The key per pixel against the screen behind it: uneven lighting, folds
// and shadows of the screen cancel out.
std::unique_ptr<DefinedEffect> imageBasedKeyer() {
    auto effect = node(
        "key.ibk", "Image-Based Keyer",
        {screenParameter(), number(QStringLiteral("weightA"), tr("Red / Green Weight"), 0.0F, 2.0F, 0.5F),
         number(QStringLiteral("weightB"), tr("Blue / Green Weight"), 0.0F, 2.0F, 0.5F),
         number(QStringLiteral("black"), tr("Black Clip"), 0.0F, 1.0F, 0.02F),
         number(QStringLiteral("white"), tr("White Clip"), 0.0F, 1.0F, 0.98F)},
        [](const std::vector<float>& v, const EffectContext& context, EffectChain* chain) {
            return completePlate(v[0], context, chain) &&
                   chain->append({EffectKernel::ImageKey, {v[0], v[1], v[2], v[3], std::max(v[4], v[3] + 1e-3F)}});
        });
    effect->setPorts(withMattes({{EffectPorts::Main, tr("Picture"), EffectStream::Image, true},
                                 platePort(EffectPorts::Second)}),
                     EffectStream::Image);
    return effect;
}

std::unique_ptr<DefinedEffect> cleanPlate() {
    const QString source = QStringLiteral("temporal");
    auto effect = node(
        "key.plate", "Clean Plate",
        {screenParameter(), number(QStringLiteral("threshold"), tr("Threshold"), 0.0F, 1.0F, 0.4F),
         number(QStringLiteral("softness"), tr("Softness"), 0.0F, 1.0F, 0.2F),
         number(QStringLiteral("erode"), tr("Erode Screen"), 0.0F, 64.0F, 4.0F, tr("px")),
         number(QStringLiteral("blur"), tr("Smooth"), 0.0F, 200.0F, 0.0F, tr("px")),
         addedLater(choice(source, tr("Covered Screen from"), {tr("This frame"), tr("Neighboring frames")}), 0.0F),
         addedLater(visibleIf(number(QStringLiteral("range"), tr("Frame Range ±"), 1.0F, 60.0F, 10.0F, tr("frames")),
                              source, {1}), 10.0F),
         addedLater(number(QStringLiteral("grain"), tr("Grain"), 0.0F, 2.0F, 0.0F), 0.0F)},
        [](const std::vector<float>& v, const EffectContext& context, EffectChain* chain) {
            KeyingBuilder::PlateSettings settings{
                static_cast<KeyingBuilder::Screen>(static_cast<int>(v[0])), v[1], v[2], v[3], v[4], v[7], {}};
            if (v[5] > 0.5F && context.footage.valid) {
                settings.temporal = KeyingBuilder::PlateSettings::Temporal{
                    {context.footage.media, static_cast<int>(v[0]), v[1], v[2], static_cast<int>(std::lround(v[6]))},
                    context.sourceFrame + context.footage.offset,
                    analysisFit(context)};
            }
            return KeyingBuilder::appendCleanPlate(chain, settings, context.pictureSize);
        },
        true);
    effect->setPorts({{EffectPorts::Main, tr("Picture"), EffectStream::Image, true}}, EffectStream::Image);
    effect->setUsesFootage(true); // the neighbouring frames
    effect->setNote(tr("Covered in every frame? No frame shows the screen there. Drag a clean reference picture (the "
                       "empty screen, framed like the shot) from the Media Bin into the graph and connect it to the "
                       "Clean Plate input of the keyer instead of this node."));
    return effect;
}

// Guided filter: the matte follows the edges of the picture. An open Matte
// port refines the picture's own alpha.
std::unique_ptr<DefinedEffect> matteRefine() {
    const QString trimap = QStringLiteral("trimap");
    auto effect = node(
        "key.refine", "Matte Refine",
        {number(QStringLiteral("radius"), tr("Radius"), 1.0F, 256.0F, 12.0F, tr("px")),
         number(QStringLiteral("detail"), tr("Edge Contrast"), 0.001F, 1.0F, 0.03F),
         number(QStringLiteral("strength"), tr("Strength"), 0.0F, 1.0F, 1.0F),
         choice(trimap, tr("Trimap"), {tr("Off"), tr("Around the edge")}, 1),
         visibleIf(number(QStringLiteral("band"), tr("Unknown Band"), 1.0F, 128.0F, 16.0F, tr("px")), trimap, {1})},
        [](const std::vector<float>& v, const EffectContext&, EffectChain* chain) {
            return chain->append({EffectKernel::MatteCombine, {static_cast<float>(MatteInput::Replace), 0.0F}}) &&
                   KeyingBuilder::appendRefine(chain, {v[0], v[1], v[2], v[3] > 0.5F ? std::max(v[4], 1.0F) : 0.0F});
        });
    EffectPort matte{EffectPorts::Second, tr("Matte"), EffectStream::Mask, false};
    matte.derived = true;
    effect->setPorts({{EffectPorts::Main, tr("Picture"), EffectStream::Image, true}, matte}, EffectStream::Image);
    return effect;
}

// C = a F + (1 - a) B solved for F; where the alpha is too small for that,
// F comes from the nearest solid pixels.
std::unique_ptr<DefinedEffect> colorUnmix() {
    const QString method = QStringLiteral("method");
    auto effect = node(
        "key.unmix", "Color Unmix",
        {screenParameter(),
         choice(method, tr("Method"), {tr("Combined"), tr("Closed form"), tr("Extrapolate solid colors")}),
         visibleIf(number(QStringLiteral("confidence"), tr("Trust from Alpha"), 0.01F, 1.0F, 0.3F), method, {0}),
         number(QStringLiteral("solid"), tr("Solid from Alpha"), 0.1F, 1.0F, 0.95F),
         number(QStringLiteral("radius"), tr("Reach"), 1.0F, 512.0F, 32.0F, tr("px"))},
        [](const std::vector<float>& v, const EffectContext& context, EffectChain* chain) {
            if (!completePlate(v[0], context, chain)) {
                return false;
            }
            chain->append({EffectKernel::Push, {}});
            chain->recall(1); // the keyed picture
            return KeyingBuilder::appendEdgeExtend(chain, v[3], v[4], 1.0F) &&
                   chain->append({EffectKernel::Unmix, {v[2], v[1]}});
        });
    effect->setPorts({{EffectPorts::Main, tr("Keyed Picture"), EffectStream::Image, true},
                      platePort(EffectPorts::Second)},
                     EffectStream::Image);
    return effect;
}

std::unique_ptr<DefinedEffect> despill() {
    return node("key.despill", "Despill",
                {screenParameter(),
                 choice(QStringLiteral("algorithm"), tr("Algorithm"),
                        {tr("Average"), tr("Maximum"), tr("Limit to Red"), tr("Limit to Green"),
                         tr("Limit to Blue"), tr("Hue shift")}),
                 number(QStringLiteral("amount"), tr("Amount"), 0.0F, 1.0F, 1.0F),
                 number(QStringLiteral("limit"), tr("Limit"), 0.0F, 2.0F, 1.0F),
                 number(QStringLiteral("luminance"), tr("Keep Luminance"), 0.0F, 1.0F, 1.0F)},
                [](const std::vector<float>& v, const EffectContext&, EffectChain* chain) {
                    return chain->append({EffectKernel::Despill, {v[0], v[1], v[2], v[3], v[4]}});
                });
}

// What differs from the clean plate goes straight onto the new background:
// brighter detail is added, darker detail multiplies.
std::unique_ptr<DefinedEffect> additiveKeyer() {
    auto effect = node(
        "key.additive", "Additive Keyer",
        {screenParameter(), number(QStringLiteral("highlights"), tr("Highlights (Plus)"), 0.0F, 4.0F, 1.0F),
         number(QStringLiteral("shadows"), tr("Shadows (Multiply)"), 0.0F, 1.0F, 1.0F),
         number(QStringLiteral("threshold"), tr("Noise Threshold"), 0.0F, 0.5F, 0.01F),
         number(QStringLiteral("saturation"), tr("Saturation"), 0.0F, 1.0F, 0.0F)},
        [](const std::vector<float>& v, const EffectContext& context, EffectChain* chain) {
            return completePlate(v[0], context, chain) &&
                   chain->append({EffectKernel::AdditiveKey, {v[1], v[2], v[3], v[4]}});
        });
    effect->setPorts({{EffectPorts::Main, tr("Background"), EffectStream::Image, true},
                      {EffectPorts::Second, tr("Picture"), EffectStream::Image, true},
                      {EffectPorts::Mask, tr("Mask"), EffectStream::Mask, false},
                      platePort(EffectPorts::Plate)},
                     EffectStream::Image);
    return effect;
}

std::unique_ptr<DefinedEffect> edgeExtend() {
    return node("key.edge", "Edge Extend",
                {number(QStringLiteral("solid"), tr("Solid from Alpha"), 0.1F, 1.0F, 0.95F),
                 number(QStringLiteral("radius"), tr("Reach"), 1.0F, 512.0F, 32.0F, tr("px")),
                 number(QStringLiteral("amount"), tr("Amount"), 0.0F, 1.0F, 1.0F)},
                [](const std::vector<float>& v, const EffectContext&, EffectChain* chain) {
                    return KeyingBuilder::appendEdgeExtend(chain, v[0], v[1], v[2]);
                });
}

// The light behind a foreground falls around its edges.
std::unique_ptr<DefinedEffect> lightWrap() {
    auto effect = node("key.lightwrap", "Light Wrap",
                       {number(QStringLiteral("width"), tr("Width"), 0.5F, 200.0F, 12.0F, tr("px")),
                        number(QStringLiteral("diffuse"), tr("Background Blur"), 0.0F, 200.0F, 24.0F, tr("px")),
                        number(QStringLiteral("amount"), tr("Intensity"), 0.0F, 10.0F, 0.5F),
                        number(QStringLiteral("threshold"), tr("Only Brighter Than"), 0.0F, 100.0F, 0.0F),
                        choice(QStringLiteral("mode"), tr("Mode"), {tr("Plus"), tr("Screen")})},
                       [](const std::vector<float>& v, const EffectContext& context, EffectChain* chain) {
                           if (!context.plateWired || v[2] == 0.0F) {
                               chain->recall();
                               return chain->append({EffectKernel::Shuffle, {4.0F, 5.0F, 6.0F, 7.0F}}); // the foreground as it is
                           }
                           if (!chain->appendGaussian(v[1])) {
                               return false;
                           }
                           chain->append({EffectKernel::Push, {}});
                           chain->recall(1); // the foreground, below its background
                           return chain->appendGaussian(v[0]) && chain->append({EffectKernel::LightWrap, {v[2], v[3], v[4]}});
                       });
    effect->setPorts({{EffectPorts::Main, tr("Foreground"), EffectStream::Image, true},
                      {EffectPorts::Second, tr("Background"), EffectStream::Image, false},
                      {EffectPorts::Mask, tr("Mask"), EffectStream::Mask, false}},
                     EffectStream::Image);
    effect->setNote(tr("The foreground with the light of the background around its edges; its alpha stays. Merge it over the same background."));
    return effect;
}

std::unique_ptr<DefinedEffect> edgeBlur() {
    return node("key.edgeblur", "Edge Blur",
                {number(QStringLiteral("size"), tr("Size"), 0.0F, 100.0F, 3.0F, tr("px")), number(QStringLiteral("amount"), tr("Amount"), 0.0F, 1.0F, 1.0F)},
                [](const std::vector<float>& v, const EffectContext&, EffectChain* chain) {
                    if (v[0] <= 0.0F || v[1] <= 0.0F) {
                        return true;
                    }
                    chain->append({EffectKernel::Push, {}});
                    return chain->appendGaussian(v[0]) && chain->append({EffectKernel::EdgeMix, {v[1]}});
                });
}

// The alpha a network finds in the footage (backend/Matting). It reads the
// decoded frame, not the picture that arrives. Without a model file the
// bundled network runs.
std::unique_ptr<DefinedEffect> aiCoreMatte() {
    auto effect = std::make_unique<DefinedEffect>(
        QStringLiteral("key.ai"), tr("AI Core Matte"), EffectCategory::Keying,
        std::vector<EffectParameter>{
            file(QStringLiteral("model"), tr("Model (empty: built-in)"), tr("ncnn models (*.param);;All files (*)")),
            number(QStringLiteral("size"), tr("Analysis Size"), 128.0F, 2048.0F, 512.0F),
            choice(QStringLiteral("range"), tr("Input Values"), {tr("0 to 1"), tr("−1 to 1"), tr("ImageNet")}, 1)},
        [](const std::vector<float>& v, const EffectContext& context, EffectChain* chain) {
            if (!context.footage.valid) {
                return true; // a generator: the picture stays
            }
            return chain->appendMatte({context.footage.media, context.text, static_cast<int>(std::lround(v[0])),
                                       static_cast<MatteRequest::Range>(static_cast<int>(v[1]))},
                                      context.guides, context.sourceFrame + context.footage.offset,
                                      analysisFit(context));
        },
        true);
    EffectPort trimap{EffectPorts::Second, tr("Trimap"), EffectStream::Mask, false};
    trimap.guide = true;
    effect->setPorts(withMattes({{EffectPorts::Main, tr("Footage"), EffectStream::Image, true}, trimap}),
                     EffectStream::Image);
    effect->setUsesFootage(true);
    // Only the message below the parameters, no curve.
    effect->setCurve([](const std::vector<float>&, const QString& model, QString* error,
                        const MathFrame&) -> std::optional<MathCurve> {
        if (error && !model.isEmpty() && !QFileInfo::exists(model)) {
            *error = tr("The model file does not exist.");
        }
        return std::nullopt;
    });
    return effect;
}

} // namespace

void addKeyingEffects(EffectCatalog& catalog) {
    catalog.add(imageBasedKeyer());
    catalog.add(lumaKeyer());
    catalog.add(chromaKeyer());
    catalog.add(cleanPlate());
    catalog.add(matteRefine());
    catalog.add(colorUnmix());
    catalog.add(despill());
    catalog.add(additiveKeyer());
    catalog.add(edgeExtend());
    catalog.add(edgeBlur());
    catalog.add(lightWrap());
    catalog.add(aiCoreMatte());
}

} // namespace EffectLibrary
