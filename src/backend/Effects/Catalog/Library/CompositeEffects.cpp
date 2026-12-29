#include "EffectLibrary.h"
#include "TransformMotion.h"

#include "backend/Effects/Kernels/PixelMathKernel.h"

#include <QCoreApplication>

#include <cmath>
#include <cstdint>

namespace EffectLibrary {

namespace {

QString tr(const char* text) {
    return QCoreApplication::translate("Effects", text);
}

EffectParameter channel(const char* id, const char* label, int defaultIndex = 1) {
    return choice(QString::fromLatin1(id), tr(label), {tr("Off"), tr("On")}, defaultIndex);
}

// Four On/Off values from `first` on as the channel mask of the kernels.
float channelMask(const std::vector<float>& v, std::size_t first) {
    float mask = 0.0F;
    for (int c = 0; c < 4; ++c) {
        mask += v[first + static_cast<std::size_t>(c)] > 0.5F ? static_cast<float>(1 << c) : 0.0F;
    }
    return mask;
}

// Pixel Math: a formula per pixel and channel over two pictures, unbounded
// (kernel PixelMath, the programs of the Math node).
std::unique_ptr<DefinedEffect> pixelMathNode() {
    static const char* const Formulas[] = {"a+b",      "a-b",      "a*b",  "a/b", "min(a,b)",
                                           "max(a,b)", "pow(a,b)", "a*k1+k2"};
    constexpr int Custom = static_cast<int>(std::size(Formulas));
    const QString operation = QStringLiteral("operation");
    const auto constant = [&](const char* id, const char* label, float value) {
        return visibleIf(number(QString::fromLatin1(id), tr(label), -1000.0F, 1000.0F, value), operation,
                         {Custom - 1, Custom});
    };
    const auto compile = [](const std::vector<float>& v, const QString& expression, QString* error,
                            const MathFrame& frame) {
        const int kind = static_cast<int>(v[0]);
        return MathCurve::compile(kind < Custom ? QString::fromLatin1(Formulas[kind]) : expression,
                                  EffectKernels::pixelSymbols({v[5], v[6], v[7]}, frame), error);
    };
    auto effect = std::make_unique<DefinedEffect>(
        QStringLiteral("composite.math"), tr("Pixel Math"), EffectCategory::Composite,
        std::vector<EffectParameter>{
            choice(operation, tr("Operation"),
                   {tr("A + B"), tr("A − B"), tr("A × B"), tr("A ÷ B"), tr("Minimum"), tr("Maximum"),
                    tr("A to the power B"), tr("A × k1 + k2"), tr("Custom")}),
            visibleIf(text(QStringLiteral("expression"), tr("f(a, b) ="), QStringLiteral("a*k1+b*k2")),
                      operation, {Custom}),
            channel("channelR", "Red"), channel("channelG", "Green"), channel("channelB", "Blue"),
            channel("channelA", "Alpha", 0), constant("k1", "k1", 1.0F), constant("k2", "k2", 0.0F),
            constant("k3", "k3", 0.0F)},
        [compile](const std::vector<float>& v, const EffectContext& context, EffectChain* chain) {
            const std::optional<MathCurve> program = compile(v, context.text, nullptr, context.mathFrame());
            if (!program) {
                return false;
            }
            std::vector<float> parameters{channelMask(v, 1)};
            parameters.insert(parameters.end(), program->program().begin(), program->program().end());
            return chain->append({EffectKernel::PixelMath, std::move(parameters)});
        });
    effect->setPorts({{EffectPorts::Main, tr("A"), EffectStream::Image, true},
                      {EffectPorts::Second, tr("B"), EffectStream::Image, false},
                      {EffectPorts::Mask, tr("Mask"), EffectStream::Mask, false}},
                     EffectStream::Image);
    effect->setCurve([compile](const std::vector<float>& v, const QString& expression, QString* error,
                               const MathFrame& frame) -> std::optional<MathCurve> {
        (void)compile(v, expression, error, frame);
        return std::nullopt; // no curve to plot, only the error
    });
    return effect;
}

// Most pictures of a growing list, without the ones that have a port of their own.
constexpr int ListedPictures = 63;

// Nodes that choose from any number of pictures or lay them out; the compiler
// fetches the pictures (GraphCompiler::compileList).
void addListNodes(EffectCatalog& catalog) {
    const auto add = [&catalog](const char* id, const QString& name, ListRole role, std::vector<EffectParameter> parameters) {
        auto node = std::make_unique<DefinedEffect>(
            QString::fromLatin1(id), name, EffectCategory::Composite, std::move(parameters),
            [](const std::vector<float>&, const EffectContext&, EffectChain*) { return true; });
        node->setPorts({{EffectPorts::Main, tr("Input 1"), EffectStream::Image, false}}, EffectStream::Image);
        node->setInputList({ListedPictures, {0, tr("Input %1"), EffectStream::Image, false}, EffectPorts::Count, 2, 1}, role);
        catalog.add(std::move(node));
    };
    const auto whole = [](EffectParameter parameter) {
        parameter.decimals = 0;
        parameter.step = 1.0F;
        return parameter;
    };
    constexpr float Most = ListedPictures + 1;
    add("composite.switch", tr("Switch"), ListRole::Switch, {whole(number(QStringLiteral("which"), tr("Input"), 1.0F, Most, 1.0F))});
    add("composite.dissolve", tr("Dissolve"), ListRole::Dissolve, {number(QStringLiteral("which"), tr("Input"), 1.0F, Most, 1.0F)});
    add("composite.contactsheet", tr("Contact Sheet"), ListRole::Sheet,
        {whole(number(QStringLiteral("columns"), tr("Columns (0: by itself)"), 0.0F, 16.0F, 0.0F)),
         number(QStringLiteral("gap"), tr("Gap"), 0.0F, 0.5F, 0.02F)});
}

} // namespace

QStringList mergeModeNames() {
    return {tr("Over"), tr("Under"), tr("Add"), tr("Subtract"), tr("Multiply"), tr("Screen"), tr("Difference"),
            tr("Lighten (max)"), tr("Darken (min)"), tr("In"), tr("Out"), tr("Atop"), tr("Overlay"),
            tr("Soft Light"), tr("Hard Light"), tr("Divide (A ÷ B)"), tr("Hypot"), tr("Mask (B inside A)"),
            tr("Stencil (B outside A)")};
}

void addCompositeEffects(EffectCatalog& catalog) {
    // Merge: foreground (A) onto background (B) on the GPU, premultiplied
    // and unclamped (EffectKernel::Merge). A mask limits the merge: outside
    // it the background stays as it is. More foregrounds go on top one after the
    // other, each merged with the same settings.
    // A tracker wired into Motion moves the foreground before it is merged
    // (Match-Move: it follows the background's camera; Stabilize: the
    // inverse); the background is never resampled. A transform upstream of
    // the foreground concatenates with it (one resampling), and so does the
    // merge's own transform of the foreground.
    auto merge = std::make_unique<DefinedEffect>(
        QStringLiteral("composite.merge"), tr("Merge"), EffectCategory::Composite,
        std::vector<EffectParameter>{
            choice(QStringLiteral("mode"), tr("Mode"),
                   mergeModeNames()),
            number(QStringLiteral("mix"), tr("Mix"), 0.0F, 1.0F, 1.0F),
            choice(QStringLiteral("motionMode"), tr("Foreground Motion"),
                   {tr("Match-Move"), tr("Stabilize (inverse)")}),
            choice(QStringLiteral("edge"), tr("Foreground Edge"),
                   {tr("Transparent"), tr("Clamp"), tr("Mirror"), tr("Crop (zoom)")}),
            choice(QStringLiteral("filter"), tr("Foreground Filter"),
                   {tr("Bilinear"), tr("Bicubic")}, 1),
            visibleIf(number(QStringLiteral("cropZoom"), tr("Crop Zoom"), 1.0F, 4.0F, 1.0F),
                      QStringLiteral("edge"), {static_cast<int>(TransformEdge::Crop)}),
            number(QStringLiteral("translateX"), tr("Foreground X"), -4.0F, 4.0F, 0.0F, tr("heights")),
            number(QStringLiteral("translateY"), tr("Foreground Y"), -4.0F, 4.0F, 0.0F, tr("heights")),
            number(QStringLiteral("rotation"), tr("Foreground Rotation"), -180.0F, 180.0F, 0.0F,
                   QStringLiteral("°")),
            number(QStringLiteral("scaleX"), tr("Foreground Scale X"), 0.01F, 10.0F, 1.0F),
            number(QStringLiteral("scaleY"), tr("Foreground Scale Y"), 0.01F, 10.0F, 1.0F),
            channel("channelR", "Red"), channel("channelG", "Green"), channel("channelB", "Blue"),
            channel("channelA", "Alpha"),
            choice(QStringLiteral("colorMath"), tr("Color Math"),
                   {tr("Premultiplied"), tr("Unpremultiplied")}),
            addedLater(choice(QStringLiteral("transparentRgb"), tr("RGB where transparent"),
                              {tr("Black"), tr("Keep background")}, 1),
                       0.0F)},
        [](const std::vector<float>& v, const EffectContext& context, EffectChain* chain) {
            MotionParameters manual;
            manual.tx = v[MergeValues::TranslateX];
            manual.ty = v[MergeValues::TranslateY];
            manual.rotation = v[MergeValues::Rotation];
            manual.scaleX = v[MergeValues::ScaleX];
            manual.scaleY = v[MergeValues::ScaleY];
            MotionMatrix motion = manual.matrix();
            if (context.motion || !motion.isIdentity()) {
                // The foreground is the current picture here.
                if (context.motion) {
                    motion = motion * TransformMotion::applied(
                                          *context.motion,
                                          static_cast<int>(std::lround(v[MergeValues::MotionMode])), 1.0F);
                }
                if (!TransformMotion::append(chain, motion,
                                             static_cast<int>(std::lround(v[MergeValues::Edge])),
                                             static_cast<int>(std::lround(v[MergeValues::Filter])),
                                             v[MergeValues::CropZoom])) {
                    return false;
                }
            }
            return chain->append({EffectKernel::Merge,
                                  {v[0], v[1], channelMask(v, MergeValues::ChannelR),
                                   v[MergeValues::ColorMath], v[MergeValues::TransparentRgb]}});
        });
    merge->setPorts({{EffectPorts::Main, tr("Background"), EffectStream::Image, true},
                     {EffectPorts::Second, tr("Foreground"), EffectStream::Image, true, false, {}, EffectPorts::Count},
                     {EffectPorts::Mask, tr("Mask"), EffectStream::Mask, false},
                     {EffectPorts::Motion, tr("Motion"), EffectStream::Transform, false}},
                    EffectStream::Image);
    merge->setInputList({ListedPictures, {0, tr("Foreground %1"), EffectStream::Image, false}, EffectPorts::Count, 2, 0});
    catalog.add(std::move(merge));
    addListNodes(catalog);
    catalog.add(pixelMathNode());

    // Media: a still or video of the project (dropped from the Media Bin,
    // EffectInstance::media) as a picture of the graph, e.g. the Background
    // of a merge. A generator with an image output; video only (its sound
    // never reaches the mixer). Time = the clip's source frame plus the
    // offset, mapped onto the media's own rate by the caller.
    auto media = std::make_unique<DefinedEffect>(
        QStringLiteral("composite.media"), tr("Media"), EffectCategory::Composite,
        std::vector<EffectParameter>{
            choice(QStringLiteral("fit"), tr("Fit"),
                   {tr("Fit"), tr("Fill"), tr("Stretch"), tr("Original size")}),
            number(QStringLiteral("offset"), tr("Time Offset"), -100000.0F, 100000.0F, 0.0F,
                   tr("frames")),
            // Read by AlphaState.h only: it changes no pixel.
            addedLater(choice(QStringLiteral("alpha"), tr("Alpha Mode"), alphaSettingNames()), 0.0F)},
        [](const std::vector<float>& v, const EffectContext& context, EffectChain* chain) {
            const auto offset = static_cast<std::int64_t>(std::lround(v[1]));
            return chain->appendMedia({context.media, context.sourceFrame + offset},
                                      static_cast<MediaFit>(static_cast<int>(v[0])));
        },
        true);
    media->setPorts({}, EffectStream::Image);
    media->setUsesMedia(true);
    catalog.add(std::move(media));

    // Background: a constant picture of the clip's size (colour and
    // opacity, both keyframeable). A generator: wire it into the Background
    // of a Merge to put the clip (or a media node) over a solid colour.
    auto background = std::make_unique<DefinedEffect>(
        QStringLiteral("composite.background"), tr("Background"), EffectCategory::Composite,
        std::vector<EffectParameter>{
            color(QStringLiteral("color"), tr("Color"), {0.0F, 0.0F, 0.0F}),
            number(QStringLiteral("opacity"), tr("Opacity"), 0.0F, 1.0F, 1.0F)},
        [](const std::vector<float>& v, const EffectContext&, EffectChain* chain) {
            return chain->append({EffectKernel::Fill, {v[0], v[1], v[2], v[3]}});
        });
    background->setPorts({}, EffectStream::Image);
    catalog.add(std::move(background));

    // The alpha state by hand; every other node works on straight alpha
    // (Stack/AlphaState.h warns where that does not hold).
    const auto alphaNode = [&catalog](const char* id, const char* name, float direction, AlphaRole role) {
        auto effect = std::make_unique<DefinedEffect>(
            QString::fromLatin1(id), tr(name), EffectCategory::Composite, std::vector<EffectParameter>{},
            [direction](const std::vector<float>&, const EffectContext&, EffectChain* chain) {
                return chain->append({EffectKernel::Premultiply, {direction}});
            });
        effect->setPorts({{EffectPorts::Main, tr("Input"), EffectStream::Image, true}}, EffectStream::Image);
        effect->setAlphaRole(role);
        catalog.add(std::move(effect));
    };
    alphaNode("composite.premultiply", "Premultiply", 0.0F, AlphaRole::ToPremultiplied);
    alphaNode("composite.unpremultiply", "Unpremultiply", 1.0F, AlphaRole::ToStraight);
}

} // namespace EffectLibrary
