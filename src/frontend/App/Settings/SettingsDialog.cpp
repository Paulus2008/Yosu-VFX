#include "SettingsDialog.h"

#include "App/Theme/UiMetrics.h"
#include "App/Workspace/ScrollPanel.h"

#include "MemorySettingsPage.h"
#include "SavingSettingsPage.h"
#include "Scene3DSettingsPage.h"
#include "ShortcutSettingsPage.h"
#include "backend/Color/ColorManagement.h"
#include "backend/Time/TimeText.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QTabWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <numeric>

namespace {

QString presetText(const QString& label, const QSize& size) {
    return QStringLiteral("%1 (%2 × %3)").arg(label).arg(size.width()).arg(size.height());
}

QString precisionDescription(TimelineBitDepth depth) {
    switch (TimelineSettings::intermediateBitsPerChannel(depth)) {
    case 16:
        return QObject::tr("Viewer intermediate: RGBA 16 bit float");
    case 32:
        return QObject::tr("Viewer intermediate: RGBA 32 bit float");
    default:
        return QObject::tr("Viewer intermediate: RGBA 8 bit");
    }
}

void selectText(QComboBox* combo, const QString& text) {
    const int index = combo->findText(text);
    if (index >= 0) {
        combo->setCurrentIndex(index);
    }
}

} // namespace

QString timelineSettingsSummary(const TimelineSettings& settings) {
    const ColorManagement& color = ColorManagement::instance();
    const QString working = settings.workingColorSpace.isEmpty()
        ? color.defaultWorkingColorSpace() : settings.workingColorSpace;
    return QObject::tr("%1 × %2 · %3 · %4 · %5")
        .arg(settings.resolution.width())
        .arg(settings.resolution.height())
        .arg(frameRateLabel(settings.frameRate),
             TimelineSettings::bitDepthLabel(settings.bitDepth), working);
}

