#include "ViewportModeBar.h"

#include "App/Workspace/ScrollPanel.h"

#include <QButtonGroup>
#include <QComboBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QSignalBlocker>
#include <QToolButton>
#include <QVBoxLayout>

ViewportModeBar::ViewportModeBar(QWidget* parent)
    : QWidget(parent) {
    setObjectName(QStringLiteral("viewportModeBar"));
    auto* controls = new QWidget(this);
    row_ = new QHBoxLayout(controls);
    row_->setContentsMargins(0, 0, 0, 0);
    row_->setSpacing(4);
    const auto button = [this](const QString& text, const char* name) {
        auto* b = new QToolButton(this);
        b->setText(text);
        b->setObjectName(QLatin1String(name));
        b->setCheckable(true);
        b->setAutoRaise(false);
        return b;
    };
    view2d_ = button(tr("2D"), "viewportMode2D");
    view3d_ = button(tr("3D"), "viewportMode3D");
    view2d_->setToolTip(tr("The picture at Media Out."));
    group_ = new QButtonGroup(this);
    group_->setExclusive(true);
    group_->addButton(view2d_);
    group_->addButton(view3d_);
    view2d_->setChecked(true);
    type_ = new QComboBox(this);
    type_->setObjectName(QStringLiteral("viewportRenderType"));
    type_->addItem(tr("Simplified"));
    type_->addItem(tr("Final Render"));
    type_->setToolTip(tr("Simplified: primitive shading (no scene lights, no antialiasing, simple "
                         "sampling), cheap to update.\nFinal Render: the shading and sampling of the export."));
    display_ = new QComboBox(this);
    display_->setObjectName(QStringLiteral("viewportDisplay"));
    display_->addItem(tr("Textured"));
    display_->addItem(tr("Shaded"));
    display_->addItem(tr("Wireframe"));
    display_->setToolTip(tr("What the 3D view shows of the surfaces: with their pictures, without them, or their edges."));
    display_->hide();
    hint_ = new QLabel(this);
    hint_->setObjectName(QStringLiteral("viewportModeHint"));
    hint_->setStyleSheet(QStringLiteral("color: #e0b060;"));
    hint_->setWordWrap(true);
    hint_->hide();
    row_->addWidget(view2d_);
    row_->addWidget(view3d_);
    row_->addWidget(type_);
    row_->addWidget(display_);
    row_->addStretch(1);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(2);
    // A narrow viewport scrolls its controls; they never hold the splitter
    // beside it.
    layout->addWidget(new ScrollPanel(ScrollPanel::Kind::Row, controls, this));
    layout->addWidget(hint_);

    connect(view2d_, &QToolButton::clicked, this, [this] { setView(View::View2D); });
    connect(view3d_, &QToolButton::clicked, this, [this] { setView(View::View3D); });
    connect(type_, &QComboBox::currentIndexChanged, this, [this](int index) {
        setRenderType(index == 1 ? RenderType::Final : RenderType::Simplified);
    });
    connect(display_, &QComboBox::currentIndexChanged, this, &ViewportModeBar::modeChanged);
    setSceneAvailable(false);
}

void ViewportModeBar::addControl(QWidget* control) {
    row_->addWidget(control);
}

void ViewportModeBar::setSceneAvailable(bool available, const QString& reason) {
    available_ = available;
    reason_ = reason;
    view3d_->setEnabled(available);
    view3d_->setToolTip(available ? tr("The scene that arrives at Media Out, in space.")
                                  : (reason.isEmpty() ? tr("No 3D scene reaches Media Out.") : reason));
    // Without a scene 2D is shown; the chosen view comes back with it.
    apply(available ? wanted_ : View::View2D);
}

void ViewportModeBar::setView(View view) {
    wanted_ = view;
    apply(view);
}

void ViewportModeBar::setRenderType(RenderType type) {
    RenderType& current = types_[static_cast<std::size_t>(view_)];
    if (current == type) {
        return;
    }
    current = type;
    apply(view_);
    emit modeChanged();
}

ViewportModeBar::Display ViewportModeBar::display() const {
    return static_cast<Display>(display_->currentIndex());
}

void ViewportModeBar::setDisplay(Display display) {
    display_->setCurrentIndex(static_cast<int>(display));
}

void ViewportModeBar::apply(View view) {
    if (view == View::View3D && !available_) {
        view = View::View2D;
    }
    const bool changed = view != view_;
    view_ = view;
    const RenderType type = renderType();
    {
        const QSignalBlocker blocker(type_);
        type_->setCurrentIndex(type == RenderType::Final ? 1 : 0);
    }
    (view == View::View2D ? view2d_ : view3d_)->setChecked(true);
    display_->setVisible(view == View::View3D);
    updateHint();
    if (changed) {
        emit modeChanged();
    }
}

void ViewportModeBar::setWarning(const QString& warning) {
    if (warning_ != warning) {
        warning_ = warning;
        updateHint();
    }
}

void ViewportModeBar::updateHint() {
    if (!warning_.isEmpty()) {
        hint_->setText(warning_);
    } else if (!available_ && wanted_ == View::View3D) {
        // 3D was chosen: say why it is paused (it comes back by itself).
        hint_->setText(tr("3D paused: %1").arg(reason_.isEmpty() ? tr("no 3D scene reaches Media Out.") : reason_));
    } else if (view_ == View::View3D && renderType() == RenderType::Final) {
        hint_->setText(tr("Only for light tasks, otherwise performance problems are likely."));
    } else if (renderType() == RenderType::Simplified) {
        hint_->setText(tr("Simplified: primitive shading, not the export picture."));
    } else {
        hint_->clear();
    }
    hint_->setVisible(!hint_->text().isEmpty());
}
