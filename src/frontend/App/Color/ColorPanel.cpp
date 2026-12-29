#include "ColorPanel.h"

#include "App/Workspace/ScrollPanel.h"
#include "Controls/CompareControl.h"
#include "Curves/CurvesPage.h"
#include "Looks/LookMenu.h"
#include "Pages/PrimariesPage.h"
#include "Stages/GradeKeyRow.h"
#include "Stages/StageStrip.h"
#include "Window/WindowPage.h"

#include <QAction>
#include <QCheckBox>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTabBar>
#include <QTabWidget>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

ColorPanel::ColorPanel(QWidget* parent, const QString& looksPath) : QWidget(parent) {
    setObjectName(QStringLiteral("colorPanel"));
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(10, 8, 10, 8);
    layout->setSpacing(6);
    layout->addWidget(new ScrollPanel(ScrollPanel::Kind::Row, createHeader(looksPath), this));
    // What is below the header scrolls together where there is little room; a page
    // alone where there is a little more.
    auto* body = new QWidget;
    auto* column = new QVBoxLayout(body);
    column->setContentsMargins(0, 0, 0, 0);
    column->setSpacing(6);
    stages_ = createStages();
    column->addWidget(new ScrollPanel(ScrollPanel::Kind::Row, stages_, body));
    tools_ = new QTabWidget(body);
    tools_->setObjectName(QStringLiteral("gradeTools"));
    tools_->setDocumentMode(true);
    tools_->tabBar()->setDrawBase(false);
    qualifier_ = new QualifierPage;
    lut_ = new LutPage;
    addTool(new PrimariesPage, tr("Primaries"));
    addTool(new CurvesPage, tr("Curves"));
    addTool(new WindowPage, tr("Window"));
    addTool(qualifier_, tr("Qualifier"));
    addTool(lut_, tr("LUT && Match"));
    column->addWidget(tools_, 1);
    keys_ = new GradeKeyRow({[this](const GradeStage& stage) {
                                 ColorGrade grade = grade_;
                                 grade.stages[static_cast<std::size_t>(stage_)] = stage;
                                 report(grade);
                             },
                             [this](std::int64_t frame) {
                                 if (seekHandler_) {
                                     seekHandler_(frame);
                                 }
                             }},
                            body);
    column->addWidget(new ScrollPanel(ScrollPanel::Kind::Row, keys_, body));
    layout->addWidget(new ScrollPanel(ScrollPanel::Kind::Panel, body, this), 1);
    qualifier_->setPickHandler([this](QualifierPage::Pick) { toolChanged(); });
    connect(tools_, &QTabWidget::currentChanged, this, [this] {
        qualifier_->setPick(QualifierPage::Pick::Off);
        showPage();
        toolChanged();
    });
    setEnabledControls(false);
    showGrade();
}

QWidget* ColorPanel::createHeader(const QString& looksPath) {
    auto* row = new QWidget(this);
    auto* header = new QHBoxLayout(row);
    header->setContentsMargins(0, 0, 0, 0);
    auto* icon = new QLabel(row);
    icon->setPixmap(QIcon(QStringLiteral(":/workspace/page-color.svg")).pixmap(18, 18));
    auto* title = new QLabel(tr("Grade"), row);
    title->setObjectName(QStringLiteral("panelTitle"));
    target_ = new ClipTargetSelector(row);
    target_->setObjectName(QStringLiteral("colorScopeSelector"));
    scopeLabel_ = new QLabel(row);
    scopeLabel_->setObjectName(QStringLiteral("colorScope"));
    enabledBox_ = new QCheckBox(tr("Grade"), row);
    enabledBox_->setObjectName(QStringLiteral("colorGradeEnabled"));
    enabledBox_->setToolTip(tr("Off: the values are kept, the grade is skipped"));
    enabledBox_->setChecked(true);
    auto* reset = new QPushButton(QIcon(QStringLiteral(":/workspace/reset.svg")), tr("Reset"), row);
    reset->setObjectName(QStringLiteral("colorGradeReset"));
    reset->setToolTip(tr("Back to one neutral stage"));
    resetButton_ = reset;
    compare_ = new CompareControl(row);
    looks_ = new LookMenu([this] { return grade_; }, [this] { return grade_.at(moment_.sourceFrame); }, [this](const ColorGrade& grade) { report(grade); }, row, looksPath);
    headerActions_ = new QHBoxLayout;
    headerActions_->setSpacing(4);
    header->addWidget(icon);
    header->addWidget(title);
    header->addSpacing(8);
    header->addWidget(target_);
    header->addWidget(scopeLabel_, 1);
    header->addWidget(compare_);
    header->addWidget(looks_);
    header->addLayout(headerActions_);
    header->addWidget(enabledBox_);
    header->addWidget(reset);
    connect(enabledBox_, &QCheckBox::toggled, this, [this](bool enabled) {
        ColorGrade grade = grade_;
        grade.enabled = enabled;
        report(grade);
    });
    connect(reset, &QPushButton::clicked, this, [this] {
        ColorGrade grade;
        grade.enabled = grade_.enabled;
        report(grade);
    });
    return row;
}

