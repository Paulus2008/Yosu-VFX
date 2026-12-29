#include "Scene3DSettings.h"

#include <QJsonDocument>
#include <QJsonValue>
#include <QSettings>

#include <algorithm>
#include <cmath>

namespace {

float positive(const QJsonObject& object, const char* key, float fallback) {
    const double value = object.value(QLatin1String(key)).toDouble(fallback);
    return std::isfinite(value) && value > 0.0 ? static_cast<float>(value) : fallback;
}

QString filmFitId(FilmFit fit) {
    switch (fit) {
    case FilmFit::Horizontal: return QStringLiteral("horizontal");
    case FilmFit::Vertical: return QStringLiteral("vertical");
    case FilmFit::Fill: return QStringLiteral("fill");
    case FilmFit::Overscan: return QStringLiteral("overscan");
    }
    return QStringLiteral("horizontal");
}

FilmFit filmFitFromId(const QString& id) {
    if (id == QLatin1String("vertical")) return FilmFit::Vertical;
    if (id == QLatin1String("fill")) return FilmFit::Fill;
    if (id == QLatin1String("overscan")) return FilmFit::Overscan;
    return FilmFit::Horizontal;
}

} // namespace

bool Scene3DSettings::operator==(const Scene3DSettings& o) const {
    return importConvention == o.importConvention && overrideFileConvention == o.overrideFileConvention &&
           computeMissingNormals == o.computeMissingNormals && defaultCamera == o.defaultCamera &&
           showOverlays == o.showOverlays && overlay.grid == o.overlay.grid && overlay.axes == o.overlay.axes &&
           overlay.gridHalfLines == o.overlay.gridHalfLines && overlay.gridSpacing == o.overlay.gridSpacing &&
           renderPrecision == o.renderPrecision;
}

QJsonObject Scene3DSettings::toJson() const {
    QJsonObject import;
    import.insert(QStringLiteral("upAxis"), QString::fromStdString(CoordinateConvention::upName(importConvention.up)));
    import.insert(QStringLiteral("handedness"),
                  QString::fromStdString(CoordinateConvention::handednessName(importConvention.handedness)));
    import.insert(QStringLiteral("metersPerUnit"), importConvention.metersPerUnit);
    import.insert(QStringLiteral("override"), overrideFileConvention);
    import.insert(QStringLiteral("computeNormals"), computeMissingNormals);

    QJsonObject camera;
    camera.insert(QStringLiteral("focalLength"), defaultCamera.focalLengthMm);
    camera.insert(QStringLiteral("filmbackWidth"), defaultCamera.filmbackWidthMm);
    camera.insert(QStringLiteral("filmbackHeight"), defaultCamera.filmbackHeightMm);
    camera.insert(QStringLiteral("pixelAspect"), defaultCamera.pixelAspect);
    camera.insert(QStringLiteral("near"), defaultCamera.nearClip);
    camera.insert(QStringLiteral("far"), defaultCamera.farClip);
    camera.insert(QStringLiteral("filmFit"), filmFitId(defaultCamera.fit));

    QJsonObject viewport;
    viewport.insert(QStringLiteral("overlays"), showOverlays);
    viewport.insert(QStringLiteral("grid"), overlay.grid);
    viewport.insert(QStringLiteral("axes"), overlay.axes);
    viewport.insert(QStringLiteral("gridLines"), overlay.gridHalfLines);
    viewport.insert(QStringLiteral("gridSpacing"), overlay.gridSpacing);

    QJsonObject render;
    render.insert(QStringLiteral("precision"), renderPrecision == Render3DOptions::Precision::Float
                                                   ? QStringLiteral("float32")
                                                   : QStringLiteral("half16"));

    QJsonObject object;
    object.insert(QStringLiteral("import"), import);
    object.insert(QStringLiteral("camera"), camera);
    object.insert(QStringLiteral("viewport"), viewport);
    object.insert(QStringLiteral("render"), render);
    return object;
}

Scene3DSettings Scene3DSettings::fromJson(const QJsonObject& object) {
    Scene3DSettings settings;
    const QJsonObject import = object.value(QStringLiteral("import")).toObject();
    settings.importConvention.up = CoordinateConvention::upFromName(
        import.value(QStringLiteral("upAxis")).toString().toStdString(), settings.importConvention.up);
    settings.importConvention.handedness = CoordinateConvention::handednessFromName(
        import.value(QStringLiteral("handedness")).toString().toStdString(), settings.importConvention.handedness);
    const double unit = import.value(QStringLiteral("metersPerUnit")).toDouble(1.0);
    settings.importConvention.metersPerUnit = std::isfinite(unit) && unit > 0.0 ? unit : 1.0;
    settings.overrideFileConvention = import.value(QStringLiteral("override")).toBool(false);
    settings.computeMissingNormals = import.value(QStringLiteral("computeNormals")).toBool(true);

    const QJsonObject camera = object.value(QStringLiteral("camera")).toObject();
    CameraOptics& optics = settings.defaultCamera;
    optics.focalLengthMm = positive(camera, "focalLength", optics.focalLengthMm);
    optics.filmbackWidthMm = positive(camera, "filmbackWidth", optics.filmbackWidthMm);
    optics.filmbackHeightMm = positive(camera, "filmbackHeight", optics.filmbackHeightMm);
    optics.pixelAspect = positive(camera, "pixelAspect", optics.pixelAspect);
    optics.nearClip = positive(camera, "near", optics.nearClip);
    optics.farClip = positive(camera, "far", optics.farClip);
    optics.fit = filmFitFromId(camera.value(QStringLiteral("filmFit")).toString());
    optics = optics.sanitized();

    const QJsonObject viewport = object.value(QStringLiteral("viewport")).toObject();
    settings.showOverlays = viewport.value(QStringLiteral("overlays")).toBool(true);
    settings.overlay.grid = viewport.value(QStringLiteral("grid")).toBool(true);
    settings.overlay.axes = viewport.value(QStringLiteral("axes")).toBool(true);
    settings.overlay.gridHalfLines = std::clamp(viewport.value(QStringLiteral("gridLines")).toInt(10), 1, 500);
    settings.overlay.gridSpacing = positive(viewport, "gridSpacing", 1.0F);

    const QJsonObject render = object.value(QStringLiteral("render")).toObject();
    settings.renderPrecision = render.value(QStringLiteral("precision")).toString() == QLatin1String("float32")
                                   ? Render3DOptions::Precision::Float
                                   : Render3DOptions::Precision::Half;
    return settings;
}

SceneFrameSource::Settings Scene3DSettings::sourceSettings(const QSize& renderSize, bool viewer) const {
    SceneFrameSource::Settings source;
    source.renderSize = renderSize.isEmpty() ? QSize(1920, 1080) : renderSize;
    source.overlays = viewer && showOverlays && (overlay.grid || overlay.axes);
    source.overlay = overlay;
    source.import.assumed = importConvention;
    source.import.overrideFileConvention = overrideFileConvention;
    source.import.computeMissingNormals = computeMissingNormals;
    source.defaultCamera = defaultCamera;
    source.defaultPrecision = renderPrecision;
    return source;
}

Scene3DSettings Scene3DSettings::lastAccepted() {
    return fromJson(QJsonDocument::fromJson(QSettings().value(QStringLiteral("scene3d/defaultSettings")).toByteArray()).object());
}
