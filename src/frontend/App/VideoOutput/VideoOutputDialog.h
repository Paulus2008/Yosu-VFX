#pragma once

#include "backend/VideoOutput/VideoOutput.h"

#include <QDialog>

class QComboBox;
class QLabel;
class QPushButton;

// Chooses where the picture of the timeline goes besides the screen (an SDI card,
// NDI, the loopback), in which format, and switches it on and off. Shows how it
// goes. The choice is remembered for the next time.
class VideoOutputDialog final : public QDialog {
public:
    // `wanted`: size and rate of the timeline, for the first choice.
    VideoOutputDialog(VideoOutput& output, std::vector<std::shared_ptr<VideoOutputDevice>> devices, const OutputFormat& wanted, QWidget* parent = nullptr);

    // Called after it was started: the output shows black until it gets a frame.
    void setStartedHandler(std::function<void()> handler) { startedHandler_ = std::move(handler); }

private:
    void showFormats();
    void toggle();
    void refresh();
    void showFailure(const QString& reason);

    VideoOutput& output_;
    std::vector<std::shared_ptr<VideoOutputDevice>> devices_;
    std::vector<OutputFormat> formats_; // of the chosen device
    OutputFormat wanted_;
    std::function<void()> startedHandler_;
    QString failure_;
    QComboBox* device_ = nullptr;
    QComboBox* format_ = nullptr;
    QComboBox* channels_ = nullptr;
    QLabel* state_ = nullptr;
    QPushButton* send_ = nullptr;
};