QWidget* ColorPanel::createStages() {
    auto* row = new QWidget(this);
    auto* layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(4);
    strip_ = new StageStrip(row);
    strip_->setHandlers({[this](int stage) { selectStage(stage); },
                         [this](const std::vector<GradeStage>& stages, int selected) {
                             ColorGrade grade = grade_;
                             grade.stages = stages;
                             stage_ = selected;
                             report(grade);
                             toolChanged();
                         }});
    layout->addWidget(strip_);
    layout->addStretch(1);
    const auto button = [&](const QString& name, const QString& text, const QString& tip) {
        auto* made = new QToolButton(row);
        made->setObjectName(name);
        made->setText(text);
        made->setToolTip(tip);
        layout->addWidget(made);
        return made;
    };
    QToolButton* serial = button(QStringLiteral("gradeStageSerial"), tr("+ Serial"), tr("A stage behind the chosen one: it gets its result"));
    QToolButton* parallel = button(QStringLiteral("gradeStageParallel"), tr("+ Parallel"),
                                   tr("A stage beside the chosen one: both get the same picture, their changes add up"));
    remove_ = button(QStringLiteral("gradeStageRemove"), tr("Remove"), tr("Removes the chosen stage"));
    key_ = button(QStringLiteral("gradeStageKey"), tr("Show Key"), tr("The viewer shows where the stage works: window and qualifier, white = fully"));
    key_->setCheckable(true);
    adding_ = {serial, parallel};
    connect(serial, &QToolButton::clicked, this, [this] { strip_->add(false); });
    connect(parallel, &QToolButton::clicked, this, [this] { strip_->add(true); });
    connect(remove_, &QToolButton::clicked, this, [this] { strip_->remove(stage_); });
    connect(key_, &QToolButton::toggled, this, [this] { toolChanged(); });
    return row;
}

void ColorPanel::addTool(StagePage* page, const QString& title) {
    page->setChangedHandler([this](const GradeStage& stage) { changeStage(stage); });
    pages_.push_back(page);
    tools_->addTab(new ScrollPanel(ScrollPanel::Kind::Panel, page), title);
}

ColorPanel::Tool ColorPanel::tool() const { return static_cast<Tool>(tools_->currentIndex()); }
void ColorPanel::showTool(Tool tool) { tools_->setCurrentIndex(static_cast<int>(tool)); }
bool ColorPanel::showsKey() const { return hasClip_ && key_->isChecked(); }

void ColorPanel::toolChanged() {
    if (toolHandler_) {
        toolHandler_();
    }
}

void ColorPanel::selectStage(int stage) {
    stage = std::clamp(stage, 0, static_cast<int>(grade_.stages.size()) - 1);
    if (stage != stage_) {
        stage_ = stage;
        showGrade();
        toolChanged();
    }
}

void ColorPanel::changeStage(const GradeStage& stage) {
    ColorGrade grade = grade_;
    grade.stages[static_cast<std::size_t>(stage_)].edit(stage, moment_.sourceFrame);
    report(grade);
}

void ColorPanel::toggleKey() {
    ColorGrade grade = grade_;
    grade.stages[static_cast<std::size_t>(stage_)].toggleKey(GradePart::Correction, moment_.sourceFrame);
    report(grade);
}

