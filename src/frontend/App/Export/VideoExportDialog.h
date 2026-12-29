#pragma once

#include "VideoExport.h"

#include <QDialog>

#include <memory>

class ExportPipeline;
class QLabel;
class QProgressBar;
class QPushButton;
class QTimer;

// Progress, status and Cancel of a video export. The work runs in an
// ExportPipeline on its own threads; the window stays responsive.
class VideoExportDialog final : public QDialog {
public:
    VideoExportDialog(VideoExportRequest request, QString outputPath, QWidget* parent = nullptr);
    ~VideoExportDialog() override;

    bool succeeded() const noexcept { return succeeded_; }

protected:
    // While exporting: cancels; the window closes when the threads are done.
    void reject() override;

private:
    void begin(VideoExportRequest request, const QString& outputPath);
    void finish();

    QLabel* statusLabel_ = nullptr;
    QProgressBar* progressBar_ = nullptr;
    QPushButton* cancelButton_ = nullptr;
    QTimer* progressTimer_ = nullptr;
    bool running_ = false;
    bool succeeded_ = false;
    std::unique_ptr<VideoExport> pipeline_;
};
