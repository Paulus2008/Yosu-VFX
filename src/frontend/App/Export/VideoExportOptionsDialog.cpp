#include "VideoExportOptionsDialog.h"

#include "LoudnessCombo.h"
#include "VideoExportRequest.h"

#include "App/Theme/UiMetrics.h"
#include "App/Workspace/ScrollPanel.h"

#include "App/Settings/TimelineSettings.h"
#include "backend/Export/Encode/ExrSequenceWriter.h"
#include "backend/Export/Encode/FFmpegVideoEncoder.h"
#include "backend/ImageIO/ImageSequence.h"

#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QSettings>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStandardItemModel>
#include <QStandardPaths>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

namespace {

const QString TimelinePresetId = QStringLiteral("timeline");
const QString PartsKey = QStringLiteral("export/inParts");

QString containerFilter(const QString& suffix) {
    if (suffix == QStringLiteral("mp4")) {
        return QObject::tr("MP4 Video (*.mp4)");
    }
    if (suffix == QStringLiteral("mkv")) {
        return QObject::tr("Matroska Video (*.mkv)");
    }
    if (suffix == QStringLiteral("mxf")) {
        return QObject::tr("MXF OP1a (*.mxf)");
    }
    if (suffix == QStringLiteral("exr")) {
        return QObject::tr("OpenEXR sequence (*.exr)");
    }
    return QObject::tr("QuickTime Movie (*.mov)");
}

QString bitDepthText(int bits) {
    return QObject::tr("%1 bit").arg(bits);
}

} // namespace

