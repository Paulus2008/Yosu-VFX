#include "MainWindow.h"

#include "Media/ProxyMedia.h"
#include "Multicam/MulticamDialog.h"
#include "Multicam/MulticamPanel.h"
#include "backend/ImageIO/MediaAddress.h"

#include <QDockWidget>
#include <QInputDialog>
#include <QMessageBox>
#include <QSplitter>
#include <QStatusBar>

#include <utility>

// The multicam groups of the project: made in the Media Bin, cut in the panel.

void MainWindow::createMulticamDock() {
    MulticamPanel::Host host;
    host.media = [this](const QString& path) {
        const bool video = mediaTypes_.value(path) == QStringLiteral("video");
        return MulticamPanel::Host::Media{video ? proxies_->decodePath(path) : QString(), mediaLengthUs(path), !mediaTypes_.contains(path)};
    };
    host.colour = [this](const QImage& picture) { return cpuVideoFrameColor(picture); };
    host.switchTo = [this](int angle, bool wholeClip) { switchAngle(angle, wholeClip); };
    host.shift = [this](int angle, int frames) {
        const TimelineWidget::MulticamClip at = timelineWidget_->multicamClipAtPlayhead(multicams_);
        const MulticamGroup* group = multicams_.find(at.of.group);
        if (!group || angle < 0 || angle >= static_cast<int>(group->angles.size())) {
            return;
        }
        const int id = group->id;
        const QString path = group->angles[static_cast<std::size_t>(angle)].path;
        const qint64 us = timelineWidget_->frameRate().timeOfFrame(frames).toMicroseconds();
        multicams_.shift(id, angle, us);
        book_.shiftAngle(id, path, us);
        timelineWidget_->shiftAngle(at, path, frames);
        multicamsChanged();
    };
    host.place = [this](int id) {
        if (const MulticamGroup* group = multicams_.find(id)) {
            timelineWidget_->placeMulticam(*group);
        }
    };
    host.rename = [this](int id) {
        const MulticamGroup* group = multicams_.find(id);
        bool accepted = false;
        const QString name = group ? QInputDialog::getText(this, tr("Rename Multicam"), tr("Name:"), QLineEdit::Normal, group->name, &accepted) : QString();
        if (accepted && multicams_.rename(id, name)) {
            multicamsChanged();
        }
    };
    host.remove = [this](int id) {
        const MulticamGroup* group = multicams_.find(id);
        if (group && QMessageBox::question(this, tr("Delete Multicam"),
                                           tr("Delete \"%1\"? Its clips on the timelines stay as they are cut, but cannot change their angle any more.")
                                               .arg(group->name),
                                           QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) == QMessageBox::Yes) {
            multicams_.remove(id);
            multicamsChanged();
        }
    };
    multicamPanel_ = new MulticamPanel(std::move(host), this);
    multicamDock_ = new QDockWidget(tr("Multicam"), this);
    multicamDock_->setObjectName(QStringLiteral("multicamDock"));
    multicamDock_->setWidget(multicamPanel_);
    if (!restoreDockWidget(multicamDock_)) {
        addDockWidget(Qt::LeftDockWidgetArea, multicamDock_);
        multicamDock_->hide(); // comes with the first group
    } else if (!multicamDock_->isHidden()) {
        showMulticamDock();
    } else {
        multicamPlaced_ = true;
    }
    connect(multicamDock_, &QDockWidget::visibilityChanged, this, [this](bool visible) {
        if (visible) {
            refreshMulticam();
        }
    });
    connect(multicamDock_->toggleViewAction(), &QAction::triggered, multicamDock_, [this](bool on) {
        if (on) {
            showMulticamDock();
        }
    });
}

// Beside the bin and the viewer, never over one of them: both are needed while
// angles are cut. Where the user put it, it stays; layouts of older versions
// have it as a tab over the bin.
void MainWindow::showMulticamDock() {
    auto* bin = findChild<QDockWidget*>(QStringLiteral("projectDock"));
    multicamDock_->show();
    const bool overBin = !multicamPlaced_ || tabifiedDockWidgets(bin).contains(multicamDock_);
    if (overBin && !std::exchange(multicamSplit_, true) && !multicamDock_->isFloating() && !bin->isFloating() && bin->isVisibleTo(this)) {
        splitDockWidget(bin, multicamDock_, Qt::Horizontal);
        const int room = bin->width() + multicamDock_->width() + viewerArea_->width();
        resizeDocks({bin, multicamDock_}, {room / 4, room * 3 / 8}, Qt::Horizontal);
    }
    multicamPlaced_ = true;
    multicamDock_->raise();
}

