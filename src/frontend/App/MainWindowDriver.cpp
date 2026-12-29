#include "MainWindow.h"

#include "Settings/MemorySettings.h"
#include "VideoOutput/VideoOutputDialog.h"
#include "Viewer/ImageViewer.h"
#include "Viewer/SceneViewport.h"
#include "backend/RenderCore/Device/DriverGuard.h"
#include "backend/RenderCore/Device/GpuWatch.h"
#include "backend/RenderCore/Upload/VulkanFrameUploader.h"
#include "backend/VideoOutput/VideoOutput.h"

#include <QApplication>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QStatusBar>
#include <QTimer>

// A crash of the graphics driver takes the Vulkan device, not the program: the viewers go on
// with the CPU, and after a pause everything that needs the device gets a new one. Simulations
// go on from their states in RAM and on the drive.

void MainWindow::watchDriver() {
    driverListener_ = DriverGuard::instance().listen([this](const DriverGuard::Loss&) {
        QMetaObject::invokeMethod(this, [this] { driverCrashed(); }, Qt::QueuedConnection);
    });
    stallListener_ = GpuWatch::instance().listen([this](const std::optional<GpuWatch::Stall>& stall) {
        const QString text = stall ? GpuWatch::describe(*stall) : QString();
        QMetaObject::invokeMethod(this, [this, text] {
            if (text.isEmpty()) {
                statusBar()->showMessage(tr("The GPU goes on."), 4000);
            } else {
                statusBar()->showMessage(text); // stays until it goes on
            }
        }, Qt::QueuedConnection);
    });
}

void MainWindow::driverCrashed() {
    const DriverGuard& guard = DriverGuard::instance();
    const QString why = DriverGuard::describe(guard.last());
    if (guard.losses() >= MemorySettings::load(QSettings()).mostTries) {
        warnOfDriver(why);
        return;
    }
    statusBar()->showMessage(tr("%1 Pictures come from the CPU until it is back.").arg(why), 10000);
    driverTries_ = 0;
    if (!std::exchange(driverWaits_, true)) {
        QTimer::singleShot(guard.pauseMs(), this, [this] { renewDriver(); });
    }
}

void MainWindow::renewDriver() {
    driverWaits_ = false;
    QString error;
    std::shared_ptr<VulkanFrameUploader> next = VulkanFrameUploader::shared(&error);
    if (!next) {
        if (++driverTries_ >= MemorySettings::load(QSettings()).mostTries) {
            warnOfDriver(error);
            return;
        }
        driverWaits_ = true;
        QTimer::singleShot(DriverGuard::instance().pauseMs() + 2000, this, [this] { renewDriver(); });
        return;
    }
    if (next == frameUploader_) {
        return;
    }
    delete videoOutputDialog_; // refers to the output
    const bool wasOut = videoOutput_ && videoOutput_->isRunning();
    videoOutput_.reset();
    frameUploader_ = std::move(next);
    for (QWidget* widget : QApplication::allWidgets()) {
        if (auto* viewer = dynamic_cast<ImageViewer*>(widget)) {
            viewer->renewDevice();
        } else if (auto* scene = dynamic_cast<SceneViewport*>(widget)) {
            scene->renewDevice();
        }
    }
    refreshViewersAfterPipelineChange();
    statusBar()->showMessage(wasOut ? tr("The graphics driver is back. Start the video output again.")
                                    : tr("The graphics driver is back. Yosu gives it less at a time for a while."), 8000);
}

void MainWindow::warnOfDriver(const QString& why) {
    if (findChild<QMessageBox*>(QStringLiteral("driverGaveUp"))) {
        return;
    }
    auto* warning = new QMessageBox(QMessageBox::Warning, tr("The graphics driver keeps failing"),
                                    tr("Yosu has stopped trying. Pictures come from the CPU, 3D scenes and simulations wait."), QMessageBox::Close, this);
    warning->setObjectName(QStringLiteral("driverGaveUp"));
    warning->setInformativeText(tr("%1\n\nYour project is not affected, save it now. A newer or older driver, no overclocking and fewer other programs "
                                   "on the GPU help. How often Yosu tries is in Edit > Settings > Memory.").arg(why));
    QPushButton* again = warning->addButton(tr("Try Again"), QMessageBox::AcceptRole);
    connect(again, &QPushButton::clicked, this, [this] {
        driverTries_ = 0;
        DriverGuard::instance().forget();
        renewDriver();
    });
    warning->setAttribute(Qt::WA_DeleteOnClose);
    warning->open();
}
