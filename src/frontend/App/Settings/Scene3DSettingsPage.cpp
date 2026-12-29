#include "Scene3DSettingsPage.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QVBoxLayout>

#include <cmath>

namespace {

struct UnitChoice {
    const char* label;
    double metersPerUnit;
};
constexpr UnitChoice Units[] = {
    {"Meters", 1.0}, {"Centimeters", 0.01}, {"Millimeters", 0.001}, {"Inches", 0.0254}, {"Feet", 0.3048}};

QDoubleSpinBox* spin(QWidget* parent, const char* name, double minimum, double maximum, int decimals,
                     const QString& suffix) {
    auto* box = new QDoubleSpinBox(parent);
    box->setObjectName(QLatin1String(name));
    box->setRange(minimum, maximum);
    box->setDecimals(decimals);
    box->setSuffix(suffix);
    return box;
}

} // namespace

Scene3DSettingsPage::Scene3DSettingsPage(const Scene3DSettings& settings, QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("scene3dSettingsPage"));
    auto* layout = new QVBoxLayout(this);

    auto* import = new QGroupBox(tr("Import (files without axis or unit metadata, e.g. OBJ)"), this);
    auto* importForm = new QFormLayout(import);
    upAxis_ = new QComboBox(import);
    upAxis_->setObjectName(QStringLiteral("scene3dUpAxis"));
    upAxis_->addItems({tr("Y up"), tr("Z up")});
    handedness_ = new QComboBox(import);
    handedness_->setObjectName(QStringLiteral("scene3dHandedness"));
    handedness_->addItems({tr("Right-handed"), tr("Left-handed")});
    unit_ = new QComboBox(import);
    unit_->setObjectName(QStringLiteral("scene3dUnit"));
    for (const UnitChoice& unit : Units) {
        unit_->addItem(tr(unit.label), unit.metersPerUnit);
    }
    overrideConvention_ = new QCheckBox(tr("Also override USD / FBX file metadata"), import);
    overrideConvention_->setObjectName(QStringLiteral("scene3dOverride"));
    computeNormals_ = new QCheckBox(tr("Compute missing normals"), import);
    computeNormals_->setObjectName(QStringLiteral("scene3dComputeNormals"));
    importForm->addRow(tr("Up axis"), upAxis_);
    importForm->addRow(tr("Handedness"), handedness_);
    importForm->addRow(tr("Unit"), unit_);
    importForm->addRow(overrideConvention_);
    importForm->addRow(computeNormals_);
    layout->addWidget(import);

    auto* camera = new QGroupBox(tr("Default camera (scenes without a camera)"), this);
    auto* cameraForm = new QFormLayout(camera);
    focalLength_ = spin(camera, "scene3dFocalLength", 1.0, 5000.0, 2, tr(" mm"));
    filmbackWidth_ = spin(camera, "scene3dFilmbackWidth", 1.0, 200.0, 2, tr(" mm"));
    filmbackHeight_ = spin(camera, "scene3dFilmbackHeight", 1.0, 200.0, 2, tr(" mm"));
    nearClip_ = spin(camera, "scene3dNear", 0.0001, 10000.0, 4, tr(" m"));
    farClip_ = spin(camera, "scene3dFar", 0.01, 10000000.0, 2, tr(" m"));
    cameraForm->addRow(tr("Focal length"), focalLength_);
    cameraForm->addRow(tr("Filmback width"), filmbackWidth_);
    cameraForm->addRow(tr("Filmback height"), filmbackHeight_);
    cameraForm->addRow(tr("Near clip"), nearClip_);
    cameraForm->addRow(tr("Far clip"), farClip_);
    layout->addWidget(camera);

    auto* viewport = new QGroupBox(tr("Viewer"), this);
    auto* viewportForm = new QFormLayout(viewport);
    overlays_ = new QCheckBox(tr("Show 3D helpers in the viewer (never exported)"), viewport);
    overlays_->setObjectName(QStringLiteral("scene3dOverlays"));
    grid_ = new QCheckBox(tr("Ground grid"), viewport);
    grid_->setObjectName(QStringLiteral("scene3dGrid"));
    axes_ = new QCheckBox(tr("World axes"), viewport);
    axes_->setObjectName(QStringLiteral("scene3dAxes"));
    viewportForm->addRow(overlays_);
    viewportForm->addRow(grid_);
    viewportForm->addRow(axes_);
    layout->addWidget(viewport);

    auto* render = new QGroupBox(tr("Render"), this);
    auto* renderForm = new QFormLayout(render);
    precision_ = new QComboBox(render);
    precision_->setObjectName(QStringLiteral("scene3dPrecision"));
    precision_->addItems({tr("Half float (16 bit)"), tr("Float (32 bit)")});
    renderForm->addRow(tr("Default precision"), precision_);
    layout->addWidget(render);
    layout->addStretch(1);

    setSettings(settings);
}

