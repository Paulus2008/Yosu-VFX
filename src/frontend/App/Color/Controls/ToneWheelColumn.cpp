#include "ToneWheelColumn.h"

#include "ColorWheel.h"
#include "ToneBalance.h"

#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

ToneWheelColumn::ToneWheelColumn(const QString& title, const GradeRange& master,
                                 float wheelRange, QWidget* parent)
    : QWidget(parent), master_(master), wheelRange_(wheelRange) {
    const auto neutral = static_cast<float>(master.neutral);
    value_ = {neutral, neutral, neutral};

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(4);

    auto* header = new QHBoxLayout;
    auto* label = new QLabel(title, this);
    label->setObjectName(QStringLiteral("gradeColumnTitle"));
    auto* reset = new QToolButton(this);
    reset->setObjectName(QStringLiteral("gradeColumnReset"));
    reset->setIcon(QIcon(QStringLiteral(":/workspace/reset.svg")));
    reset->setToolTip(tr("Reset %1 (color and master)").arg(title));
    reset->setAutoRaise(true);
    header->addWidget(label, 1);
    header->addWidget(reset);
    layout->addLayout(header);

    wheel_ = new ColorWheel(this);
    layout->addWidget(wheel_, 1);

    masterRow_ = new GradeValueRow(tr("Master"), master, this);
    masterRow_->setObjectName(QStringLiteral("gradeMaster"));
    masterRow_->setCompact(true);
    masterRow_->setToolTip(tr("%1 master (r, g and b together)").arg(title));
    layout->addWidget(masterRow_);

    wheel_->setChangedHandler([this](QPointF balance) { changeBalance(balance); });
    wheel_->setResetHandler([this] { changeBalance({}); });
    masterRow_->setChangedHandler([this](double master) { changeMaster(master); });
    connect(reset, &QToolButton::clicked, this, [this] {
        const auto neutral = static_cast<float>(master_.neutral);
        change({neutral, neutral, neutral});
    });
    setValue(value_);
}

void ToneWheelColumn::setValue(const Value& value) {
    value_ = value;
    const ToneBalance::Split split = ToneBalance::split(value, wheelRange_);
    wheel_->setPosition({split.x, split.y});
    masterRow_->setValue(split.master);
}

void ToneWheelColumn::setChangedHandler(ChangedHandler handler) {
    changedHandler_ = std::move(handler);
}

void ToneWheelColumn::change(const Value& value) {
    Value clamped = value;
    for (float& channel : clamped) {
        channel = std::clamp(channel, static_cast<float>(master_.minimum),
                             static_cast<float>(master_.maximum));
    }
    if (clamped == value_) {
        setValue(value_); // e.g. a reset of what is already neutral
        return;
    }
    setValue(clamped);
    if (changedHandler_) {
        changedHandler_(value_);
    }
}

void ToneWheelColumn::changeMaster(double master) {
    ToneBalance::Split split = ToneBalance::split(value_, wheelRange_);
    split.master = static_cast<float>(master);
    change(ToneBalance::join(split, wheelRange_));
}

void ToneWheelColumn::changeBalance(QPointF balance) {
    ToneBalance::Split split = ToneBalance::split(value_, wheelRange_);
    split.x = static_cast<float>(balance.x());
    split.y = static_cast<float>(balance.y());
    change(ToneBalance::join(split, wheelRange_));
}
