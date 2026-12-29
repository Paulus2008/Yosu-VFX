#pragma once

#include "MediaSearch.h"
#include "backend/Concurrency/BackgroundTask.h"

#include <QDialog>
#include <QTimer>

class QLabel;
class QPushButton;
class QTreeWidget;

// The missing media of a project and where they are now: a folder is searched
// for all of them, or one is located by hand and the others that moved with it
// follow. The search runs beside the window; nothing is changed before OK.
class RelinkDialog final : public QDialog {
public:
    RelinkDialog(std::vector<MissingMedia> missing, const QString& folder, QWidget* parent = nullptr);

    // Old address -> new address, after accept.
    const QHash<QString, QString>& names() const noexcept { return names_; }
    void searchFolder(const QString& folder);
    void locate(int row, const QString& path);

private:
    std::vector<MissingMedia> open() const; // not found yet
    void run(BackgroundTask<MediaSearch::Found>::Work work);
    void take(const MediaSearch::Found& found);
    void showState();

    std::vector<MissingMedia> missing_;
    QHash<QString, QString> names_;
    QString folder_;
    QTreeWidget* list_ = nullptr;
    QLabel* state_ = nullptr;
    QPushButton* searchButton_ = nullptr;
    QPushButton* locateButton_ = nullptr;
    QPushButton* okButton_ = nullptr;
    QTimer progress_;
    std::atomic<int> files_{0};
    BackgroundTask<MediaSearch::Found> search_; // last: its thread ends first
};
