#include "AudioExportDialog.h"

#include "App/Theme/UiMetrics.h"
#include "App/Workspace/ScrollPanel.h"

#include "LoudnessCombo.h"
#include "TimelineAudioMix.h"
#include "backend/Export/Audio/AudioExportJob.h"
#include "backend/Export/Encode/AudioFileEncoder.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QSignalBlocker>
#include <QStandardItemModel>
#include <QStandardPaths>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

namespace {

constexpr int PollMs = 50;
constexpr int ProgressSteps = 1000;

QString bitDepthText(int bits) {
    return bits == 32 ? QObject::tr("32 bit float") : QObject::tr("%1 bit").arg(bits);
}

// Fills `combo` and keeps its choice where it is still offered.
template<typename Values, typename Text>
void refill(QComboBox* combo, const Values& values, int fallback, Text text) {
    const QSignalBlocker blocker(combo);
    const int before = combo->count() > 0 ? combo->currentData().toInt() : fallback;
    combo->clear();
    for (const int value : values) {
        combo->addItem(text(value), value);
    }
    const int kept = combo->findData(before);
    combo->setCurrentIndex(kept >= 0 ? kept : std::max(0, combo->findData(fallback)));
    combo->setEnabled(combo->count() > 1);
}

} // namespace

AudioExportDialog::AudioExportDialog(TimelineAudio audio, const QString& initialDirectory,
                                     QWidget* parent)
    : QDialog(parent),
      audio_(std::move(audio)),
      codecCombo_(new QComboBox(this)),
      bitDepthCombo_(new QComboBox(this)),
      rateCombo_(new QComboBox(this)),
      layoutCombo_(new QComboBox(this)),
      layoutNote_(new QLabel(this)),
      loudnessCombo_(newLoudnessCombo(this)),
      stemsCheck_(new QCheckBox(tr("Also export every audible track as its own file"), this)),
      pathEdit_(new QLineEdit(this)),
      browseButton_(new QPushButton(tr("Browse..."), this)),
      status_(new QLabel(this)),
      progress_(new QProgressBar(this)),
      exportButton_(new QPushButton(tr("Export"), this)),
      closeButton_(new QPushButton(tr("Close"), this)),
      pollTimer_(new QTimer(this)) {
    setWindowTitle(tr("Export Audio"));
    setModal(true);
    setMinimumWidth(UiMetrics::scaled(font(), 30.0));
    codecCombo_->setObjectName(QStringLiteral("audioExportCodec"));
    bitDepthCombo_->setObjectName(QStringLiteral("audioExportBitDepth"));
    rateCombo_->setObjectName(QStringLiteral("audioExportSampleRate"));
    layoutCombo_->setObjectName(QStringLiteral("audioExportLayout"));
    loudnessCombo_->setObjectName(QStringLiteral("audioExportLoudness"));
    stemsCheck_->setObjectName(QStringLiteral("audioExportStems"));
    pathEdit_->setObjectName(QStringLiteral("audioExportPath"));
    status_->setObjectName(QStringLiteral("audioExportStatus"));
    exportButton_->setObjectName(QStringLiteral("audioExportStart"));
    closeButton_->setObjectName(QStringLiteral("audioExportClose"));

    for (const AudioExportCodecSpec& spec : audioExportCodecs()) {
        codecCombo_->addItem(spec.label, static_cast<int>(spec.codec));
        if (!AudioFileEncoder::isAvailable(spec.codec)) {
            if (auto* model = qobject_cast<QStandardItemModel*>(codecCombo_->model())) {
                QStandardItem* item = model->item(codecCombo_->count() - 1);
                item->setEnabled(false);
                item->setToolTip(tr("This FFmpeg build has no encoder for it."));
            }
        }
    }
    stemsCheck_->setToolTip(tr("The stems carry fader, position and master, so together they "
                               "are the mix. Muted tracks are left out."));
    layoutNote_->setWordWrap(true);
    status_->setWordWrap(true);
    progress_->setRange(0, ProgressSteps);
    progress_->setVisible(false);

    auto* target = new QHBoxLayout;
    target->addWidget(pathEdit_, 1);
    target->addWidget(browseButton_);
    auto* fields = new QWidget(this);
    auto* form = new QFormLayout(fields);
    form->setContentsMargins(0, 0, 0, 0);
    form->addRow(tr("Format:"), codecCombo_);
    form->addRow(tr("Bit depth:"), bitDepthCombo_);
    form->addRow(tr("Sample rate:"), rateCombo_);
    form->addRow(tr("Channels:"), layoutCombo_);
    form->addRow(QString(), layoutNote_);
    form->addRow(tr("Loudness:"), loudnessCombo_);
    form->addRow(tr("Stems:"), stemsCheck_);
    form->addRow(tr("Save to:"), target);
    auto* buttons = new QHBoxLayout;
    buttons->addStretch();
    buttons->addWidget(exportButton_);
    buttons->addWidget(closeButton_);
    auto* layout = new QVBoxLayout(this);
    layout->addWidget(new ScrollPanel(ScrollPanel::Kind::Panel, fields, this), 1);
    layout->addWidget(progress_);
    layout->addWidget(status_);
    layout->addLayout(buttons);

    QString directory = initialDirectory;
    if (directory.isEmpty()) {
        directory = QStandardPaths::writableLocation(QStandardPaths::MusicLocation);
    }
    pathEdit_->setText(QDir(directory.isEmpty() ? QDir::homePath() : directory)
                           .filePath(QStringLiteral("Untitled.wav")));

    connect(codecCombo_, &QComboBox::currentIndexChanged, this, [this] {
        updateFormatControls();
        updateSuffix();
    });
    connect(browseButton_, &QPushButton::clicked, this, [this] { browse(); });
    connect(exportButton_, &QPushButton::clicked, this, [this] { startExport(); });
    connect(closeButton_, &QPushButton::clicked, this, [this] { reject(); });
    pollTimer_->setInterval(PollMs);
    connect(pollTimer_, &QTimer::timeout, this, [this] { poll(); });
    updateFormatControls();
    exportButton_->setDefault(true);
}