VideoExportOptionsDialog::VideoExportOptionsDialog(QString initialDirectory,
                                                   QSize timelineResolution,
                                                   QWidget* parent)
    : QDialog(parent),
      initialDirectory_(std::move(initialDirectory)),
      timelineResolution_(timelineResolution),
      codecCombo_(new QComboBox(this)),
      containerCombo_(new QComboBox(this)),
      presetCombo_(new QComboBox(this)),
      sizeLabel_(new QLabel(this)),
      orientationGroup_(new QButtonGroup(this)),
      bitDepthCombo_(new QComboBox(this)),
      chromaLabel_(new QLabel(this)),
      alphaCheck_(new QCheckBox(tr("Alpha channel (transparency)"), this)),
      layersCombo_(new QComboBox(this)),
      compressionCombo_(new QComboBox(this)),
      lockLabel_(new QLabel(this)),
      audioCodecCombo_(new QComboBox(this)),
      audioLayoutCombo_(new QComboBox(this)),
      audioLoudnessCombo_(newLoudnessCombo(this)),
      audioNote_(new QLabel(this)),
      captionsCombo_(new QComboBox(this)),
      colorLabel_(new QLabel(this)),
      outputColorCombo_(new QComboBox(this)),
      outputPathEdit_(new QLineEdit(this)),
      partsCheck_(new QCheckBox(tr("Save in parts"), this)),
      partsSpin_(new QSpinBox(this)) {
    partsCheck_->setObjectName(QStringLiteral("exportInParts"));
    partsCheck_->setChecked(QSettings().value(PartsKey, true).toBool());
    partsCheck_->setToolTip(tr("Finished parts are kept beside the file until it is complete. An export that stopped (canceled, "
                               "a crash, no power) goes on after the last one when you start it again.\n"
                               "Needs the size of the film twice while it is put together."));
    partsSpin_->setObjectName(QStringLiteral("exportParts"));
    partsSpin_->setRange(1, VideoExportRequest::MostParts);
    partsSpin_->setSpecialValueText(tr("Automatic"));
    partsSpin_->setToolTip(tr("Parts of the same length, up to %1. Automatic: a new one every few minutes, as the settings say (Memory).").arg(VideoExportRequest::MostParts));
    outputColorCombo_->setObjectName(QStringLiteral("exportOutputColorSpace"));
    outputColorCombo_->addItem(QString(), QString()); // text: updateCodecControls()
    outputColorCombo_->setToolTip(
        tr("Last stage of the color pipeline: the viewer's display/view transform (an EXR "
           "sequence: the working space), or a target color space (e.g. ACES2065-1 for VFX "
           "deliveries)."));
    if (initialDirectory_.isEmpty()) {
        initialDirectory_ =
            QStandardPaths::writableLocation(QStandardPaths::MoviesLocation);
    }
    if (initialDirectory_.isEmpty()) {
        initialDirectory_ = QDir::homePath();
    }
    if (timelineResolution_.isEmpty()) {
        timelineResolution_ = QSize(1920, 1080);
    }

    setWindowTitle(tr("Export Video"));
    setModal(true);
    setMinimumWidth(UiMetrics::scaled(font(), 30.0));

    codecCombo_->setObjectName(QStringLiteral("exportCodec"));
    containerCombo_->setObjectName(QStringLiteral("exportContainer"));
    presetCombo_->setObjectName(QStringLiteral("exportResolutionPreset"));
    sizeLabel_->setObjectName(QStringLiteral("exportSize"));
    bitDepthCombo_->setObjectName(QStringLiteral("exportBitDepth"));
    chromaLabel_->setObjectName(QStringLiteral("exportChroma"));
    alphaCheck_->setObjectName(QStringLiteral("exportAlpha"));
    lockLabel_->setObjectName(QStringLiteral("exportBitDepthLock"));
    layersCombo_->setObjectName(QStringLiteral("exportLayers"));
    layersCombo_->addItem(tr("Picture only"), static_cast<int>(ExportExr::Layers::Picture));
    layersCombo_->addItem(tr("All layers, one part each"), static_cast<int>(ExportExr::Layers::Parts));
    layersCombo_->addItem(tr("All layers in one part"), static_cast<int>(ExportExr::Layers::OnePart));
    layersCombo_->addItem(tr("Deep samples"), static_cast<int>(ExportExr::Layers::Deep));
    layersCombo_->setToolTip(tr("Also write every layer that reaches Media Out (depth, normal, position, layers of a "
                                "Shuffle ...), as the node graph hands it on: without grade, fades and timeline effects.\n"
                                "One part holds all layers of a frame in memory at a time.\n"
                                "Deep samples: every sample at Media Out of the topmost clip (R G B A Z ZBack) instead of a "
                                "picture, from a deep node, Deep To Image or Render 3D there."));
    compressionCombo_->setObjectName(QStringLiteral("exportCompression"));
    compressionCombo_->addItem(tr("ZIP (lossless)"), static_cast<int>(ExrCompression::Zip));
    compressionCombo_->addItem(tr("PIZ (lossless, good with grain)"), static_cast<int>(ExrCompression::Piz));
    compressionCombo_->addItem(tr("DWAA (lossy, small)"), static_cast<int>(ExrCompression::Dwaa));
    compressionCombo_->addItem(tr("None"), static_cast<int>(ExrCompression::None));
    compressionCombo_->setToolTip(tr("Layers of data (depth, normals ...) are always written lossless and in 32 bit; "
                                     "with DWAA they use ZIP."));
    audioCodecCombo_->setObjectName(QStringLiteral("exportAudioCodec"));
    audioLayoutCombo_->setObjectName(QStringLiteral("exportAudioLayout"));
    audioLoudnessCombo_->setObjectName(QStringLiteral("exportAudioLoudness"));
    audioNote_->setObjectName(QStringLiteral("exportAudioNote"));
    audioNote_->setWordWrap(true);
    captionsCombo_->setObjectName(QStringLiteral("exportCaptions"));
    captionsCombo_->setToolTip(tr("Where the captions of the timeline go"));
    for (const ExportCaptionsSpec& form : exportCaptionForms()) {
        captionsCombo_->addItem(form.label, static_cast<int>(form.captions));
    }
    colorLabel_->setObjectName(QStringLiteral("exportColorSummary"));
    outputPathEdit_->setObjectName(QStringLiteral("exportOutputPath"));

    for (const ExportCodecSpec& spec : exportCodecs()) {
        codecCombo_->addItem(spec.label, spec.id);
        if (!spec.runtimeEncoder) {
            continue;
        }
        // HEVC / AV1: offered only when an encoder works on this machine.
        bool anyEncoder = false;
        QString reason;
        for (int bits : spec.bitDepths) {
            ExportFormat probe;
            probe.codec = spec.codec;
            probe.bitDepth = bits;
            const ExportEncoderChoice choice = FFmpegVideoEncoder::selectEncoder(probe);
            anyEncoder = anyEncoder || choice.available();
            if (!choice.available() && reason.isEmpty()) {
                reason = choice.reason;
            }
        }
        if (!anyEncoder) {
            if (auto* model = qobject_cast<QStandardItemModel*>(codecCombo_->model())) {
                QStandardItem* item = model->item(codecCombo_->count() - 1);
                item->setEnabled(false);
                item->setToolTip(reason);
            }
        }
    }

    presetCombo_->addItem(tr("Timeline (%1 × %2)")
                              .arg(timelineResolution_.width())
                              .arg(timelineResolution_.height()),
                          TimelinePresetId);
    for (const TimelineResolutionPreset& preset : TimelineSettings::resolutionPresets()) {
        presetCombo_->addItem(tr("%1 (%2 × %3)").arg(preset.label)
                                  .arg(preset.size.width()).arg(preset.size.height()),
                              preset.id);
    }
    // Fixed resolutions only: a preset plus an orientation, no free entry.
    presetCombo_->setToolTip(tr("Fixed export resolution; the orientation turns it."));

    auto* orientationRow = new QHBoxLayout;
    const struct {
        ExportOrientation orientation;
        const char* objectName;
    } orientations[] = {
        {ExportOrientation::Landscape, "exportLandscape"},
        {ExportOrientation::Portrait, "exportPortrait"},
        {ExportOrientation::Square, "exportSquare"},
    };
    for (const auto& entry : orientations) {
        auto* button = new QToolButton(this);
        button->setObjectName(QString::fromLatin1(entry.objectName));
        button->setText(orientationLabel(entry.orientation));
        button->setCheckable(true);
        orientationGroup_->addButton(button, static_cast<int>(entry.orientation));
        orientationRow->addWidget(button);
    }
    orientationRow->addStretch();
    orientationGroup_->setExclusive(true);

    lockLabel_->setWordWrap(true);
    colorLabel_->setWordWrap(true);
    colorLabel_->setVisible(false);
    outputPathEdit_->setReadOnly(true);
    outputPathEdit_->setPlaceholderText(tr("Choose an output file"));
    auto* destinationRow = new QHBoxLayout;
    destinationRow->addWidget(outputPathEdit_);
    auto* browseButton = new QPushButton(tr("Browse..."), this);
    destinationRow->addWidget(browseButton);

    auto* form = new QWidget(this);
    auto* formLayout = form_ = new QFormLayout(form);
    formLayout->setContentsMargins(0, 0, 0, 0);
    formLayout->addRow(tr("Codec:"), codecCombo_);
    formLayout->addRow(tr("Container:"), containerCombo_);
    formLayout->addRow(tr("Resolution:"), presetCombo_);
    formLayout->addRow(tr("Size:"), sizeLabel_);
    formLayout->addRow(tr("Orientation:"), orientationRow);
    formLayout->addRow(tr("Bit depth:"), bitDepthCombo_);
    formLayout->addRow(tr("Chroma:"), chromaLabel_);
    formLayout->addRow(tr("Alpha:"), alphaCheck_);
    formLayout->addRow(tr("Layers:"), layersCombo_);
    formLayout->addRow(tr("Compression:"), compressionCombo_);
    formLayout->addRow(QString(), lockLabel_);
    formLayout->addRow(tr("Audio:"), audioCodecCombo_);
    formLayout->addRow(tr("Channels:"), audioLayoutCombo_);
    formLayout->addRow(QString(), audioNote_);
    formLayout->addRow(tr("Loudness:"), audioLoudnessCombo_);
    formLayout->addRow(tr("Captions:"), captionsCombo_);
    formLayout->addRow(tr("Output color:"), outputColorCombo_);
    formLayout->addRow(QString(), colorLabel_);
    formLayout->addRow(tr("Save to:"), destinationRow);
    auto* partsRow = new QHBoxLayout;
    partsRow->addWidget(partsCheck_);
    partsRow->addWidget(partsSpin_);
    partsRow->addStretch();
    formLayout->addRow(tr("Safety:"), partsRow);
    const auto updateParts = [this] {
        const bool video = !exportCodecSpec(exportCodecFromId(codecCombo_->currentData().toString())).imageSequence;
        partsCheck_->setEnabled(video); // pictures are files of their own
        partsSpin_->setEnabled(video && partsCheck_->isChecked());
    };
    connect(partsCheck_, &QCheckBox::toggled, this, updateParts);
    connect(codecCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, updateParts);
    updateParts();

    auto* buttons = new QDialogButtonBox(
        QDialogButtonBox::Save | QDialogButtonBox::Cancel, this);
    buttons->button(QDialogButtonBox::Save)->setText(tr("Export"));

    auto* layout = new QVBoxLayout(this);
    layout->addWidget(new ScrollPanel(ScrollPanel::Kind::Panel, form, this), 1);
    layout->addWidget(buttons);

    connect(browseButton, &QPushButton::clicked, this, [this] { browseForOutput(); });
    connect(codecCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) {
                updateCodecControls();
                updateOutputExtension();
            });
    connect(containerCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) {
                updateAudioCodecs();
                updateOutputExtension();
            });
    connect(audioCodecCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) {
                audioChoice_ = static_cast<ExportAudioCodec>(audioCodecCombo_->currentData().toInt());
                updateAudioLayouts();
            });
    connect(bitDepthCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) { updateEncoderInfo(); });
    connect(presetCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) { applyPreset(); });
    connect(orientationGroup_, &QButtonGroup::idClicked,
            this, [this](int id) { applyOrientation(id); });
    connect(buttons, &QDialogButtonBox::accepted, this, [this] { accept(); });
    connect(buttons, &QDialogButtonBox::rejected, this, [this] { reject(); });

    ExportFormat initial;
    initial.resolution = timelineResolution_;
    setFormat(initial);
}

