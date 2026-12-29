#pragma once

#include "MulticamGroup.h"
#include "MulticamSync.h"
#include "backend/Concurrency/BackgroundTask.h"

#include <QDialog>
#include <QTimer>

class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;

// Makes a multicam group of the chosen files: its name, how they are laid on
// one time, which of them is heard. OK does the work beside the dialog, which
// closes when it is done.
class MulticamDialog final : public QDialog {
public:
    MulticamDialog(std::vector<MulticamSync::Source> sources, const QString& name, QWidget* parent = nullptr);

    const MulticamGroup& group() const noexcept { return group_; } // after accept
    const QStringList& unsure() const noexcept { return result_.unsure; }
    // At no time together with another angle (MulticamSync::apart).
    QStringList apart() const { return MulticamSync::apart(sources_, result_.offsetsUs); }

private:
    void work();
    void done(const MulticamSync::Result& result);

    std::vector<MulticamSync::Source> sources_;
    MulticamGroup group_;
    MulticamSync::Result result_;
    QLineEdit* name_ = nullptr;
    QComboBox* method_ = nullptr;
    QComboBox* sound_ = nullptr;
    QLabel* state_ = nullptr;
    QPushButton* ok_ = nullptr;
    QTimer progress_;
    std::atomic<int> read_{0};
    BackgroundTask<MulticamSync::Result> task_; // last: its thread ends first
};