AudioExportDialog::~AudioExportDialog() = default;

AudioExportFormat AudioExportDialog::format() const {
    AudioExportFormat format;
    format.codec = static_cast<AudioExportCodec>(codecCombo_->currentData().toInt());
    format.bitDepth = bitDepthCombo_->currentData().toInt();
    format.sampleRate = rateCombo_->currentData().toInt();
    format.layout = static_cast<SpeakerLayout>(layoutCombo_->currentData().toInt());
    return format.normalized();
}

void AudioExportDialog::setOutputPath(const QString& path) {
    pathEdit_->setText(path);
    updateSuffix();
}

QString AudioExportDialog::outputPath() const {
    return pathEdit_->text().trimmed();
}

void AudioExportDialog::updateFormatControls() {
    const AudioExportCodecSpec& spec =
        audioExportCodecSpec(static_cast<AudioExportCodec>(codecCombo_->currentData().toInt()));
    if (spec.bitDepths.isEmpty()) {
        const QSignalBlocker blocker(bitDepthCombo_);
        bitDepthCombo_->clear();
        bitDepthCombo_->addItem(tr("Set by the codec"), 0);
        bitDepthCombo_->setEnabled(false);
    } else {
        const bool wasLossy = bitDepthCombo_->currentData().toInt() == 0;
        if (wasLossy) {
            bitDepthCombo_->clear();
        }
        refill(bitDepthCombo_, spec.bitDepths, 24, bitDepthText);
    }
    refill(rateCombo_, spec.sampleRates, 48000,
           [](int rate) { return tr("%1 kHz").arg(rate / 1000.0); });

    // The project's own layout first: that is what was mixed.
    const SpeakerLayout project = audio_.mix.layout();
    std::vector<int> layouts;
    const bool adm = spec.codec == AudioExportCodec::Adm;
    if (project != SpeakerLayout::Stereo && speakerCount(project) <= spec.maximumChannels) {
        layouts.push_back(static_cast<int>(project));
    }
    if (layouts.empty() || !adm) {
        layouts.push_back(static_cast<int>(SpeakerLayout::Stereo));
    }
    // The tracks of an ADM file are apart already.
    stemsCheck_->setEnabled(!adm);
    layoutCombo_->clear();
    refill(layoutCombo_, layouts, layouts.front(), [](int layout) {
        return QString::fromLatin1(speakerLayoutInfo(static_cast<SpeakerLayout>(layout)).label);
    });
    const QString projectLabel = QString::fromLatin1(speakerLayoutInfo(project).label);
    layoutNote_->setText(
        adm ? tr("A %1 bed, then every surround track as an object with its path, or as a pair of "
                 "objects if its clips are stereo. For object-based mixing tools. Muted tracks are left out.").arg(projectLabel)
        : project == SpeakerLayout::Stereo
            ? tr("The project is mixed in stereo.")
            : layouts.size() == 1
                ? tr("%1 holds at most %2 channels; the %3 mix is written as its stereo downmix.")
                      .arg(spec.label).arg(spec.maximumChannels).arg(projectLabel)
                : tr("Stereo is the ITU downmix of the %1 mix.").arg(projectLabel));
}