void VideoExportOptionsDialog::setFormat(const ExportFormat& requested) {
    const ExportFormat format = requested.normalized();
    audioChoice_ = requested.audio.codec;
    {
        const QSignalBlocker blocker(codecCombo_);
        codecCombo_->setCurrentIndex(
            std::max(0, codecCombo_->findData(exportCodecSpec(format.codec).id)));
    }
    updateCodecControls();
    containerCombo_->setCurrentIndex(
        std::max(0, containerCombo_->findData(format.container)));
    const int bitIndex = bitDepthCombo_->findData(format.bitDepth);
    if (bitIndex >= 0) {
        bitDepthCombo_->setCurrentIndex(bitIndex);
    }
    alphaCheck_->setChecked(format.alpha);
    layersCombo_->setCurrentIndex(std::max(0, layersCombo_->findData(static_cast<int>(format.exr.layers))));
    compressionCombo_->setCurrentIndex(std::max(0, compressionCombo_->findData(static_cast<int>(format.exr.compression))));
    captionsCombo_->setCurrentIndex(captionsCombo_->findData(static_cast<int>(format.captions)));
    const int layoutIndex = audioLayoutCombo_->findData(static_cast<int>(format.audio.layout));
    audioLayoutCombo_->setCurrentIndex(std::max(0, layoutIndex));
    chooseLoudness(*audioLoudnessCombo_, format.audio.targetLufs);
    setResolution(format.resolution);
    updateOutputExtension();
}