TimelineSettingsPage::TimelineSettingsPage(const TimelineSettings& settings,
                                           QWidget* parent)
    : QWidget(parent),
      presetCombo_(new QComboBox(this)),
      resolutionInfo_(new QLabel(this)),
      bitDepthCombo_(new QComboBox(this)),
      bitDepthInfo_(new QLabel(this)),
      inputColorSpace_(new QComboBox(this)),
      workingColorSpace_(new QComboBox(this)),
      display_(new QComboBox(this)),
      view_(new QComboBox(this)),
      colorInfo_(new QLabel(this)),
      frameRateCombo_(new QComboBox(this)),
      conversionCombo_(new QComboBox(this)),
      effectsCanvas_(new QComboBox(this)) {
    effectsCanvas_->setObjectName(QStringLiteral("timelineEffectsCanvas"));
    effectsCanvas_->addItem(tr("Clip picture"), false);
    effectsCanvas_->addItem(tr("Timeline resolution"), true);
    effectsCanvas_->setToolTip(
        tr("What clip effects run on. Clip picture: the source's own size, px are source pixels. "
           "Timeline resolution: effects reach the whole timeline format, so masks can cover "
           "the letterbox, and px mean the same for HD and 4K sources and for every export size."));
    frameRateCombo_->setObjectName(QStringLiteral("timelineFrameRate"));
    conversionCombo_->setObjectName(QStringLiteral("timelineFrameRateConversion"));
    for (const FrameRate& rate : FrameRate::timelinePresets()) {
        frameRateCombo_->addItem(frameRateLabel(rate), QString::fromStdString(rate.id()));
    }
    for (FrameRateConversion conversion :
         {FrameRateConversion::Hold, FrameRateConversion::Nearest, FrameRateConversion::Blend}) {
        conversionCombo_->addItem(frameRateConversionLabel(conversion),
                                  QString::fromStdString(frameRateConversionId(conversion)));
    }
    frameRateCombo_->setToolTip(
        tr("Timebase of the timeline. Changing it rescales every clip to the nearest frame."));
    conversionCombo_->setToolTip(
        tr("What happens when a clip's own frame rate differs from the timeline: "
           "repeat/drop frames, or blend neighboring frames (export). "
           "Optical flow is not available."));
    setObjectName(QStringLiteral("timelineSettingsPage"));
    presetCombo_->setObjectName(QStringLiteral("timelineResolutionPreset"));
    resolutionInfo_->setObjectName(QStringLiteral("timelineResolutionInfo"));
    bitDepthCombo_->setObjectName(QStringLiteral("timelineBitDepth"));
    inputColorSpace_->setObjectName(QStringLiteral("timelineInputColorSpace"));
    workingColorSpace_->setObjectName(QStringLiteral("timelineWorkingColorSpace"));
    display_->setObjectName(QStringLiteral("timelineDisplay"));
    view_->setObjectName(QStringLiteral("timelineView"));
    signalLimit_ = new QComboBox(this);
    signalLimit_->setObjectName(QStringLiteral("timelineSignalLimit"));
    signalLimit_->setToolTip(tr("Broadcast legalizer after the view transform, in the viewer, the scopes and the export: "
                                "colors outside the gamut and highlights above the limit are rolled off softly"));
    for (int limit = 0; limit < SignalLimits; ++limit) {
        signalLimit_->addItem(signalLimitLabel(static_cast<SignalLimit>(limit)), limit);
    }

    // Fixed resolutions only: the timeline format is chosen from presets,
    // never typed in freely.
    for (const TimelineResolutionPreset& preset : TimelineSettings::resolutionPresets()) {
        presetCombo_->addItem(presetText(preset.label, preset.size), preset.size);
    }
    presetCombo_->setToolTip(tr("Fixed timeline resolution"));

    for (TimelineBitDepth depth : TimelineSettings::bitDepths()) {
        bitDepthCombo_->addItem(TimelineSettings::bitDepthLabel(depth),
                                TimelineSettings::bitDepthId(depth));
    }
    bitDepthInfo_->setWordWrap(true);

    const ColorManagement& color = ColorManagement::instance();
    inputColorSpace_->addItems(color.colorSpaces());
    workingColorSpace_->addItems(color.colorSpaces());
    display_->addItems(color.displays());
    inputColorSpace_->setToolTip(tr("Color space of imported media"));
    workingColorSpace_->setToolTip(tr("Color space the timeline works in"));
    display_->setToolTip(tr("Display device of the viewer"));
    view_->setToolTip(tr("View transform of the viewer"));
    colorInfo_->setWordWrap(true);

    auto* resolutionGroup = new QGroupBox(tr("Resolution"), this);
    auto* resolutionLayout = new QFormLayout(resolutionGroup);
    resolutionLayout->addRow(tr("Preset"), presetCombo_);
    resolutionLayout->addRow(QString(), resolutionInfo_);
    resolutionLayout->addRow(tr("Effects canvas"), effectsCanvas_);

    auto* timeGroup = new QGroupBox(tr("Time"), this);
    auto* timeLayout = new QFormLayout(timeGroup);
    timeLayout->addRow(tr("Frame rate"), frameRateCombo_);
    timeLayout->addRow(tr("Other source rates"), conversionCombo_);
    startTimecode_ = new QLineEdit(this);
    startTimecode_->setObjectName(QStringLiteral("timelineStartTimecode"));
    startTimecode_->setToolTip(tr("SMPTE timecode of the first frame: in the viewer, on the timeline and in exported files"));
    dropFrame_ = new QCheckBox(tr("Drop-frame"), this);
    dropFrame_->setObjectName(QStringLiteral("timelineDropFrame"));
    dropFrame_->setToolTip(tr("29.97 and 59.94 fps: leave numbers out so that the timecode follows the clock (HH:MM:SS;FF). "
                              "No picture is dropped."));
    auto* timecodeRow = new QHBoxLayout;
    timecodeRow->addWidget(startTimecode_, 1);
    timecodeRow->addWidget(dropFrame_);
    timeLayout->addRow(tr("Start timecode"), timecodeRow);

    auto* depthGroup = new QGroupBox(tr("Bit depth"), this);
    auto* depthLayout = new QFormLayout(depthGroup);
    depthLayout->addRow(tr("Working bit depth"), bitDepthCombo_);
    depthLayout->addRow(QString(), bitDepthInfo_);

    const QString colorTitle = color.isOcioAvailable()
        ? tr("Color management (OpenColorIO %1)").arg(color.ocioVersion())
        : tr("Color management (OpenColorIO not available)");
    auto* colorGroup = new QGroupBox(colorTitle, this);
    auto* colorLayout = new QFormLayout(colorGroup);
    colorLayout->addRow(tr("Media input"), inputColorSpace_);
    colorLayout->addRow(tr("Working space"), workingColorSpace_);
    colorLayout->addRow(tr("Display"), display_);
    colorLayout->addRow(tr("View"), view_);
    colorLayout->addRow(tr("Legalizer"), signalLimit_);
    colorLayout->addRow(QString(), colorInfo_);

    auto* layout = new QVBoxLayout(this);
    layout->addWidget(resolutionGroup);
    layout->addWidget(timeGroup);
    layout->addWidget(depthGroup);
    layout->addWidget(colorGroup);
    layout->addStretch();

    connect(presetCombo_, &QComboBox::currentIndexChanged, this,
            [this] { updateResolutionInfo(); });
    connect(bitDepthCombo_, &QComboBox::currentIndexChanged, this, [this] {
        updateBitDepthInfo();
        updateColorPreview();
    });
    connect(frameRateCombo_, &QComboBox::currentIndexChanged, this, [this] { updateTimecode(); });
    connect(startTimecode_, &QLineEdit::editingFinished, this, [this] { updateTimecode(); });
    connect(dropFrame_, &QCheckBox::toggled, this, [this] { updateTimecode(); });
    connect(display_, &QComboBox::currentTextChanged, this, [this] {
        populateViews(view_->currentText());
        updateColorPreview();
    });
    for (QComboBox* combo : {inputColorSpace_, workingColorSpace_, view_}) {
        connect(combo, &QComboBox::currentTextChanged, this, [this] { updateColorPreview(); });
    }

    setSettings(settings);
}