void AudioExportDialog::updateSuffix() {
    const QString path = outputPath();
    if (path.isEmpty()) {
        return;
    }
    const QString suffix =
        audioExportCodecSpec(static_cast<AudioExportCodec>(codecCombo_->currentData().toInt())).suffix;
    // Only a suffix of these formats is replaced: "Mix 1.2" keeps its name.
    const QFileInfo info(path);
    const auto& specs = audioExportCodecs();
    const bool known = std::any_of(specs.begin(), specs.end(), [&](const AudioExportCodecSpec& spec) {
        return info.suffix().compare(spec.suffix, Qt::CaseInsensitive) == 0;
    });
    const QString base = known ? info.completeBaseName() : info.fileName();
    pathEdit_->setText(info.dir().filePath(base + QLatin1Char('.') + suffix));
}

void AudioExportDialog::browse() {
    const AudioExportCodecSpec& spec = audioExportCodecSpec(format().codec);
    const QString path = QFileDialog::getSaveFileName(
        this, tr("Choose Export Location"), outputPath(),
        QStringLiteral("%1 (*.%2)").arg(spec.label, spec.suffix));
    if (!path.isEmpty()) {
        setOutputPath(path);
    }
}

void AudioExportDialog::setRunning(bool running) {
    for (QWidget* widget : std::initializer_list<QWidget*>{
             codecCombo_, bitDepthCombo_, rateCombo_, layoutCombo_, loudnessCombo_, stemsCheck_, pathEdit_,
             browseButton_, exportButton_}) {
        widget->setEnabled(!running);
    }
    closeButton_->setText(running ? tr("Cancel") : tr("Close"));
    progress_->setVisible(running || succeeded_);
    if (!running) {
        // The fixed choices of the codec are locked again.
        bitDepthCombo_->setEnabled(bitDepthCombo_->count() > 1);
        rateCombo_->setEnabled(rateCombo_->count() > 1);
        layoutCombo_->setEnabled(layoutCombo_->count() > 1);
        stemsCheck_->setEnabled(format().codec != AudioExportCodec::Adm);
    }
}

void AudioExportDialog::startExport() {
    updateSuffix();
    if (outputPath().isEmpty()) {
        status_->setText(tr("Choose where to save the audio."));
        return;
    }
    AudioExportRequest request;
    request.format = format();
    request.plan = timelineAudioMix(audio_.timeline, audio_.mix, audio_.frameRate,
                                    request.format.sampleRate);
    request.totalSamples =
        audio_.frameRate.timeOfFrame(audio_.totalFrames).roundScaled(request.format.sampleRate);
    request.path = outputPath();
    request.stems = stemsCheck_->isEnabled() && stemsCheck_->isChecked();
    request.trackNames = audio_.trackNames;
    request.targetLufs = chosenLoudness(*loudnessCombo_);
    succeeded_ = false;
    progress_->setValue(0);
    status_->setText(tr("Exporting %1...").arg(QFileInfo(request.path).fileName()));
    setRunning(true);
    job_ = std::make_unique<AudioExportJob>(std::move(request));
    pollTimer_->start();
}

void AudioExportDialog::poll() {
    if (!job_) {
        return;
    }
    progress_->setValue(static_cast<int>(job_->progress() * ProgressSteps));
    if (!job_->isFinished()) {
        return;
    }
    pollTimer_->stop();
    const AudioExportJob::Result result = job_->result();
    job_.reset();
    succeeded_ = result.succeeded();
    if (result.cancelled) {
        status_->setText(tr("Export canceled."));
    } else if (!succeeded_) {
        status_->setText(tr("Export failed: %1").arg(result.error));
    } else {
        QString text = result.files.size() == 1
            ? tr("Export complete.") : tr("Export complete: %1 files.").arg(result.files.size());
        if (Loudness::isValid(result.loudness.integrated)) {
            text += tr(" %1 LUFS integrated.").arg(result.loudness.integrated, 0, 'f', 1);
        }
        if (Loudness::isValid(result.loudness.truePeak)) {
            text += tr(" True peak %1 dBTP.").arg(result.loudness.truePeak, 0, 'f', 1);
        }
        if (result.peak > 1.0F && !format().isFloat()) {
            text += tr(" The mix was clipped at 0 dBFS; switch the limiter on, lower the master or export "
                       "32 bit float.");
        }
        status_->setText(text);
    }
    setRunning(false);
}

void AudioExportDialog::reject() {
    if (job_) {
        job_->cancel(); // poll() reports the end
        return;
    }
    QDialog::reject();
}
