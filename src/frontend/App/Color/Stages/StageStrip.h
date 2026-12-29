#pragma once

#include "backend/Effects/Grading/ColorGrade.h"

#include <QWidget>

#include <functional>

// The stages of a grade as a small node graph: left to right in the order of the
// picture, parallel ones below each other. A click chooses one, a double click
// renames it, the dot of a stage switches it, the context menu has the rest.
class StageStrip final : public QWidget {
public:
    struct Handlers {
        std::function<void(int stage)> selected;
        // Another list of stages, and the one to show.
        std::function<void(const std::vector<GradeStage>& stages, int selected)> changed;
    };

    explicit StageStrip(QWidget* parent = nullptr);

    void setHandlers(Handlers handlers) { handlers_ = std::move(handlers); }
    void setStages(const std::vector<GradeStage>& stages, int selected);

    // What the buttons and the menu do; `stage`s that are not there are ignored.
    void add(bool parallel);
    void remove(int stage);
    void rename(int stage, const QString& name);
    void toggle(int stage);
    QRect boxOf(int stage) const;
    static QString nameOf(const GradeStage& stage, int index);

    QSize sizeHint() const override;
    QSize minimumSizeHint() const override { return sizeHint(); }

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void contextMenuEvent(QContextMenuEvent* event) override;
    void changeEvent(QEvent* event) override;
    bool event(QEvent* event) override; // tool tips

private:
    struct Cell {
        int column = 0;
        int row = 0;
        int rows = 1; // of its column
    };
    void arrange();
    int stageAt(const QPoint& position) const;
    QRect dotOf(int stage) const;
    bool has(int stage) const { return stage >= 0 && stage < static_cast<int>(stages_.size()); }
    void report(std::vector<GradeStage> stages, int selected);
    void askName(int stage);

    std::vector<GradeStage> stages_;
    std::vector<Cell> cells_;
    int columns_ = 0;
    int rows_ = 1;
    int selected_ = 0;
    Handlers handlers_;
};