void TimelineSettingsPage::setSettings(const TimelineSettings& settings) {
    const ColorManagement& color = ColorManagement::instance();
    ColorTransformRequest request;
    request.inputColorSpace = settings.inputColorSpace;
    request.workingColorSpace = settings.workingColorSpace;
    request.display = settings.display;
    request.view = settings.view;
    const ColorTransformRequest resolved = color.resolved(request);

    updating_ = true;
    selectResolution(settings.resolution);
    int rateIndex = frameRateCombo_->findData(QString::fromStdString(settings.frameRate.id()));
    if (rateIndex < 0) {
        // Rate from a project that is not a preset: keep it selectable.
        frameRateCombo_->addItem(frameRateLabel(settings.frameRate),
                                 QString::fromStdString(settings.frameRate.id()));
        rateIndex = frameRateCombo_->count() - 1;
    }
    frameRateCombo_->setCurrentIndex(rateIndex);
    conversionCombo_->setCurrentIndex(conversionCombo_->findData(
        QString::fromStdString(frameRateConversionId(settings.frameRateConversion))));
    effectsCanvas_->setCurrentIndex(settings.effectsOnCanvas ? 1 : 0);
    signalLimit_->setCurrentIndex(static_cast<int>(settings.signalLimit));
    dropFrame_->setChecked(settings.dropFrame);
    startTimecode_->setText(settings.startTimecode);
    updateTimecode();
    bitDepthCombo_->setCurrentIndex(
        bitDepthCombo_->findData(TimelineSettings::bitDepthId(settings.bitDepth)));
    selectText(inputColorSpace_, resolved.inputColorSpace);
    selectText(workingColorSpace_, resolved.workingColorSpace);
    selectText(display_, resolved.display);
    populateViews(resolved.view);
    updating_ = false;
    base_ = settings;
    shown_ = controls();
    updateResolutionInfo();
    updateBitDepthInfo();
    updateColorPreview();
}

TimelineSettings TimelineSettingsPage::settings() const {
    TimelineSettings result = controls();
    const auto keep = [&](QString TimelineSettings::*name) {
        if (result.*name == shown_.*name) {
            result.*name = base_.*name;
        }
    };
    keep(&TimelineSettings::inputColorSpace);
    keep(&TimelineSettings::workingColorSpace);
    if (result.display == shown_.display) { // a view belongs to its display
        keep(&TimelineSettings::view);
        keep(&TimelineSettings::display);
    }
    return result;
}

