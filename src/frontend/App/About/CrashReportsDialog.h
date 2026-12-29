#pragma once

#include "backend/Concurrency/BackgroundTask.h"
#include "backend/Diagnostics/CrashReporter.h"

#include <QDialog>

class QListWidget;
class QPlainTextEdit;
class QPushButton;

// Help > Crash Reports: what CrashReporter wrote on this computer, to read, to
// pass on by hand or to delete.
class CrashReportsDialog final : public QDialog {
public:
    explicit CrashReportsDialog(const QString& directory, QWidget* parent = nullptr);

    // A report written since this was asked last. Remembered in QSettings.
    static bool hasNew(const QString& directory);

private:
    void load();
    void showReport(int row);

    QString directory_;
    std::vector<CrashReporter::Report> reports_;
    QListWidget* list_ = nullptr;
    QPlainTextEdit* text_ = nullptr;
    QPushButton* delete_ = nullptr;
    BackgroundTask<QString> naming_; // last: its thread ends first
};
