#include "CompareControl.h"

#include "App/Theme/UiMetrics.h"

#include "FineSlider.h"

#include <QComboBox>
#include <QHBoxLayout>
#include <QSignalBlocker>

#include <utility>

CompareControl::CompareControl(QWidget* parent) : QWidget(parent) {
    auto* layout = new QHBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(6);
    mode_ = new QComboBox(this);
    mode_->setObjectName(QStringLiteral("colorCompare"));
    mode_->setToolTip(tr("Viewer only: the grade, the picture without it, or both split"));
    mode_->addItem(tr("Graded"), static_cast<int>(GradeCompare::Mode::Graded));
    mode_->addItem(tr("Original"), static_cast<int>(GradeCompare::Mode::Original));
    mode_->addItem(tr("Split"), static_cast<int>(GradeCompare::Mode::Split));
    split_ = new FineSlider(this);
    split_->setObjectName(QStringLiteral("colorCompareSplit"));
    split_->setToolTip(tr("Border of the split: graded left, original right"));
    split_->setRange(0.0, 1.0);
    split_->setMinimumWidth(UiMetrics::scaled(font(), 5.5));
    layout->addWidget(mode_);
    layout->addWidget(split_);
    setCompare({});

    connect(mode_, &QComboBox::currentIndexChanged, this, [this](int index) {
        GradeCompare compare = compare_;
        compare.mode = static_cast<GradeCompare::Mode>(mode_->itemData(index).toInt());
        change(compare);
    });
    split_->setChangedHandler([this](double value) {
        GradeCompare compare = compare_;
        compare.split = static_cast<float>(value);
        change(compare);
    });
    split_->setResetHandler([this] {
        GradeCompare compare = compare_;
        compare.split = GradeCompare{}.split;
        change(compare);
    });
}

void CompareControl::setCompare(const GradeCompare& compare) {
    compare_ = compare;
    const QSignalBlocker blocker(mode_);
    mode_->setCurrentIndex(mode_->findData(static_cast<int>(compare.mode)));
    split_->setValue(compare.split);
    split_->setVisible(compare.mode == GradeCompare::Mode::Split);
}

void CompareControl::setChangedHandler(ChangedHandler handler) {
    changedHandler_ = std::move(handler);
}

void CompareControl::change(const GradeCompare& compare) {
    if (compare == compare_) {
        return;
    }
    setCompare(compare);
    if (changedHandler_) {
        changedHandler_(compare_);
    }
}
