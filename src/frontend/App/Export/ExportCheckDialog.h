#pragma once

#include "ExportCheck.h"

#include <QDialog>

#include <atomic>
#include <memory>
#include <thread>
#include <vector>

class QCheckBox;
class QLabel;
class QListWidget;
class QProgressBar;
class QPushButton;

// Runs ExportCheck on a thread and shows what it found. Without a finding it closes
// itself with Accepted; with an error (media offline) there is no way on.
class ExportCheckDialog final : public QDialog {
public:
    // `request` with its final format; `unbaked`: simulations without a bake.
    ExportCheckDialog(std::shared_ptr<const VideoExportRequest> request, int unbaked, QWidget* parent = nullptr);
    ~ExportCheckDialog() override;

    bool bakesFirst() const; // the user wants the simulations baked before
    // The finding the user double-clicked to go there (then Rejected); -1: none.
    int chosenFrame() const noexcept { return chosenFrame_; }

private:
    void showIssues(std::vector<ExportIssue> issues);

    QLabel* title_ = nullptr;
    QProgressBar* progress_ = nullptr;
    QListWidget* list_ = nullptr;
    QCheckBox* bake_ = nullptr;
    QPushButton* export_ = nullptr;
    int unbaked_ = 0;
    int chosenFrame_ = -1;
    std::atomic<bool> cancelled_{false};
    std::thread thread_;
};
