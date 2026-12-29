#include "MainWindow.h"

#include "Conform/ConformDialog.h"
#include "Conform/TimelineExchange.h"
#include "Project/TimelineTabs.h"
#include "backend/Conform/ExchangeFormat.h"
#include "backend/Conform/OriginalProbe.h"
#include "backend/ImageIO/ImageSequence.h"

#include <QCoreApplication>
#include <QFileDialog>
#include <QFileInfo>
#include <QMenu>
#include <QMessageBox>
#include <QStatusBar>

// Timelines to and from other programs.

namespace {

QString exchangeFilter(bool all) {
    QStringList filters;
    QStringList patterns;
    for (const ExchangeFormat::Description& each : ExchangeFormat::all()) {
        const QString filter = QCoreApplication::translate("Conform", each.filter);
        filters.append(filter);
        patterns.append(filter.section(QLatin1Char('('), -1).section(QLatin1Char(')'), 0, 0));
    }
    if (all) {
        filters.prepend(MainWindow::tr("All timelines (%1)").arg(patterns.join(QLatin1Char(' '))));
    }
    return filters.join(QStringLiteral(";;"));
}

} // namespace

void MainWindow::addExchangeActions(QMenu* menu) {
    const auto add = [this, menu](const char* name, const QString& text, auto handler) {
        menu->addAction(text, this, handler)->setObjectName(QLatin1String(name));
    };
    const auto ask = [this](const QString& title, bool always) {
        if (const QString path = QFileDialog::getOpenFileName(this, title, QFileInfo(projectPath_).path(), exchangeFilter(true)); !path.isEmpty()) {
            importTimeline(path, always);
        }
    };
    add("importTimelineAction", tr("Import Timeline..."), [this, ask] { ask(tr("Import Timeline"), false); });
    add("conformTimelineAction", tr("Conform Timeline..."), [this, ask] { ask(tr("Conform Timeline"), true); });
    add("exportTimelineAction", tr("Export Timeline..."), [this] {
        const QString name = QFileInfo(projectPath_).dir().filePath(book_.name(book_.open()) + QStringLiteral(".otio"));
        QString chosen;
        QString path = QFileDialog::getSaveFileName(this, tr("Export Timeline"), name, exchangeFilter(false), &chosen);
        if (path.isEmpty()) {
            return;
        }
        if (!ExchangeFormat::kindOf(path)) { // no ending: that of the filter
            for (const ExchangeFormat::Description& each : ExchangeFormat::all()) {
                path += chosen == QCoreApplication::translate("Conform", each.filter) ? QLatin1Char('.') + QLatin1String(each.ending) : QString();
            }
        }
        exportTimeline(path);
    });
}

void MainWindow::importTimeline(const QString& path, bool always) {
    ConformDialog dialog({path, assetPaths_, timelineSettings_, always}, this);
    if (dialog.exec() != QDialog::Accepted) {
        return;
    }
    const ExchangeTimeline& timeline = dialog.timeline();
    std::vector<MediaMatcher::Original> chosen = dialog.chosen();
    // New files join the Media Bin, some under a name of their own (sequences).
    QHash<QString, QString> names;
    int offline = 0;
    for (std::size_t index = 0; index < chosen.size(); ++index) {
        MediaMatcher::Original& original = chosen[index];
        const ExchangeClip& clip = timeline.clips[index];
        if (original.path.isEmpty()) {
            ++offline;
            // Listed as missing: Find Missing Media knows what to look for.
            if (!clip.file.isEmpty() && !ImageSequence::isOnDisk(clip.file) && addMediaBinItem(clip.file, mediaTypeForPath(clip.file))) {
                mediaFacts_[clip.file].identity.reel = clip.reel;
                markMissing(static_cast<int>(assetPaths_.size()) - 1, true);
            }
            continue;
        }
        if (!names.contains(original.path)) {
            const QString known = assetPaths_.contains(original.path) ? original.path : importMediaPaths({original.path});
            names.insert(original.path, known.isEmpty() ? original.path : known);
        }
        original.path = names.value(original.path);
    }
    auto record = std::make_shared<TimelineRecord>(TimelineExchange::toRecord(timeline, chosen, timelineSettings_));
    addTimeline(book_.open(), timeline.name.isEmpty() ? QFileInfo(path).completeBaseName() : timeline.name, std::move(record));
    statusBar()->showMessage(offline > 0 ? tr("%1 clips imported, %2 of them offline.").arg(chosen.size()).arg(offline) : tr("%1 clips imported.").arg(chosen.size()), 8000);
}

void MainWindow::exportTimeline(const QString& path) {
    if (exchange_.isRunning()) {
        return;
    }
    statusBar()->showMessage(tr("Writing %1 ...").arg(QFileInfo(path).fileName()));
    // The record is never changed once made; the files are read by the worker.
    exchange_.start(
        [record = currentRecord(), name = book_.name(book_.open()), path](const std::atomic<bool>&) {
            TimelineExchange::Originals media;
            for (const TimelineClip& clip : record->model.clips()) {
                const QString file = QString::fromStdString(clip.sourcePath);
                if (!media.contains(file)) {
                    media.insert(file, OriginalProbe::read(file).value_or(MediaMatcher::Original()));
                }
            }
            ExchangeTimeline timeline = TimelineExchange::fromRecord(*record, name, media, ExchangeFormat::kindOf(path) == ExchangeFormat::Kind::Otio);
            Exchanged result;
            ExchangeFormat::write(timeline, path, &result.error, &result.files);
            result.notes = timeline.notes;
            return result;
        },
        this, [this](const Exchanged& result) {
            if (!result.error.isEmpty()) {
                statusBar()->clearMessage();
                QMessageBox::warning(this, tr("Could not export the timeline"), result.error);
                return;
            }
            statusBar()->showMessage(tr("Timeline exported: %1").arg(QFileInfo(result.files.value(0)).fileName()), 8000);
            if (!result.notes.isEmpty() || result.files.size() > 1) {
                QStringList files;
                for (const QString& each : result.files) {
                    files.append(QFileInfo(each).fileName());
                }
                QMessageBox::information(this, tr("Timeline exported"), files.join(QLatin1Char('\n')) + QStringLiteral("\n\n") + result.notes.join(QLatin1Char('\n')));
            }
        });
}
