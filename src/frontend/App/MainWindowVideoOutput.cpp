#include "MainWindow.h"

#include "VideoOutput/VideoOutputDialog.h"
#include "backend/Audio/Playback/AudioMixer.h"

#include <QMenu>

// The timeline on an SDI card, NDI or the loopback.

void MainWindow::addVideoOutputAction(QMenu* menu) {
    QAction* action = menu->addAction(tr("Video Output…"));
    action->setObjectName(QStringLiteral("videoOutputAction"));
    connect(action, &QAction::triggered, this, [this] { showVideoOutput(); });
}

void MainWindow::showVideoOutput() {
    if (videoOutputDialog_) {
        videoOutputDialog_->raise();
        videoOutputDialog_->activateWindow();
        return;
    }
    if (!videoOutput_) {
        videoOutput_ = std::make_unique<VideoOutput>(frameUploader_, timelineMixer_->tap());
    }
    std::vector<std::shared_ptr<VideoOutputDevice>> devices = VideoOutputDevice::all();
    if (videoOutput_->isRunning()) {
        // The running one is asked, not a second one of the same card.
        for (std::shared_ptr<VideoOutputDevice>& device : devices) {
            if (device->id() == videoOutput_->device()->id()) {
                device = videoOutput_->sharedDevice();
            }
        }
    }
    OutputFormat wanted;
    wanted.size = timelineSettings_.resolution;
    wanted.rate = timelineSettings_.frameRate;
    videoOutputDialog_ = new VideoOutputDialog(*videoOutput_, std::move(devices), wanted, this);
    videoOutputDialog_->setAttribute(Qt::WA_DeleteOnClose);
    videoOutputDialog_->setStartedHandler([this] { sendToVideoOutput(); });
    videoOutputDialog_->show();
}

void MainWindow::sendToVideoOutput() {
    if (videoOutput_ && videoOutput_->isRunning()) {
        videoOutput_->show(currentVideoFrame_, OutputTimecode::of(timelineWidget_->timeline().timecode().at(timelineWidget_->playheadFrame())));
    }
}
