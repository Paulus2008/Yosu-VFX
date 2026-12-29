#pragma once

#include <QWidget>

class EffectsPanel;
class QLabel;

// The Composition tool of the Edit page (Effects > Composition): a free
// window (drag it anywhere, resize it, it remembers its place) holding a
// compositing workspace for the clip at the playhead. It is the Effects
// page's editor itself (EffectsPanel: library, node graph from Media In to
// Media Out, parameters, the keyframe strip of the selected node at the
// bottom), bound to the same clip graph by MainWindow, so the Edit page and
// the Effects page always show one graph and one Media Out. A clip without
// effects opens as an empty workspace (Media In -> Media Out).
class CompositionWindow final : public QWidget {
public:
    explicit CompositionWindow(QWidget* parent = nullptr);

    EffectsPanel* panel() const noexcept { return panel_; }
    // Window title and header: which clip is composed ("" = none).
    void setClipName(const QString& name);
    // Opens (or raises) the window at its last place.
    void open();

protected:
    void closeEvent(QCloseEvent* event) override;
    void moveEvent(QMoveEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;

private:
    void saveGeometryLater();

    EffectsPanel* panel_ = nullptr;
    QLabel* header_ = nullptr;
    bool restored_ = false;
};