TimelineSettings TimelineSettingsPage::controls() const {
    TimelineSettings result;
    result.resolution = presetCombo_->currentData().toSize();
    TimelineBitDepth depth = TimelineBitDepth::UInt8;
    TimelineSettings::bitDepthFromId(bitDepthCombo_->currentData().toString(), &depth);
    result.bitDepth = depth;
    result.frameRate = FrameRate::fromId(frameRateCombo_->currentData().toString().toStdString(),
                                         result.frameRate);
    result.frameRateConversion = frameRateConversionFromId(
        conversionCombo_->currentData().toString().toStdString());
    result.effectsOnCanvas = effectsCanvas_->currentData().toBool();
    result.signalLimit = static_cast<SignalLimit>(signalLimit_->currentIndex());
    result.dropFrame = dropFrame_->isChecked();
    result.startTimecode = TimecodeCount::of(result.frameRate, result.dropFrame, startTimecode_->text()).at(0);
    result.inputColorSpace = inputColorSpace_->currentText();
    result.workingColorSpace = workingColorSpace_->currentText();
    result.display = display_->currentText();
    result.view = view_->currentText();
    return result;
}

void TimelineSettingsPage::updateTimecode() {
    const FrameRate rate = FrameRate::fromId(frameRateCombo_->currentData().toString().toStdString(), FrameRate{24, 1});
    dropFrame_->setEnabled(usesDropFrame(rate));
    startTimecode_->setText(TimecodeCount::of(rate, dropFrame_->isChecked(), startTimecode_->text()).at(0));
}

void TimelineSettingsPage::restoreDefaults() {
    setSettings(TimelineSettings());
}

void TimelineSettingsPage::selectResolution(const QSize& size) {
    int index = presetCombo_->findData(size);
    if (index < 0) {
        // A project saved with a size that is no preset keeps it as its own
        // (fixed) entry instead of being changed silently.
        presetCombo_->addItem(presetText(tr("Project"), size), size);
        index = presetCombo_->count() - 1;
    }
    presetCombo_->setCurrentIndex(index);
}

void TimelineSettingsPage::updateResolutionInfo() {
    const QSize size = presetCombo_->currentData().toSize();
    const int width = std::max(1, size.width());
    const int height = std::max(1, size.height());
    const int divisor = std::gcd(width, height);
    QString text = tr("Aspect ratio %1:%2 (%3:1). Used for export and as the "
                      "frame size of new renders.")
        .arg(width / divisor).arg(height / divisor)
        .arg(static_cast<double>(width) / height, 0, 'f', 2);
    resolutionInfo_->setText(text);
}

void TimelineSettingsPage::updateBitDepthInfo() {
    TimelineBitDepth depth = TimelineBitDepth::UInt8;
    TimelineSettings::bitDepthFromId(bitDepthCombo_->currentData().toString(), &depth);
    bitDepthInfo_->setText(
        tr("%1. Color processing: %2. The export chooses its own bit depth.")
            .arg(precisionDescription(depth),
                 depth == TimelineBitDepth::UInt8 ? tr("8 bit integer")
                                                  : tr("32 bit float")));
}

void TimelineSettingsPage::populateViews(const QString& preferredView) {
    const ColorManagement& color = ColorManagement::instance();
    const QString display = display_->currentText();
    const QStringList views = color.views(display);
    const bool wasUpdating = updating_;
    updating_ = true;
    view_->clear();
    view_->addItems(views);
    const QString selection = views.contains(preferredView)
        ? preferredView : color.defaultView(display);
    selectText(view_, selection);
    updating_ = wasUpdating;
}

void TimelineSettingsPage::updateColorPreview() {
    const ColorManagement& color = ColorManagement::instance();
    QString text = color.configDescription();
    if (color.isOcioAvailable()) {
        ColorTransformRequest request;
        request.inputColorSpace = inputColorSpace_->currentText();
        request.workingColorSpace = workingColorSpace_->currentText();
        request.display = display_->currentText();
        request.view = view_->currentText();
        text += QStringLiteral("\n") +
                (color.isIdentity(request)
                     ? tr("Media is shown unchanged with this combination.")
                     : tr("The viewer applies Media input → Working space → Display/View."));
        text += QStringLiteral("\n") +
                tr("Applied to stills, to GPU video (3D LUT in the viewer shader) and to the export.");
    }
    colorInfo_->setText(text);
}