void Scene3DSettingsPage::setSettings(const Scene3DSettings& settings) {
    base_ = settings;
    upAxis_->setCurrentIndex(settings.importConvention.up == UpAxis::Z ? 1 : 0);
    handedness_->setCurrentIndex(settings.importConvention.handedness == Handedness::Left ? 1 : 0);
    int unitIndex = -1;
    for (int i = 0; i < unit_->count(); ++i) {
        if (std::fabs(unit_->itemData(i).toDouble() - settings.importConvention.metersPerUnit) < 1e-9) {
            unitIndex = i;
        }
    }
    if (unitIndex < 0) { // of the project: its own entry, not silently metres
        unitIndex = unit_->count();
        unit_->addItem(tr("Project (%1 m)").arg(settings.importConvention.metersPerUnit), settings.importConvention.metersPerUnit);
    }
    unit_->setCurrentIndex(unitIndex);
    overrideConvention_->setChecked(settings.overrideFileConvention);
    computeNormals_->setChecked(settings.computeMissingNormals);
    focalLength_->setValue(settings.defaultCamera.focalLengthMm);
    filmbackWidth_->setValue(settings.defaultCamera.filmbackWidthMm);
    filmbackHeight_->setValue(settings.defaultCamera.filmbackHeightMm);
    nearClip_->setValue(settings.defaultCamera.nearClip);
    farClip_->setValue(settings.defaultCamera.farClip);
    overlays_->setChecked(settings.showOverlays);
    grid_->setChecked(settings.overlay.grid);
    axes_->setChecked(settings.overlay.axes);
    precision_->setCurrentIndex(settings.renderPrecision == Render3DOptions::Precision::Float ? 1 : 0);
    shown_ = controls();
}

Scene3DSettings Scene3DSettingsPage::settings() const {
    Scene3DSettings result = controls();
    // A length that was not touched keeps the digits its field has no room for.
    const auto keep = [&](float CameraOptics::*value) {
        if (result.defaultCamera.*value == shown_.defaultCamera.*value) {
            result.defaultCamera.*value = base_.defaultCamera.*value;
        }
    };
    keep(&CameraOptics::focalLengthMm);
    keep(&CameraOptics::filmbackWidthMm);
    keep(&CameraOptics::filmbackHeightMm);
    keep(&CameraOptics::nearClip);
    keep(&CameraOptics::farClip);
    result.defaultCamera = result.defaultCamera.sanitized();
    return result;
}

Scene3DSettings Scene3DSettingsPage::controls() const {
    Scene3DSettings settings = base_;
    settings.importConvention.up = upAxis_->currentIndex() == 1 ? UpAxis::Z : UpAxis::Y;
    settings.importConvention.handedness = handedness_->currentIndex() == 1 ? Handedness::Left : Handedness::Right;
    settings.importConvention.metersPerUnit = unit_->currentData().toDouble();
    settings.overrideFileConvention = overrideConvention_->isChecked();
    settings.computeMissingNormals = computeNormals_->isChecked();
    settings.defaultCamera.focalLengthMm = static_cast<float>(focalLength_->value());
    settings.defaultCamera.filmbackWidthMm = static_cast<float>(filmbackWidth_->value());
    settings.defaultCamera.filmbackHeightMm = static_cast<float>(filmbackHeight_->value());
    settings.defaultCamera.nearClip = static_cast<float>(nearClip_->value());
    settings.defaultCamera.farClip = static_cast<float>(farClip_->value());
    settings.showOverlays = overlays_->isChecked();
    settings.overlay.grid = grid_->isChecked();
    settings.overlay.axes = axes_->isChecked();
    settings.renderPrecision =
        precision_->currentIndex() == 1 ? Render3DOptions::Precision::Float : Render3DOptions::Precision::Half;
    return settings;
}

void Scene3DSettingsPage::restoreDefaults() {
    setSettings(Scene3DSettings());
}