ExportFormat VideoExportOptionsDialog::format() const {
    ExportFormat format;
    format.codec = exportCodecFromId(codecCombo_->currentData().toString());
    format.container = containerCombo_->currentData().toString();
    format.resolution = currentResolution();
    format.bitDepth = bitDepthCombo_->currentData().toInt();
    format.alpha = alphaCheck_->isEnabled() && alphaCheck_->isChecked();
    format.audio.codec = static_cast<ExportAudioCodec>(audioCodecCombo_->currentData().toInt());
    format.audio.layout = static_cast<SpeakerLayout>(audioLayoutCombo_->currentData().toInt());
    format.audio.targetLufs = chosenLoudness(*audioLoudnessCombo_);
    format.exr = {static_cast<ExportExr::Layers>(layersCombo_->currentData().toInt()),
                  static_cast<ExrCompression>(compressionCombo_->currentData().toInt())};
    format.captions = static_cast<ExportCaptions>(captionsCombo_->currentData().toInt());
    return format.normalized();
}

bool VideoExportOptionsDialog::inParts() const { return partsCheck_->isEnabled() && partsCheck_->isChecked(); }
int VideoExportOptionsDialog::parts() const { return partsSpin_->value() > 1 ? partsSpin_->value() : 0; }

// A container without a subtitle stream does not offer one.
void VideoExportOptionsDialog::updateCaptions() {
    const int stream = captionsCombo_->findData(static_cast<int>(ExportCaptions::Stream));
    const bool carries = carriesCaptions(containerCombo_->currentData().toString());
    if (auto* model = qobject_cast<QStandardItemModel*>(captionsCombo_->model())) {
        model->item(stream)->setEnabled(carries);
    }
    if (!carries && captionsCombo_->currentIndex() == stream) {
        captionsCombo_->setCurrentIndex(captionsCombo_->findData(static_cast<int>(ExportCaptions::SubRip)));
    }
}

