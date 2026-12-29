#pragma once

#include "CameraTrackOverlay.h"

#include <QWidget>

#include <cstdint>
#include <functional>
#include <vector>

class QCheckBox;
class QLabel;
class QProgressBar;
class QPushButton;

// The analysis tools of a selected Camera or Object Tracker (3D) node, under its
// parameters on the Effects page:
//   - Analyze (background: features, solve, alignment; only the stages
//     whose inputs changed run, a cancelled run resumes), Cancel, Clear;
//   - Bake to Keyframes into the Camera 3D nodes on the tracker, Undo Bake;
//   - progress (tracking, then solving) and the result (solved frames,
//     segments, reprojection error, solved lens, notes);
//   - viewer overlay switches (features, trails, errors, ground/origin);
//   - the feature picked in the viewer and the alignment roles it can take
//     (origin, X axis, ground A/B/C, scale A/B).
class CameraTrackerPanel final : public QWidget {
public:
    // The alignment roles of a picked feature (CameraTrackerValues index).
    struct Handlers {
        std::function<void()> analyze;
        std::function<void()> cancel;
        std::function<void()> clear;
        std::function<void()> bake;
        std::function<void()> undoBake;
        std::function<void(const CameraTrackOverlay::Options&)> options;
        std::function<void(int valueIndex)> assignPoint;
    };

    explicit CameraTrackerPanel(QWidget* parent = nullptr);
    void setHandlers(Handlers handlers);

    void setIdle(bool hasAnalysis, bool canBake, bool canUndoBake, const QString& status);
    void setRunning(bool solving, int done, int total, int computed, int reused);
    void setPickedPoint(std::int32_t id);
    // The ground belongs to the Camera Tracker alone.
    void setGroundPoints(bool shown);
    CameraTrackOverlay::Options options() const;

private:
    void emitOptions();

    Handlers handlers_;
    QPushButton* analyze_ = nullptr;
    QPushButton* cancel_ = nullptr;
    QPushButton* clear_ = nullptr;
    QPushButton* bake_ = nullptr;
    QPushButton* undoBake_ = nullptr;
    QProgressBar* progress_ = nullptr;
    QLabel* status_ = nullptr;
    QLabel* picked_ = nullptr;
    QWidget* roles_ = nullptr;
    std::vector<QPushButton*> groundPoints_;
    QCheckBox* features_ = nullptr;
    QCheckBox* trails_ = nullptr;
    QCheckBox* errors_ = nullptr;
    QCheckBox* reference_ = nullptr;
};
