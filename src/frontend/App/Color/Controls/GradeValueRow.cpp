#include "GradeValueRow.h"

#include "App/Theme/UiMetrics.h"

#include "DragSpinBox.h"
#include "FineSlider.h"

#include <QEvent>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QSignalBlocker>
#include <QToolButton>

#include <utility>

GradeValueRow::GradeValueRow(const QString& label, const GradeRange& range, QWidget* parent)
    : QWidget(parent), range_(range) {
    auto* layout = new QHBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(6);

    label_ = new QLabel(label, this);
    label_->setObjectName(QStringLiteral("gradeValueLabel"));
    label_->setToolTip(tr("Double-click to reset"));
    label_->installEventFilter(this);

    slider_ = new FineSlider(this);
    slider_->setRange(range.minimum, range.maximum);
    slider_->setMinimumWidth(UiMetrics::scaled(font(), 3.75));
    slider_->setToolTip(tr("Drag to change, Shift for fine steps, double-click to reset"));

    box_ = new DragSpinBox(this);
    box_->setRange(range.minimum, range.maximum);
    box_->setDecimals(range.decimals);
    box_->setSingleStep((range.maximum - range.minimum) / 200.0);
    if (!range.unit.isEmpty()) {
        box_->setSuffix(QLatin1Char(' ') + range.unit);
    }

    reset_ = new QToolButton(this);
    reset_->setObjectName(QStringLiteral("gradeValueReset"));
    reset_->setIcon(QIcon(QStringLiteral(":/workspace/reset.svg")));
    reset_->setToolTip(tr("Reset to neutral"));
    reset_->setAutoRaise(true);

    layout->addWidget(label_);
    layout->addWidget(slider_, 1);
    layout->addWidget(box_);
    layout->addWidget(reset_);

    slider_->setChangedHandler([this](double v) { userChange(v); });
    slider_->setResetHandler([this] { userChange(range_.neutral); });
    connect(box_, &QDoubleSpinBox::valueChanged, this, [this](double v) { userChange(v); });
    connect(reset_, &QToolButton::clicked, this, [this] { userChange(range_.neutral); });
    setValue(range.neutral);
}

void GradeValueRow::setValue(double value) {
    const QSignalBlocker blocker(box_);
    box_->setValue(value);
    value_ = box_->value(); // clamped and rounded to the shown decimals
    slider_->setValue(value_);
}

void GradeValueRow::setChangedHandler(ChangedHandler handler) {
    changedHandler_ = std::move(handler);
}

void GradeValueRow::setLabelWidth(int width) {
    label_->setMinimumWidth(width);
}

void GradeValueRow::setCompact(bool compact) {
    label_->setVisible(!compact);
    reset_->setVisible(!compact);
    slider_->setMinimumWidth(UiMetrics::scaled(font(), compact ? 2.25 : 3.75));
}

int GradeValueRow::labelWidthHint() const {
    return label_->sizeHint().width();
}

void GradeValueRow::userChange(double value) {
    const double before = value_;
    setValue(value); // both controls follow, without signals
    if (value_ != before && changedHandler_) {
        changedHandler_(value_);
    }
}

bool GradeValueRow::eventFilter(QObject* watched, QEvent* event) {
    if (watched == label_ && event->type() == QEvent::MouseButtonDblClick && isEnabled()) {
        userChange(range_.neutral);
        return true;
    }
    return QWidget::eventFilter(watched, event);
}