void VideoExportOptionsDialog::setProjectLayout(SpeakerLayout layout) {
    projectLayout_ = layout;
    updateAudioLayouts();
}

void VideoExportOptionsDialog::updateAudioCodecs() {
    const QVector<ExportAudioCodec>& codecs =
        exportAudioCodecs(containerCombo_->currentData().toString());
    {
        const QSignalBlocker blocker(audioCodecCombo_);
        audioCodecCombo_->clear();
        for (const ExportAudioCodec codec : codecs) {
            audioCodecCombo_->addItem(exportAudioCodecSpec(codec).label, static_cast<int>(codec));
        }
        audioCodecCombo_->setCurrentIndex(
            std::max(0, audioCodecCombo_->findData(static_cast<int>(audioChoice_))));
    }
    audioCodecCombo_->setEnabled(codecs.size() > 1);
    updateCaptions();
    updateAudioLayouts();
}

void VideoExportOptionsDialog::updateAudioLayouts() {
    const ExportAudioCodecSpec& spec = exportAudioCodecSpec(
        static_cast<ExportAudioCodec>(audioCodecCombo_->currentData().toInt()));
    const QString container = containerCombo_->currentData().toString();
    if (audioCodecCombo_->count() == 0) {
        audioLayoutCombo_->clear();
        audioLayoutCombo_->setEnabled(false);
        audioLoudnessCombo_->setEnabled(false);
        audioNote_->setText(tr("A picture sequence has no sound; Export Audio writes it."));
        audioNote_->setVisible(true);
        return;
    }
    const QString project = QString::fromLatin1(speakerLayoutInfo(projectLayout_).label);
    const bool surround = projectLayout_ != SpeakerLayout::Stereo;
    const bool fits = speakerCount(projectLayout_) <= spec.maximumChannels;
    // A stereo choice in a surround project stays one, whatever else changes.
    audioLoudnessCombo_->setEnabled(true);
    const bool keepStereo = audioLayoutCombo_->count() > 1 && audioLayoutCombo_->currentIndex() == 1;
    audioLayoutCombo_->clear();
    if (surround && fits) {
        audioLayoutCombo_->addItem(project, static_cast<int>(projectLayout_));
    }
    audioLayoutCombo_->addItem(surround ? tr("Stereo downmix (2.0)")
                                        : QString::fromLatin1(speakerLayoutInfo(SpeakerLayout::Stereo).label),
                               static_cast<int>(SpeakerLayout::Stereo));
    audioLayoutCombo_->setCurrentIndex(keepStereo && audioLayoutCombo_->count() > 1 ? 1 : 0);
    audioLayoutCombo_->setEnabled(audioLayoutCombo_->count() > 1);

    QString note;
    if (surround && !fits) {
        note = tr("%1 holds at most %2 channels, so the %3 mix is written as its stereo downmix. "
                  "PCM in MOV or MKV holds all of them.")
                   .arg(spec.label).arg(spec.maximumChannels).arg(project);
    } else if (surround && container == QStringLiteral("mxf")) {
        note = tr("MXF stores the channels in the order %1, without speaker names.").arg([this] {
            QStringList names;
            const SpeakerLayoutInfo& info = speakerLayoutInfo(projectLayout_);
            for (int channel = 0; channel < info.channels; ++channel) {
                names.append(QString::fromLatin1(info.speakers[static_cast<std::size_t>(channel)].label));
            }
            return names.join(QLatin1Char(' '));
        }());
    }
    audioNote_->setText(note);
    audioNote_->setVisible(!note.isEmpty());
}

