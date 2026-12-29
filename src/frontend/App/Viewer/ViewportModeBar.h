#pragma once

#include <QString>
#include <QWidget>

#include <array>

class QButtonGroup;
class QComboBox;
class QHBoxLayout;
class QLabel;
class QToolButton;

// The switch at the top of a viewport, two independent choices:
//
//  - View: 2D (the picture at Media Out) or 3D (SceneViewport: the scene in
//    space with grid, axes, free camera and gizmos). 3D is offered only
//    while a scene really arrives at the end of the path
//    (EffectStack::sceneAtOutput). The bar keeps the view the user chose
//    (wantedView()): while the scene is missing (a cable being moved,
//    another clip at the playhead) it shows 2D and says why, and returns to
//    3D by itself as soon as the scene is back.
//  - Render type, in both views: Simplified falls back to primitive shader
//    logic (3D: base colour under a view light, no scene lights, one sample
//    per pixel; 2D: EffectChain::simplified(), i.e. one bilinear tap in
//    Transform and the Render 3D passes shaded the same
//    primitive way). Final is the export's picture and shading. Each view
//    remembers its own type (default: 2D Final, 3D Simplified).
//
//  - Display, in 3D only: Textured, Shaded (materials without their pictures)
//    or Wireframe.
//
// Hints and warnings wrap in a line of their own below the controls.
class ViewportModeBar final : public QWidget {
    Q_OBJECT
public:
    enum class View { View2D = 0, View3D = 1 };
    enum class RenderType { Simplified = 0, Final = 1 };
    enum class Display { Textured = 0, Shaded = 1, Wireframe = 2 };

    explicit ViewportModeBar(QWidget* parent = nullptr);

    // A further control of the viewport at the right end of the row.
    void addControl(QWidget* control);

    // `reason`: shown while 3D is not available.
    void setSceneAvailable(bool available, const QString& reason = {});
    // Something wrong with the shown picture (alpha state); shown instead of
    // the hints of the modes until it is empty again.
    void setWarning(const QString& warning);
    bool sceneAvailable() const noexcept { return available_; }
    // The view shown (2D while no scene arrives) and the one the user chose.
    View view() const noexcept { return view_; }
    View wantedView() const noexcept { return wanted_; }
    void setView(View view);
    // The render type of the view shown.
    RenderType renderType() const noexcept { return types_[static_cast<std::size_t>(view_)]; }
    void setRenderType(RenderType type);
    Display display() const;
    void setDisplay(Display display);

signals:
    // View, render type or display of the shown view changed.
    void modeChanged();

private:
    void apply(View view);
    void updateHint();

    QHBoxLayout* row_ = nullptr;
    QToolButton* view2d_ = nullptr;
    QToolButton* view3d_ = nullptr;
    QButtonGroup* group_ = nullptr;
    QComboBox* type_ = nullptr;
    QComboBox* display_ = nullptr;
    QLabel* hint_ = nullptr;
    bool available_ = false;
    QString reason_;
    QString warning_;
    View view_ = View::View2D;
    View wanted_ = View::View2D;
    std::array<RenderType, 2> types_{RenderType::Final, RenderType::Simplified};
};
