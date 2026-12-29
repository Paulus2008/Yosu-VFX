#pragma once

#include "App/Color/Controls/GradeValueRow.h"
#include "backend/Effects/Grading/ColorGrade.h"

#include <QWidget>

#include <functional>
#include <utility>
#include <vector>

class QBoxLayout;

// Where the panel is: what pages need besides the stage.
struct GradeMoment {
    std::int64_t sourceFrame = 0;                   // of the clip, for keys
    std::int64_t firstFrame = 0;                    // the clip in source frames
    std::int64_t frameCount = 0;
    std::vector<std::pair<int, QString>> trackers; // of the clip's graph
    bool linear = true;                             // the working space
};

// A page of the Color panel: one tool of the selected grade stage. It shows what it
// is given and reports a whole new stage for every change by the user, never for
// setStage().
class StagePage : public QWidget {
public:
    using ChangedHandler = std::function<void(const GradeStage&)>;

    void setChangedHandler(ChangedHandler handler) { changed_ = std::move(handler); }
    void setStage(const GradeStage& stage, const GradeMoment& moment);
    const GradeStage& stage() const { return stage_; }

protected:
    using QWidget::QWidget;

    // Everything on the page follows stage() and moment().
    virtual void showStage() = 0;
    const GradeMoment& moment() const { return moment_; }

    template <typename Change>
    void change(Change&& apply) {
        GradeStage next = stage_;
        apply(next);
        if (changed_ && next != stage_) {
            changed_(next);
        }
    }

    // A row for one number of the stage: `read` and `write` are all that ties it.
    GradeValueRow* addRow(QBoxLayout* into, const QString& id, const QString& label, const GradeRange& range,
                          std::function<double(const GradeStage&)> read, std::function<void(GradeStage&, double)> write);
    // The rows added since the last call get their sliders in line.
    void alignRows();
    void showRows();

private:
    struct Row {
        GradeValueRow* widget = nullptr;
        std::function<double(const GradeStage&)> read;
    };

    GradeStage stage_;
    GradeMoment moment_;
    ChangedHandler changed_;
    std::vector<Row> rows_;
    std::size_t aligned_ = 0;
};