QString VideoExportOptionsDialog::outputPath() const {
    return outputPathEdit_->text();
}

void VideoExportOptionsDialog::setOutputColorSpaces(const QStringList& colorSpaces) {
    const QString current = outputColorSpace();
    while (outputColorCombo_->count() > 1) {
        outputColorCombo_->removeItem(1);
    }
    for (const QString& space : colorSpaces) {
        outputColorCombo_->addItem(space, space);
    }
    const int index = outputColorCombo_->findData(current);
    outputColorCombo_->setCurrentIndex(index < 0 ? 0 : index);
}

void VideoExportOptionsDialog::setOutputColorSpace(const QString& colorSpace) {
    const int index = outputColorCombo_->findData(colorSpace);
    outputColorCombo_->setCurrentIndex(index < 0 ? 0 : index);
}

QString VideoExportOptionsDialog::outputColorSpace() const {
    return outputColorCombo_->currentData().toString();
}

void VideoExportOptionsDialog::setColorSummary(const QString& summary) {
    colorLabel_->setText(summary);
    colorLabel_->setVisible(!summary.isEmpty());
}

void VideoExportOptionsDialog::accept() {
    if (outputPathEdit_->text().isEmpty()) {
        QMessageBox::warning(this, tr("No output file selected"),
                             tr("Choose where to save the exported video."));
        return;
    }
    const ExportFormat chosen = format();
    if (exportCodecSpec(chosen.codec).runtimeEncoder) {
        const ExportEncoderChoice choice = FFmpegVideoEncoder::selectEncoder(chosen);
        if (!choice.available()) {
            QMessageBox::warning(this, tr("No encoder available"), choice.reason);
            return;
        }
    }
    updateOutputExtension();
    if (exportCodecSpec(chosen.codec).imageSequence) {
        // The file dialog asked for one name, the export writes many.
        const ImageSequence existing = ImageSequence::find(outputPath());
        if (!existing.isEmpty() &&
            QMessageBox::question(this, tr("Replace files?"),
                                  tr("%1 already has %n file(s). Files with the same numbers are replaced.", nullptr,
                                     static_cast<int>(existing.numbers().size()))
                                      .arg(QFileInfo(existing.pattern()).fileName())) != QMessageBox::Yes) {
            return;
        }
    }
    QSettings().setValue(PartsKey, partsCheck_->isChecked());
    QDialog::accept();
}

