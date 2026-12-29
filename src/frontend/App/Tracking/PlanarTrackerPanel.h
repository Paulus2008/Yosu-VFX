#pragma once

#include <QWidget>

#include <functional>

class QLabel;
class QProgressBar;
class QPushButton;

// The tools of a selected Planar Tracker, under its parameters on the Effects
// page: follow the surface over the whole clip, take the result away, an
// occluder mask, the keys as a Corner Pin.
class PlanarTrackerPanel final : public QWidget {
public:
    struct Handlers {
        std::function<void()> analyze;
        std::function<void()> cancel;
        std::function<void()> clear;
        std::function<void()> addMask;
        std::function<void()> exportPin;
    };

    explicit PlanarTrackerPanel(QWidget* parent = nullptr);
    void setHandlers(Handlers handlers) { handlers_ = std::move(handlers); }

    void setIdle(bool hasKeys, bool hasMask, const QString& status);
    void setRunning(int done, int total);

private:
    Handlers handlers_;
    QPushButton* analyze_ = nullptr;
    QPushButton* cancel_ = nullptr;
    QPushButton* clear_ = nullptr;
    QPushButton* mask_ = nullptr;
    QPushButton* export_ = nullptr;
    QProgressBar* progress_ = nullptr;
    QLabel* status_ = nullptr;
};
