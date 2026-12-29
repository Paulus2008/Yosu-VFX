#include "EffectLibrary.h"
#include "SampleFilterChoice.h"

#include "backend/Effects/Warp/CornerPin.h"
#include "backend/Effects/Warp/WarpParameters.h"
#include "backend/Tracking/Model/PlanarParameters.h"

#include <QCoreApplication>

#include <cmath>

namespace EffectLibrary {

namespace {

QString tr(const char* text) {
    return QCoreApplication::translate("Effects", text);
}

// Eight values: the corners of a surface.
void addCorners(std::vector<EffectParameter>* parameters, const char* id, const QString& section, const Corners& defaults) {
    const QString names[] = {tr("Top Left"), tr("Top Right"), tr("Bottom Right"), tr("Bottom Left")};
    for (int corner = 0; corner < 4; ++corner) {
        for (int axis = 0; axis < 2; ++axis) {
            EffectParameter parameter = stepped(number(QStringLiteral("%1%2%3").arg(QLatin1String(id)).arg(corner).arg(axis == 0 ? 'X' : 'Y'),
                                                       names[corner] + (axis == 0 ? QStringLiteral(" X") : QStringLiteral(" Y")), -10.0F, 11.0F,
                                                       defaults[static_cast<std::size_t>(corner * 2 + axis)]),
                                                0.001F, 0.0F, 1.0F);
            parameter.decimals = 4;
            parameter.section = section;
            parameters->push_back(std::move(parameter));
        }
    }
}

EffectParameter inGroup(EffectParameter parameter, const QString& section) {
    parameter.section = section;
    return parameter;
}

std::vector<EffectParameter> trackerParameters() {
    std::vector<EffectParameter> p;
    addCorners(&p, "corner", tr("Surface"), {0.25F, 0.25F, 0.75F, 0.25F, 0.75F, 0.75F, 0.25F, 0.75F});
    const QString analysis = tr("Analysis");
    p.push_back(inGroup(number(QStringLiteral("reference"), tr("Reference Frame"), -1.0F, 10000000.0F, -1.0F, tr("frames")), analysis));
    p.push_back(inGroup(choice(QStringLiteral("against"), tr("Track Against"), {tr("Previous frame"), tr("Previous + reference frame")}, 1), analysis));
    p.push_back(inGroup(choice(QStringLiteral("model"), tr("Motion Model"),
                               {tr("Translation"), tr("Translation + Rotation + Scale"), tr("Affine"), tr("Perspective (planar)")}, 3),
                        analysis));
    p.push_back(inGroup(choice(QStringLiteral("analysisSize"), tr("Analysis Size"), {tr("270p"), tr("540p"), tr("1080p"), tr("Full size")}, 1),
                        analysis));
    p.push_back(inGroup(stepped(number(QStringLiteral("pyramidLevels"), tr("Pyramid Levels"), 1.0F, 6.0F, 4.0F), 1.0F), analysis));
    p.push_back(inGroup(number(QStringLiteral("minimumConfidence"), tr("Minimum Confidence"), 0.0F, 1.0F, 0.5F), analysis));
    const QString result = tr("Result");
    for (int i = 0; i < 9; ++i) {
        EffectParameter entry = number(QStringLiteral("matrix%1").arg(i), tr("Matrix %1 %2").arg(i / 3 + 1).arg(i % 3 + 1), -10000.0F,
                                       10000.0F, i % 4 == 0 ? 1.0F : 0.0F);
        entry.decimals = 5;
        p.push_back(inGroup(stepped(std::move(entry), 0.001F, -2.0F, 2.0F), result));
    }
    p.push_back(inGroup(number(QStringLiteral("confidence"), tr("Confidence"), 0.0F, 1.0F, 1.0F), result));
    p.push_back(inGroup(addedLater(choice(QStringLiteral("prefilter"), tr("Prefilter"),
                                          {tr("None"), tr("High-pass (uneven light)"), tr("Local contrast (ZNCC: flicker, shadows, grain)")}),
                                   0.0F),
                        analysis));
    return p;
}

std::vector<EffectParameter> pinParameters() {
    std::vector<EffectParameter> p;
    addCorners(&p, "to", tr("To"), CornerGeometry::WholePicture);
    addCorners(&p, "from", tr("From"), CornerGeometry::WholePicture);
    const QString options = tr("Options");
    p.push_back(inGroup(choice(QStringLiteral("follow"), tr("Linked Tracker"), {tr("Gives the To corners"), tr("Moves my To corners")}), options));
    p.push_back(inGroup(sampleFilterChoice(QStringLiteral("filter")), options));
    p.push_back(inGroup(toggle(QStringLiteral("invert"), tr("Invert")), options));
    const QString blur = tr("Motion Blur");
    p.push_back(inGroup(toggle(QStringLiteral("motionBlur"), tr("Motion Blur")), blur));
    p.push_back(inGroup(visibleIf(stepped(number(QStringLiteral("samples"), tr("Samples"), 8.0F, 16.0F, 12.0F), 1.0F),
                                  QStringLiteral("motionBlur"), {1}),
                        blur));
    p.push_back(inGroup(visibleIf(number(QStringLiteral("shutter"), tr("Shutter Angle"), 0.0F, 360.0F, 180.0F, QStringLiteral("°")),
                                  QStringLiteral("motionBlur"), {1}),
                        blur));
    return p;
}

} // namespace

void addPlanarEffects(EffectCatalog& catalog) {
    // Planar Tracker: follows a flat surface between four corners (Effects page:
    // Analyze) and writes them and the matrix as keys. Data only, as the Camera
    // Tracker (2D); a Corner Pin, Transform or Merge takes it on its Motion port.
    auto tracker = std::make_unique<DefinedEffect>(
        QStringLiteral("transform.planartracker"), tr("Planar Tracker"), EffectCategory::Transform, trackerParameters(),
        [](const std::vector<float>&, const EffectContext&, EffectChain*) { return true; });
    tracker->setPorts({{EffectPorts::Main, tr("Source"), EffectStream::Image, false},
                       {EffectPorts::Mask, tr("Occluder Mask"), EffectStream::Mask, false}},
                      EffectStream::Transform);
    tracker->setMotion([](const std::vector<float>& values) -> std::optional<MotionMatrix> { return PlanarResult::matrix(values); });
    tracker->setCorners([](const std::vector<float>& values) -> std::optional<Corners> { return PlanarResult::corners(values); });
    catalog.add(std::move(tracker));

    // Corner Pin: From onto To.
    auto pin = std::make_unique<DefinedEffect>(
        QStringLiteral("transform.cornerpin"), tr("Corner Pin 2D"), EffectCategory::Transform, pinParameters(),
        [](const std::vector<float>& v, const EffectContext& context, EffectChain* chain) {
            return CornerPin::append(chain, v, context, sampleFilterOf(v[CornerPinValues::Filter]));
        });
    pin->setPorts({{EffectPorts::Main, tr("Input"), EffectStream::Image, true},
                   {EffectPorts::Mask, tr("Mask"), EffectStream::Mask, false},
                   {EffectPorts::Motion, tr("Tracker"), EffectStream::Transform, false}},
                  EffectStream::Image);
    pin->setNeighbours(CornerPinValues::MotionBlur);
    catalog.add(std::move(pin));
}

} // namespace EffectLibrary