void VideoExportOptionsDialog::updateCodecControls() {
    const ExportCodecSpec& spec =
        exportCodecSpec(exportCodecFromId(codecCombo_->currentData().toString()));

    const QString previousContainer = containerCombo_->currentData().toString();
    {
        const QSignalBlocker blocker(containerCombo_);
        containerCombo_->clear();
        for (const QString& suffix : spec.containers) {
            containerCombo_->addItem(QStringLiteral(".") + suffix, suffix);
        }
        const int index = containerCombo_->findData(previousContainer);
        containerCombo_->setCurrentIndex(std::max(0, index));
    }
    containerCombo_->setEnabled(spec.containers.size() > 1);
    updateAudioCodecs();

    const int previousBits = bitDepthCombo_->currentData().toInt();
    bitDepthCombo_->clear();
    for (int bits : spec.bitDepths) {
        bitDepthCombo_->addItem(bitDepthText(bits), bits);
    }
    const int bitIndex = bitDepthCombo_->findData(previousBits);
    bitDepthCombo_->setCurrentIndex(bitIndex >= 0 ? bitIndex : 0);
    // A codec-fixed depth stays visible but cannot be changed: offering a
    // choice would contradict (or silently rewrite) the codec profile.
    bitDepthCombo_->setEnabled(!spec.bitDepthFixed());
    chromaLabel_->setText(spec.chroma);
    form_->setRowVisible(layersCombo_, spec.imageSequence);
    form_->setRowVisible(compressionCombo_, spec.imageSequence);
    outputColorCombo_->setItemText(0, spec.imageSequence ? tr("Working space (no display transform)")
                                                         : tr("Viewer display / view"));
    // Codecs without an alpha channel lock the option off, like a fixed bit
    // depth: the file could not carry what the dialog promised.
    alphaCheck_->setEnabled(spec.alphaSupported);
    if (!spec.alphaSupported) {
        alphaCheck_->setChecked(false);
    }
    alphaCheck_->setToolTip(spec.alphaSupported
        ? tr("Keep the source alpha; empty areas stay transparent.")
        : spec.alphaReason);
    if (spec.bitDepthFixed()) {
        lockLabel_->setText(tr("Fixed by the codec: %1 %2. %3")
                                .arg(bitDepthText(spec.bitDepths.front()), spec.chroma,
                                     spec.fixedReason));
    }
    updateEncoderInfo();
}

void VideoExportOptionsDialog::updateEncoderInfo() {
    const ExportCodecSpec& spec =
        exportCodecSpec(exportCodecFromId(codecCombo_->currentData().toString()));
    if (spec.bitDepthFixed()) {
        return;
    }
    if (spec.imageSequence) {
        lockLabel_->setText(tr("One file per frame from number %1, float samples (32 bit) or half (16 bit).")
                                .arg(ExrSequenceWriter::FirstNumber));
        return;
    }
    if (!spec.runtimeEncoder) {
        lockLabel_->setText(tr("Lossless; choose 8, 10, 12 or 16 bit per channel."));
        return;
    }
    const ExportEncoderChoice choice = FFmpegVideoEncoder::selectEncoder(format());
    lockLabel_->setText(choice.available()
        ? tr("Encoder: %1 (%2).").arg(choice.label, choice.hardware ? tr("hardware")
                                                                    : tr("software"))
        : choice.reason);
}

void VideoExportOptionsDialog::applyPreset() {
    if (updating_) {
        return;
    }
    const QString id = presetCombo_->currentData().toString();
    baseResolution_ = presetSize(id);
    // A preset brings its own orientation (e.g. Vertical 1080 × 1920).
    orientation_ = orientationOf(baseResolution_);
    updateResolutionControls();
}