bool ColorPanel::addStage(GradeStage stage) {
    if (!hasClip_ || static_cast<int>(grade_.stages.size()) >= ColorGrade::MaximumStages) {
        return false;
    }
    ColorGrade grade = grade_;
    if (grade == ColorGrade()) {
        grade.stages.clear(); // instead of the neutral one
    }
    stage.parallel = false;
    grade.stages.push_back(std::move(stage));
    stage_ = static_cast<int>(grade.stages.size()) - 1;
    report(grade);
    toolChanged();
    return true;
}

void ColorPanel::setGrade(const ColorGrade& grade, const GradeMoment& moment) {
    // Called for every frame while playing: only what has keys follows that.
    const ColorGrade& shown = hasClip_ ? grade : ColorGrade();
    const bool same = shown == grade_ && moment.trackers == moment_.trackers && moment.linear == moment_.linear;
    const bool moved = moment.sourceFrame != moment_.sourceFrame || moment.firstFrame != moment_.firstFrame || moment.frameCount != moment_.frameCount;
    moment_ = moment;
    if (same) {
        if (!moved || !isVisible()) {
            return;
        }
        const GradeStage& stage = grade_.stages[static_cast<std::size_t>(stage_)];
        stage.hasKeys() || tool() == Tool::Window ? showPage() : showKeys();
        return;
    }
    grade_ = shown;
    showGrade();
}

void ColorPanel::showEvent(QShowEvent* event) {
    QWidget::showEvent(event);
    showPage();
}

void ColorPanel::setTargets(const ClipTargets& targets) {
    target_->setTargets(targets);
    hasClip_ = targets.currentClipId >= 0;
    const QString context = hasClip_ ? targets.description : tr("No clip: move the playhead onto a video clip");
    scopeLabel_->setText(context);
    setEnabledControls(hasClip_);
    if (!hasClip_ && grade_ != ColorGrade()) {
        grade_ = ColorGrade(); // shown neutral; the clip's grade is untouched
        showGrade();
    }
}

void ColorPanel::setTargetHandler(TargetHandler handler) { target_->setHandler(std::move(handler)); }

void ColorPanel::setEnabledControls(bool enabled) {
    for (QWidget* widget : std::initializer_list<QWidget*>{stages_, keys_, enabledBox_, resetButton_, looks_}) {
        widget->setEnabled(enabled);
    }
    for (StagePage* page : pages_) {
        page->setEnabled(enabled);
    }
}

void ColorPanel::setCompareHandler(CompareHandler handler) { compare_->setChangedHandler(std::move(handler)); }

void ColorPanel::addHeaderAction(QAction* action) {
    auto* button = new QToolButton(this);
    button->setDefaultAction(action);
    button->setToolButtonStyle(Qt::ToolButtonTextOnly);
    headerActions_->addWidget(button);
}

void ColorPanel::showGrade() {
    const QSignalBlocker blocker(enabledBox_);
    enabledBox_->setChecked(grade_.enabled);
    stage_ = std::clamp(stage_, 0, static_cast<int>(grade_.stages.size()) - 1);
    strip_->setStages(grade_.stages, stage_);
    for (QToolButton* button : adding_) {
        button->setEnabled(static_cast<int>(grade_.stages.size()) < ColorGrade::MaximumStages);
    }
    remove_->setEnabled(grade_.stages.size() > 1);
    showPage();
}

void ColorPanel::showPage() {
    pages_[static_cast<std::size_t>(tools_->currentIndex())]->setStage(shownStage(), moment_);
    showKeys();
}

void ColorPanel::showKeys() {
    constexpr GradePart Parts[] = {GradePart::Correction, GradePart::Curves, GradePart::Window, GradePart::Qualifier, GradePart::Lut}; // by Tool
    keys_->show(grade_.stages[static_cast<std::size_t>(stage_)], Parts[tools_->currentIndex()], moment_.firstFrame, hasClip_ ? moment_.frameCount : 0, moment_.sourceFrame);
}

void ColorPanel::report(const ColorGrade& grade) {
    if (hasClip_) {
        // The handler stores the grade at the clip and sets it back here.
        grade_ = grade;
        if (changedHandler_) {
            changedHandler_(grade);
        }
    }
    showGrade();
}

void ColorPanel::setChangedHandler(ChangedHandler handler) { changedHandler_ = std::move(handler); }
