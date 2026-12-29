#pragma once

#include <QWidget>

#include <functional>

class QCheckBox;
class QLabel;
class QProgressBar;
class QPushButton;

// The analysis tools of a selected Camera Tracker (2D) node, under its
// parameters on the Effects page: Analyze (the whole clip; frames whose
// inputs did not change come from the cache, so a second run, or one after
// a cancel, only measures what is missing), Cancel, Apply Keys (the
// smoothing / keyframe / marker options again on the cached analysis, no new
// measuring), Clear, progress and the result (vectors, confidence, markers).
// "Show vectors" toggles the measured vectors in the viewer.
class TrackerPanel final : public QWidget {
public:
    struct Handlers {
        std::function<void()> analyze;
        std::function<void()> cancel;
        std::function<void()> reapply;
        std::function<void()> clear;
        std::function<void(bool)> showVectors;
    };

    explicit TrackerPanel(QWidget* parent = nullptr);
    void setHandlers(Handlers handlers);

    // Idle: Analyze enabled; `hasAnalysis` enables Apply Keys / Clear.
    void setIdle(bool hasAnalysis, const QString& status);
    // Running: done / total pairs (computed + reused so far).
    void setRunning(int done, int total, int computed, int reused);
    bool showVectors() const;

private:
    Handlers handlers_;
    QPushButton* analyze_ = nullptr;
    QPushButton* cancel_ = nullptr;
    QPushButton* reapply_ = nullptr;
    QPushButton* clear_ = nullptr;
    QProgressBar* progress_ = nullptr;
    QLabel* status_ = nullptr;
    QCheckBox* vectors_ = nullptr;
};
