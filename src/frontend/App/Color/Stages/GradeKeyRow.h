#pragma once

#include "backend/Effects/Grading/ColorGrade.h"

#include <QWidget>

#include <functional>

class KeyframeStrip;
class QComboBox;
class QToolButton;

// The keys of the chosen tool of a stage over the length of the clip: set and
// removed at the playhead, stepped through, dragged, and how each runs to the
// next one. Shows what it is given; every change is reported as a new stage.
class GradeKeyRow final : public QWidget {
public:
    struct Handlers {
        std::function<void(const GradeStage&)> changed; // the stage with its keys
        std::function<void(std::int64_t frame)> seek;   // a source frame
    };
    explicit GradeKeyRow(Handlers handlers, QWidget* parent = nullptr);

    // Source frames: the clip and the playhead.
    void show(const GradeStage& stage, GradePart part, std::int64_t first, std::int64_t count, std::int64_t playhead);

private:
    template <typename Change>
    void change(Change&& apply);
    void step(bool forward);

    Handlers handlers_;
    GradeStage stage_;
    GradePart part_ = GradePart::Correction;
    std::int64_t playhead_ = 0;
    std::vector<std::int64_t> frames_;
    KeyframeStrip* strip_ = nullptr;
    QToolButton* previous_ = nullptr;
    QToolButton* key_ = nullptr;
    QToolButton* next_ = nullptr;
    QComboBox* interpolation_ = nullptr;
};
