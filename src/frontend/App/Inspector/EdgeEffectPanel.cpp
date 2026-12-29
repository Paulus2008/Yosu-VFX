#include "EdgeEffectPanel.h"

#include "App/Timeline/TimelineEffectRules.h"

#include <QComboBox>
#include <QDoubleSpinBox>
#include <QEvent>
#include <QFormLayout>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <utility>

EdgeEffectPanel::EdgeEffectPanel(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("edgeEffectPanel"));
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    title_ = new QLabel(tr("Effect"), this);
    title_->setObjectName(QStringLiteral("edgeEffectTitle"));
    QFont bold = title_->font();
    bold.setBold(true);
    title_->setFont(bold);
    hint_ = new QLabel(tr("Click a fade or transition on the timeline to edit it."), this);
    hint_->setObjectName(QStringLiteral("edgeEffectHint"));
    hint_->setWordWrap(true);
    controls_ = new QWidget(this);
    auto* form = new QFormLayout(controls_);
    form_ = form;
    form->setContentsMargins(0, 4, 0, 0);
    kind_ = new QComboBox(controls_);
    kind_->setObjectName(QStringLiteral("edgeEffectKind"));
    frames_ = new QSpinBox(controls_);
    frames_->setObjectName(QStringLiteral("edgeEffectFrames"));
    frames_->setSuffix(tr(" frames"));
    frames_->setKeyboardTracking(false);
    seconds_ = new QLabel(controls_);
    seconds_->setObjectName(QStringLiteral("edgeEffectSeconds"));
    remove_ = new QPushButton(tr("Remove"), controls_);
    remove_->setObjectName(QStringLiteral("edgeEffectRemove"));
    form->addRow(tr("Type"), kind_);
    angle_ = addNumber(form, tr("Direction"), "edgeEffectAngle", 360.0, tr("°"));
    angle_->setWrapping(true);
    angle_->setSingleStep(45.0);
    angle_->setToolTip(tr("Movement of the edge or the picture: 0° to the right, 90° down."));
    softness_ = addNumber(form, tr("Softness"), "edgeEffectSoftness", TransitionShape::MaximumSoftness, tr(" px"));
    border_ = addNumber(form, tr("Border"), "edgeEffectBorder", TransitionShape::MaximumBorder, tr(" px"));
    const std::array<QString, 3> channels{tr("Color R"), tr("Color G"), tr("Color B")};
    const std::array<const char*, 3> names{"edgeEffectBorderR", "edgeEffectBorderG", "edgeEffectBorderB"};
    for (std::size_t i = 0; i < colour_.size(); ++i) {
        colour_[i] = addNumber(form, channels[i], names[i], 100.0, QString());
        colour_[i]->setDecimals(3);
        colour_[i]->setSingleStep(0.1);
        colour_[i]->setToolTip(tr("Scene-linear working space; above 1 for HDR."));
    }
    motionBlur_ = addNumber(form, tr("Motion blur"), "edgeEffectMotionBlur", 360.0, tr("° shutter"));
    amount_ = addNumber(form, tr("Amount"), "edgeEffectAmount", 100.0, tr(" %"));
    amount_->setToolTip(tr("Depth of the zoom, turn of the camera, blur of the lens, light or damage"));
    form->addRow(tr("Length"), frames_);
    alignment_ = new QComboBox(controls_);
    alignment_->setObjectName(QStringLiteral("edgeEffectAlignment"));
    alignment_->addItem(tr("Center on Cut"), static_cast<int>(TransitionAlignment::Center));
    alignment_->addItem(tr("Start at Cut"), static_cast<int>(TransitionAlignment::StartAtCut));
    alignment_->addItem(tr("End at Cut"), static_cast<int>(TransitionAlignment::EndAtCut));
    form->insertRow(1, tr("Alignment"), alignment_);
    form->addRow(QString(), seconds_);
    form->addRow(QString(), remove_);
    layout->addWidget(title_);
    layout->addWidget(hint_);
    layout->addWidget(controls_);

    connect(kind_, &QComboBox::currentIndexChanged, this, [this] {
        // Another type starts plain: its own direction, no border.
        showShape(static_cast<TransitionKind>(kind_->currentData().toInt()));
        notifyChanged();
    });
    for (int row = 0; row < form->rowCount(); ++row) {
        QLayoutItem* const label = form->itemAt(row, QFormLayout::LabelRole);
        QLayoutItem* const field = form->itemAt(row, QFormLayout::FieldRole);
        if (label && label->widget() && field && qobject_cast<QAbstractSpinBox*>(field->widget())) {
            label->widget()->installEventFilter(this);
            label->widget()->setToolTip(tr("Double-click to reset"));
        }
    }
    connect(alignment_, &QComboBox::currentIndexChanged, this, [this] { notifyChanged(); });
    connect(frames_, &QSpinBox::valueChanged, this, [this] { notifyChanged(); });
    connect(remove_, &QPushButton::clicked, this, [this] {
        if (handlers_.remove) {
            handlers_.remove();
        }
    });
    setState({});
}

void EdgeEffectPanel::setHandlers(Handlers handlers) {
    handlers_ = std::move(handlers);
}

