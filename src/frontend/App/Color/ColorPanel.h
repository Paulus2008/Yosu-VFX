#pragma once

#include "App/Effects/ClipTargetSelector.h"
#include "Pages/LutPage.h"
#include "Pages/QualifierPage.h"
#include "backend/Effects/Grading/ColorGrade.h"
#include "backend/Effects/Grading/GradeCompare.h"

#include <QWidget>

#include <functional>
#include <vector>

class CompareControl;
class GradeKeyRow;
class LookMenu;
class QAction;
class QCheckBox;
class QHBoxLayout;
class QLabel;
class QTabWidget;
class QToolButton;
class StageStrip;

// Color page: the grade of one clip (the topmost at the playhead or the clip
// chosen in the selector), from top to bottom:
//  - header: clip context; viewer comparison (Controls/CompareControl), the
//    Look menu (copy / paste, saved looks: Looks/LookMenu), actions of the
//    window (Scopes), Grade on/off (ColorGrade::enabled) and the global
//    reset (one neutral stage, on/off kept);
//  - the stages of the grade (Stages/StageStrip) and what adds or removes them;
//  - the tools of the chosen stage, a page each: Primaries, Curves, Window,
//    Qualifier, LUT & Match (StagePage);
//  - the keys of that tool over the clip (Stages/GradeKeyRow).
// The grade is the clip's own step on top of its effects, not a node of
// the graph. The panel only mirrors TimelineClip::grade: setGrade() shows
// it, every user change (also paste and looks) reports the whole new grade
// once to the handler (MainWindow::applyScopedGrade), which stores it and
// sets it back. Without a target clip the grade controls are disabled and
// show neutral values. The comparison is a viewer setting, not part of the
// grade: it goes to its own handler.
class ColorPanel final : public QWidget {
public:
    using ChangedHandler = std::function<void(const ColorGrade&)>;
    using CompareHandler = std::function<void(const GradeCompare&)>;
    using TargetHandler = ClipTargetSelector::Handler;
    enum class Tool { Primaries, Curves, Window, Qualifier, Lut };

    // `looksPath`: file of the saved looks (empty = GradeLooks::defaultPath()).
    explicit ColorPanel(QWidget* parent = nullptr, const QString& looksPath = QString());

    void setGrade(const ColorGrade& grade, const GradeMoment& moment = {});
    // Clip selector (top clip at the playhead / an explicit clip).
    void setTargets(const ClipTargets& targets);
    void setTargetHandler(TargetHandler handler);
    void setChangedHandler(ChangedHandler handler);
    void setCompareHandler(CompareHandler handler);
    // Another tool, another stage, the key on or off, the picker: what the viewer
    // shows besides the picture.
    void setToolHandler(std::function<void()> handler) { toolHandler_ = std::move(handler); }
    void setLutHandlers(LutPage::Handlers handlers) { lut_->setHandlers(std::move(handlers)); }
    // A button in the header for an action of the window (e.g. the Scopes dock).
    void addHeaderAction(QAction* action);

    bool hasClip() const { return hasClip_; }
    const ColorGrade& grade() const { return grade_; }
    Tool tool() const;
    void showTool(Tool tool);
    int stage() const { return stage_; }
    void selectStage(int stage);
    // The viewer shows the key of the stage instead of the picture.
    bool showsKey() const;
    QualifierPage* qualifier() const { return qualifier_; }
    LutPage* lut() const { return lut_; }

    // The chosen stage as it is at the playhead.
    GradeStage shownStage() const { return grade_.stages[static_cast<std::size_t>(stage_)].at(moment_.sourceFrame); }
    // As the tools of the panel do it: `stage` is shownStage(), changed. A tool
    // with keys gets one at the playhead.
    void changeStage(const GradeStage& stage);
    // A key of the primaries at the playhead: sets or removes it.
    void toggleKey();
    void setSeekHandler(std::function<void(std::int64_t sourceFrame)> handler) { seekHandler_ = std::move(handler); }
    // Behind all others, chosen. False if there is no room.
    bool addStage(GradeStage stage);

protected:
    void showEvent(QShowEvent* event) override; // hidden it does not follow the playhead

private:
    QWidget* createHeader(const QString& looksPath);
    QWidget* createStages();
    void addTool(StagePage* page, const QString& title);
    void report(const ColorGrade& grade);
    void showGrade();
    void showPage();
    void showKeys();
    void setEnabledControls(bool enabled);
    void toolChanged();

    CompareControl* compare_ = nullptr;
    LookMenu* looks_ = nullptr;
    QHBoxLayout* headerActions_ = nullptr;
    QCheckBox* enabledBox_ = nullptr;
    QWidget* resetButton_ = nullptr;
    QLabel* scopeLabel_ = nullptr;
    ClipTargetSelector* target_ = nullptr;
    StageStrip* strip_ = nullptr;
    QWidget* stages_ = nullptr;
    std::vector<QToolButton*> adding_;
    QToolButton* remove_ = nullptr;
    QToolButton* key_ = nullptr;
    QTabWidget* tools_ = nullptr;
    GradeKeyRow* keys_ = nullptr;
    std::vector<StagePage*> pages_; // in the order of Tool
    QualifierPage* qualifier_ = nullptr;
    LutPage* lut_ = nullptr;
    bool hasClip_ = false;
    int stage_ = 0;
    ColorGrade grade_;
    GradeMoment moment_;
    ChangedHandler changedHandler_;
    std::function<void()> toolHandler_;
    std::function<void(std::int64_t)> seekHandler_;
};