QSize VideoExportOptionsDialog::presetSize(const QString& id) const {
    for (const TimelineResolutionPreset& preset : TimelineSettings::resolutionPresets()) {
        if (preset.id == id) {
            return preset.size;
        }
    }
    return timelineResolution_;
}

void VideoExportOptionsDialog::setResolution(const QSize& size) {
    // A size from a project or format: it becomes the base, and the preset
    // list shows where it comes from (the timeline entry wins).
    baseResolution_ = size;
    orientation_ = orientationOf(size);
    QString presetId = TimelinePresetId;
    if (size != timelineResolution_ && size.transposed() != timelineResolution_) {
        for (const TimelineResolutionPreset& preset : TimelineSettings::resolutionPresets()) {
            if (preset.size == size || preset.size.transposed() == size) {
                presetId = preset.id;
                baseResolution_ = preset.size;
                break;
            }
        }
    } else {
        baseResolution_ = timelineResolution_;
    }
    {
        const QSignalBlocker blocker(presetCombo_);
        presetCombo_->setCurrentIndex(std::max(0, presetCombo_->findData(presetId)));
    }
    updateResolutionControls();
}

void VideoExportOptionsDialog::applyOrientation(int orientation) {
    orientation_ = static_cast<ExportOrientation>(orientation);
    updateResolutionControls();
}

void VideoExportOptionsDialog::updateResolutionControls() {
    const QSize size = currentResolution();
    sizeLabel_->setText(tr("%1 × %2 px").arg(size.width()).arg(size.height()));
    if (QAbstractButton* button = orientationGroup_->button(static_cast<int>(orientation_))) {
        button->setChecked(true);
    }
}

QSize VideoExportOptionsDialog::currentResolution() const {
    // Fixed: the preset turned by the orientation, always even.
    return ExportFormat{ExportCodec::FFV1, QStringLiteral("mkv"),
                        withOrientation(baseResolution_, orientation_)}
        .normalized().resolution;
}

void VideoExportOptionsDialog::browseForOutput() {
    const QString suffix = containerCombo_->currentData().toString();
    const QString filter = containerFilter(suffix);
    const QString currentPath = outputPathEdit_->text();
    const QString suggestedName = currentPath.isEmpty()
        ? QDir(initialDirectory_).filePath(QStringLiteral("Untitled.") + suffix)
        : currentPath;
    const QString path = QFileDialog::getSaveFileName(
        this, tr("Choose Export Location"), suggestedName, filter);
    if (path.isEmpty()) {
        return;
    }
    // A suffix the codec allows selects that container; any other is replaced.
    const int containerIndex =
        containerCombo_->findData(QFileInfo(path).suffix().toLower());
    if (containerIndex >= 0) {
        containerCombo_->setCurrentIndex(containerIndex);
    }
    outputPathEdit_->setText(path);
    updateOutputExtension();
}

void VideoExportOptionsDialog::updateOutputExtension() {
    const QString path = outputPathEdit_->text();
    if (path.isEmpty()) {
        return;
    }
    const QFileInfo fileInfo(path);
    const QString suffix = containerCombo_->currentData().toString();
    if (suffix.isEmpty()) {
        return;
    }
    QString named = path;
    if (fileInfo.suffix().compare(suffix, Qt::CaseInsensitive) != 0) {
        // A movie carries no number of a frame.
        static const QRegularExpression number(QStringLiteral("[._]?%0\\d+d$"));
        named = QDir(fileInfo.path()).filePath(fileInfo.completeBaseName().remove(number) + QLatin1Char('.') + suffix);
    }
    if (exportCodecSpec(exportCodecFromId(codecCombo_->currentData().toString())).imageSequence) {
        named = ImageSequence::toWrite(QDir::fromNativeSeparators(named)).pattern();
    }
    outputPathEdit_->setText(QDir::cleanPath(named));
}