qint64 MainWindow::mediaLengthUs(const QString& path) const {
    const std::optional<TimelineWidget::MediaInfo> info = timelineWidget_->mediaInfo(path);
    return info && info->rate.isValid() ? info->rate.timeOfFrame(info->frameCount).toMicroseconds() : 0;
}

// The first note marker on a clip of the file, on any timeline.
std::optional<qint64> MainWindow::markerOf(const QString& path) const {
    std::optional<qint64> first;
    const auto look = [&first, source = path.toStdString()](const TimelineModel& timeline) {
        for (const TimelineClip& clip : timeline.clips()) {
            if (clip.sourcePath != source || !clip.retime.isNeutral()) {
                continue;
            }
            for (const ClipMarker& marker : clip.markers) {
                if (marker.kind == ClipMarkerKind::Note && marker.ownerNode == 0) {
                    const qint64 at = timeline.frameRate().timeOfFrame(marker.sourceFrame).toMicroseconds();
                    first = std::min(first.value_or(at), at);
                    break; // they are sorted
                }
            }
        }
    };
    look(timelineWidget_->timeline());
    for (int index = 0; index < book_.count(); ++index) {
        if (const auto& record = book_.record(index)) {
            look(record->model);
        }
    }
    return first;
}

void MainWindow::createMulticam(const QStringList& paths) {
    std::vector<MulticamSync::Source> sources;
    for (const QString& path : paths) {
        const MediaFacts facts = mediaFacts_.value(path);
        sources.push_back({path, facts.identity.timecode, facts.rate, facts.channels > 0, markerOf(path), mediaLengthUs(path)});
    }
    MulticamDialog dialog(std::move(sources), tr("Multicam %1").arg(multicams_.all().size() + 1), this);
    if (dialog.exec() != QDialog::Accepted) {
        return;
    }
    const int id = multicams_.add(dialog.group());
    multicamsChanged();
    multicamPanel_->choose(id);
    showMulticamDock();
    if (!dialog.unsure().isEmpty()) {
        QStringList names;
        for (const QString& path : dialog.unsure()) {
            names.append(MediaAddress::displayName(path));
        }
        QMessageBox::information(this, tr("Not Synchronized"),
                                 tr("Nothing in common was found for:\n%1\nThey begin together with the first angle.").arg(names.join(QLatin1Char('\n'))));
    } else if (const QStringList apart = dialog.apart(); !apart.isEmpty()) {
        QStringList names;
        for (const QString& path : apart) {
            names.append(MediaAddress::displayName(path));
        }
        QMessageBox::information(this, tr("Never Together"),
                                 tr("At no time did these run together with another angle:\n%1\nThe clocks of the cameras may differ. Synchronize by sound instead.")
                                     .arg(names.join(QLatin1Char('\n'))));
    }
}

void MainWindow::multicamsChanged() {
    multicamPanel_->setGroups(multicams_);
    refreshMulticam();
    setProjectDirty(true);
}

void MainWindow::refreshMulticam() {
    if (!multicamPanel_ || !multicamPanel_->isVisible()) {
        return; // asked again when it is shown
    }
    const TimelineWidget::MulticamClip at = timelineWidget_->multicamClipAtPlayhead(multicams_);
    const MulticamGroup* group = multicams_.find(at.of.group);
    if (!group) {
        multicamPanel_->show(0, -1, 0, false);
        return;
    }
    multicamPanel_->show(group->id, group->angleOf(QString::fromStdString(at.clip->sourcePath)), at.timeUs, timelineWidget_->isPlaying());
}

void MainWindow::switchAngle(int angle, bool wholeClip) {
    const TimelineWidget::MulticamClip at = timelineWidget_->multicamClipAtPlayhead(multicams_);
    const MulticamGroup* group = multicams_.find(at.of.group);
    if (!group) {
        statusBar()->showMessage(tr("There is no multicam clip at the playhead."), 4000);
    } else if (angle < static_cast<int>(group->angles.size())) {
        timelineWidget_->switchAngle(at, *group, angle, wholeClip);
        refreshMulticam();
    }
}