void EdgeEffectPanel::setState(const State& state) {
    state_ = state;
    title_->setText(state.valid ? tr("Effect: %1").arg(state.name) : tr("Effect"));
    hint_->setVisible(!state.valid);
    controls_->setVisible(state.valid);
    const QSignalBlocker kindBlocker(kind_);
    const QSignalBlocker framesBlocker(frames_);
    // Fades: from / to black, or a transition with what lies below the clip.
    kind_->clear();
    for (const TransitionKind kind : transitionKinds) {
        if (!state.transition && kind == TransitionKind::DipToBlack) {
            kind_->insertItem(0, tr("To Black"), static_cast<int>(kind));
        } else if (state.transition || isFadeKind(kind)) {
            kind_->addItem(TimelineEffect::transitionName(kind), static_cast<int>(kind));
        }
    }
    kind_->setCurrentIndex(std::max(0, kind_->findData(static_cast<int>(state.style.kind))));
    {
        const QSignalBlocker blocker(alignment_);
        alignment_->setCurrentIndex(alignment_->findData(static_cast<int>(state.style.alignment)));
        form_->setRowVisible(alignment_, state.transition);
    }
    showShape(state.style);
    frames_->setRange(1, std::max(1, state.maximumFrames));
    frames_->setValue(std::max(1, state.frames));
    updateSeconds();
}

QDoubleSpinBox* EdgeEffectPanel::addNumber(QFormLayout* form, const QString& label, const char* name,
                                           double maximum, const QString& suffix) {
    auto* box = new QDoubleSpinBox(controls_);
    box->setObjectName(QLatin1String(name));
    box->setRange(0.0, maximum);
    box->setDecimals(1);
    box->setSuffix(suffix);
    box->setKeyboardTracking(false);
    form->addRow(label, box);
    connect(box, &QDoubleSpinBox::valueChanged, this, [this] { notifyChanged(); });
    return box;
}

void EdgeEffectPanel::showShape(const TransitionStyle& style) {
    using Part = TransitionShape::Part;
    const auto has = [&style](Part part) { return TransitionShape::has(style.kind, part); };
    const auto show = [this](QDoubleSpinBox* box, bool visible, double value) {
        const QSignalBlocker blocker(box);
        form_->setRowVisible(box, visible);
        box->setValue(value);
    };
    const TransitionShape& shape = style.shape;
    const double angle = std::fmod(transitionDirection(style.kind) + shape.turn + 720.0, 360.0);
    show(angle_, has(Part::Direction), angle);
    show(softness_, has(Part::Edge), shape.softness);
    show(border_, has(Part::Edge), shape.borderWidth);
    for (std::size_t i = 0; i < colour_.size(); ++i) {
        show(colour_[i], has(Part::Colour), shape.colour[i]);
    }
    show(motionBlur_, has(Part::MotionBlur), shape.motionBlur * 360.0);
    show(amount_, has(Part::Amount), shape.amount * 100.0);
}

TransitionStyle EdgeEffectPanel::style() const {
    TransitionStyle result(static_cast<TransitionKind>(kind_->currentData().toInt()));
    result.alignment = static_cast<TransitionAlignment>(alignment_->currentData().toInt());
    TransitionShape& shape = result.shape;
    // The hidden rows hold the defaults of the type.
    if (form_->isRowVisible(angle_)) {
        shape.turn = static_cast<float>(angle_->value()) - transitionDirection(result.kind);
    }
    shape.softness = static_cast<float>(softness_->value());
    shape.borderWidth = static_cast<float>(border_->value());
    for (std::size_t i = 0; i < colour_.size(); ++i) {
        shape.colour[i] = static_cast<float>(colour_[i]->value());
    }
    shape.motionBlur = static_cast<float>(motionBlur_->value() / 360.0);
    shape.amount = static_cast<float>(amount_->value() / 100.0);
    return result;
}

double EdgeEffectPanel::defaultOf(const QWidget* field) const {
    const TransitionStyle plain(static_cast<TransitionKind>(kind_->currentData().toInt()));
    if (field == frames_) {
        return std::round(state_.framesPerSecond); // as it is dropped: one second
    }
    if (field == angle_) {
        return transitionDirection(plain.kind);
    }
    if (field == motionBlur_) {
        return plain.shape.motionBlur * 360.0;
    }
    if (field == amount_) {
        return plain.shape.amount * 100.0;
    }
    const auto colour = std::find(colour_.begin(), colour_.end(), field);
    return colour != colour_.end() ? plain.shape.colour[static_cast<std::size_t>(colour - colour_.begin())] : 0.0;
}

bool EdgeEffectPanel::eventFilter(QObject* watched, QEvent* event) {
    if (event->type() == QEvent::MouseButtonDblClick) {
        for (int row = 0; row < form_->rowCount(); ++row) {
            QLayoutItem* const label = form_->itemAt(row, QFormLayout::LabelRole);
            if (!label || label->widget() != watched) {
                continue;
            }
            QWidget* const field = form_->itemAt(row, QFormLayout::FieldRole)->widget();
            if (auto* number = qobject_cast<QDoubleSpinBox*>(field)) {
                number->setValue(defaultOf(field));
            } else if (auto* count = qobject_cast<QSpinBox*>(field)) {
                count->setValue(static_cast<int>(defaultOf(field)));
            }
            return true;
        }
    }
    return QWidget::eventFilter(watched, event);
}

void EdgeEffectPanel::updateSeconds() {
    const double fps = state_.framesPerSecond > 0.0 ? state_.framesPerSecond : 24.0;
    seconds_->setText(tr("%1 s · at most %2 frames")
                          .arg(frames_->value() / fps, 0, 'f', 2)
                          .arg(state_.maximumFrames));
}

void EdgeEffectPanel::notifyChanged() {
    updateSeconds();
    if (state_.valid && handlers_.changed) {
        handlers_.changed(style(), frames_->value());
    }
}
