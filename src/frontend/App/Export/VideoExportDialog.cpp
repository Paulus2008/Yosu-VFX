#include "VideoExportDialog.h"

#include "App/Theme/UiMetrics.h"

#include "VideoExport.h"
#include "backend/Export/Pipeline/ExportPipeline.h"

#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QProgressBar>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

namespace {

constexpr int ProgressIntervalMs = 100;

} // namespace

VideoExportDialog::VideoExportDialog(VideoExportRequest request, QString outputPath, QWidget* parent)
    : QDialog(parent),
      statusLabel_(new QLabel(tr("Preparing export..."), this)),
      progressBar_(new QProgressBar(this)),
      cancelButton_(new QPushButton(tr("Cancel"), this)),
      progressTimer_(new QTimer(this)) {
    statusLabel_->setObjectName(QStringLiteral("exportStatus"));
    cancelButton_->setObjectName(QStringLiteral("exportClose"));
    setWindowTitle(tr("Export Video"));
    setMinimumWidth(UiMetrics::scaled(font(), 26.0));
    setModal(true);

    auto* layout = new QVBoxLayout(this);
    layout->addWidget(new QLabel(QFileInfo(outputPath).fileName(), this));
    statusLabel_->setWordWrap(true);
    layout->addWidget(statusLabel_);
    progressBar_->setRange(0, std::max(1, request.totalFrames));
    progressBar_->setValue(0);
    layout->addWidget(progressBar_);
    auto* buttonRow = new QHBoxLayout;
    buttonRow->addStretch();
    buttonRow->addWidget(cancelButton_);
    layout->addLayout(buttonRow);

    connect(cancelButton_, &QPushButton::clicked, this, [this] { reject(); });
    connect(progressTimer_, &QTimer::timeout, this,
            [this] { progressBar_->setValue(static_cast<int>(pipeline_->encodedFrames())); });
    begin(std::move(request), outputPath);
}

VideoExportDialog::~VideoExportDialog() = default;

void VideoExportDialog::begin(VideoExportRequest request, const QString& outputPath) {
    // From the threads of the pipeline to this one.
    ExportPipeline::Events events;
    events.status = [this](const QString& text) {
        QMetaObject::invokeMethod(this, [this, text] { statusLabel_->setText(text); }, Qt::QueuedConnection);
    };
    events.finished = [this] { QMetaObject::invokeMethod(this, [this] { finish(); }, Qt::QueuedConnection); };
    pipeline_ = makeVideoExport(std::move(request), outputPath, std::move(events));
    if (!pipeline_) {
        statusLabel_->setText(tr("There are no timeline frames to export."));
        cancelButton_->setText(tr("Close"));
        return;
    }
    running_ = true;
    progressTimer_->start(ProgressIntervalMs);
    QTimer::singleShot(0, this, [this] { pipeline_->start(); });
}

void VideoExportDialog::reject() {
    if (running_) {
        statusLabel_->setText(tr("Cancelling..."));
        cancelButton_->setEnabled(false);
        pipeline_->cancel();
        return;
    }
    QDialog::reject();
}

void VideoExportDialog::finish() {
    running_ = false;
    progressTimer_->stop();
    const ExportPipeline::Result& result = pipeline_->result();
    if (result.cancelled) {
        QDialog::reject();
        return;
    }
    succeeded_ = result.succeeded;
    cancelButton_->setEnabled(true);
    cancelButton_->setText(tr("Close"));
    if (!result.succeeded) {
        statusLabel_->setText(result.error);
        if (pipeline_->gaveUp()) {
            auto* warning = new QMessageBox(QMessageBox::Warning, tr("The export has stopped"),
                                            tr("Yosu tried %1 times and does not get past this place.").arg(pipeline_->tries()), QMessageBox::Ok, this);
            warning->setObjectName(QStringLiteral("exportGaveUp"));
            warning->setInformativeText(tr("%1\n\nThe finished parts are kept: export to the same file again to go on after them. Fewer samples, a smaller "
                                           "picture or less RAM for the caches help. How often it tries is in Edit > Settings > Memory.").arg(result.error));
            warning->setAttribute(Qt::WA_DeleteOnClose);
            warning->open();
        }
        return;
    }
    progressBar_->setValue(progressBar_->maximum());
    const bool gpuOnly = result.gpuFrames > 0 && result.cpuFrames == 0;
    const QString effects = !result.usedEffects ? QString()
        : gpuOnly ? tr(", effects: GPU compute") : tr(", effects: CPU reference");
    statusLabel_->setText(gpuOnly ? tr("Export complete (GPU, color: %1%2).").arg(result.colorPath, effects)
                                  : tr("Export complete (%1 GPU, %2 CPU frames).")
                                        .arg(result.gpuFrames).arg(result.cpuFrames));
}
