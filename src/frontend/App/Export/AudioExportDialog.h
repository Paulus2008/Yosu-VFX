#pragma once

#include "App/Timeline/TimelineModel.h"
#include "backend/Audio/Mix/AudioMix.h"
#include "backend/Export/Format/AudioExportFormat.h"

#include <QDialog>
#include <QString>

#include <map>
#include <memory>
#include <vector>

class AudioExportJob;
class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QProgressBar;
class QPushButton;
class QTimer;

// What an audio export needs of the timeline (a copy: editing goes on).
struct TimelineAudio {
    TimelineModel timeline;
    AudioMix mix;
    FrameRate frameRate{24, 1};
    int totalFrames = 0;
    std::map<int, QString> trackNames; // by track id
};

// File > Export Audio: format, rate, channels, stems and target, then the
// progress of the export in the same window. The work is AudioExportJob's,
// on its own thread; the dialog only polls it.
class AudioExportDialog final : public QDialog {
public:
    AudioExportDialog(TimelineAudio audio, const QString& initialDirectory,
                      QWidget* parent = nullptr);
    ~AudioExportDialog() override;

    AudioExportFormat format() const;
    void setOutputPath(const QString& path);
    QString outputPath() const;
    bool succeeded() const noexcept { return succeeded_; }

protected:
    void reject() override;

private:
    void updateFormatControls();
    void updateSuffix();
    void browse();
    void startExport();
    void poll();
    void setRunning(bool running);

    TimelineAudio audio_;
    QComboBox* codecCombo_ = nullptr;
    QComboBox* bitDepthCombo_ = nullptr;
    QComboBox* rateCombo_ = nullptr;
    QComboBox* layoutCombo_ = nullptr;
    QLabel* layoutNote_ = nullptr;
    QComboBox* loudnessCombo_ = nullptr;
    QCheckBox* stemsCheck_ = nullptr;
    QLineEdit* pathEdit_ = nullptr;
    QPushButton* browseButton_ = nullptr;
    QLabel* status_ = nullptr;
    QProgressBar* progress_ = nullptr;
    QPushButton* exportButton_ = nullptr;
    QPushButton* closeButton_ = nullptr;
    QTimer* pollTimer_ = nullptr;
    std::unique_ptr<AudioExportJob> job_;
    bool succeeded_ = false;
};