SettingsDialog::SettingsDialog(ShortcutManager* shortcutManager,
                               const TimelineSettings& timelineSettings,
                               QWidget* parent)
    : QDialog(parent),
      tabs_(new QTabWidget(this)),
      timelinePage_(new TimelineSettingsPage(timelineSettings, this)),
      shortcutPage_(new ShortcutSettingsPage(shortcutManager, this)),
      scene3dPage_(new Scene3DSettingsPage(Scene3DSettings(), this)),
      memoryPage_(new MemorySettingsPage(this)),
      savingPage_(new SavingSettingsPage(this)),
      acceptedTimelineSettings_(timelineSettings) {
    setObjectName(QStringLiteral("settingsDialog"));
    setWindowTitle(tr("Settings"));
    resize(UiMetrics::scaled(font(), 42.0), UiMetrics::scaled(font(), 40.0));
    tabs_->setObjectName(QStringLiteral("settingsTabs"));
    // In the order of SettingsDialog::Page.
    const auto add = [this](QWidget* page, const QString& name) {
        tabs_->addTab(new ScrollPanel(ScrollPanel::Kind::Panel, page, tabs_), name);
    };
    add(timelinePage_, tr("Timeline"));
    add(shortcutPage_, tr("Keyboard Shortcuts"));
    add(scene3dPage_, tr("3D"));
    add(memoryPage_, tr("Memory"));
    add(savingPage_, tr("Saving"));

    auto* buttonBox = new QDialogButtonBox(
        QDialogButtonBox::Save | QDialogButtonBox::Cancel, this);
    auto* defaultsButton = new QPushButton(tr("Restore Defaults"), this);
    defaultsButton->setObjectName(QStringLiteral("settingsRestoreDefaults"));
    defaultsButton->setToolTip(tr("Restores the defaults of the visible page"));
    buttonBox->addButton(defaultsButton, QDialogButtonBox::ResetRole);
    connect(defaultsButton, &QPushButton::clicked, this, [this] { restoreDefaults(); });
    connect(buttonBox, &QDialogButtonBox::accepted, this, [this] { save(); });
    connect(buttonBox, &QDialogButtonBox::rejected, this, &QDialog::reject);

    auto* layout = new QVBoxLayout(this);
    layout->addWidget(tabs_);
    layout->addWidget(buttonBox);
}

TimelineSettings SettingsDialog::timelineSettings() const {
    return acceptedTimelineSettings_;
}

void SettingsDialog::showTimelinePage() {
    tabs_->setCurrentIndex(Timeline);
}

void SettingsDialog::setScene3DSettings(const Scene3DSettings& settings) {
    acceptedScene3DSettings_ = settings;
    scene3dPage_->setSettings(settings);
}

Scene3DSettings SettingsDialog::scene3DSettings() const {
    return acceptedScene3DSettings_;
}

void SettingsDialog::showScene3DPage() {
    tabs_->setCurrentIndex(Scene3D);
}

void SettingsDialog::setMemorySettings(const MemorySettings& settings) {
    acceptedMemorySettings_ = settings;
    memoryPage_->setSettings(settings);
}

void SettingsDialog::setAutosaveMinutes(int minutes) { savingPage_->setMinutes(minutes); }

int SettingsDialog::autosaveMinutes() const { return savingPage_->minutes(); }

void SettingsDialog::showShortcutPage() {
    tabs_->setCurrentIndex(Shortcuts);
}

void SettingsDialog::restoreDefaults() {
    if (tabs_->currentIndex() == Timeline) {
        timelinePage_->restoreDefaults();
    } else if (tabs_->currentIndex() == Scene3D) {
        scene3dPage_->restoreDefaults();
    } else if (tabs_->currentIndex() == Memory) {
        memoryPage_->restoreDefaults();
    } else if (tabs_->currentIndex() == Saving) {
        savingPage_->setMinutes(SavingSettingsPage::DefaultMinutes);
    } else {
        shortcutPage_->restoreDefaults();
    }
}

void SettingsDialog::save() {
    const TimelineSettings settings = timelinePage_->settings();
    if (!settings.isValid()) {
        showTimelinePage();
        QMessageBox::warning(this, tr("Invalid timeline settings"),
                             tr("Width and height must be even and between %1 and %2 pixels.")
                                 .arg(TimelineSettings::MinimumDimension)
                                 .arg(TimelineSettings::MaximumDimension));
        return;
    }
    QString errorMessage;
    if (!shortcutPage_->apply(&errorMessage)) {
        showShortcutPage();
        QMessageBox::warning(this, tr("Could not save shortcuts"), errorMessage);
        return;
    }
    acceptedTimelineSettings_ = settings;
    acceptedScene3DSettings_ = scene3dPage_->settings();
    acceptedMemorySettings_ = memoryPage_->settings();
    accept();
}
