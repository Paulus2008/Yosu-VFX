#include "CurvesPage.h"

#include "CurveEditor.h"

#include <QButtonGroup>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QPushButton>
#include <QToolButton>
#include <QVBoxLayout>

CurvesPage::CurvesPage(QWidget* parent) : StagePage(parent) {
    auto* layout = new QHBoxLayout(this);
    layout->setContentsMargins(0, 4, 0, 0);
    layout->setSpacing(10);
    auto* side = new QVBoxLayout;
    auto* grid = new QGridLayout;
    grid->setSpacing(4);
    side->addLayout(grid);
    const std::array<std::pair<QString, QString>, GradeCurveKinds> names{{
        {tr("Luma"), tr("Brightness of the picture, the color stays")},
        {tr("Red"), tr("Red channel")},
        {tr("Green"), tr("Green channel")},
        {tr("Blue"), tr("Blue channel")},
        {tr("Hue vs Hue"), tr("Turns the colors of a hue into others")},
        {tr("Hue vs Sat"), tr("Saturation by hue")},
        {tr("Hue vs Lum"), tr("Brightness by hue")},
        {tr("Lum vs Sat"), tr("Saturation by brightness")},
        {tr("Sat vs Sat"), tr("Saturation by saturation")},
    }};
    auto* group = new QButtonGroup(this);
    for (std::size_t i = 0; i < names.size(); ++i) {
        auto* button = new QToolButton(this);
        button->setObjectName(QStringLiteral("gradeCurve_%1").arg(i));
        button->setToolTip(names[i].second);
        button->setText(names[i].first);
        button->setCheckable(true);
        button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        const auto kind = static_cast<GradeCurveKind>(i);
        connect(button, &QToolButton::clicked, this, [this, kind] { choose(kind); });
        group->addButton(button);
        // Tones left, colours right.
        const int row = static_cast<int>(i) - (GradeCurves::isTone(kind) ? 0 : 4);
        grid->addWidget(button, row, GradeCurves::isTone(kind) ? 0 : 1);
        kinds_[i] = button;
    }
    kinds_.front()->setChecked(true);
    reset_ = new QPushButton(tr("Reset Curve"), this);
    reset_->setObjectName(QStringLiteral("gradeCurveReset"));
    connect(reset_, &QPushButton::clicked, this, [this] { change([this](GradeStage& stage) { stage.curves.reset(editor_->kind()); }); });
    side->addStretch(1);
    side->addWidget(reset_);
    layout->addLayout(side);
    editor_ = new CurveEditor(this);
    editor_->setToolTip(tr("Click to add a point, drag to move it, double click or right click to remove it"));
    editor_->setChangedHandler([this](const GradeCurves& curves) { change([&](GradeStage& stage) { stage.curves = curves; }); });
    layout->addWidget(editor_, 1);
}

void CurvesPage::choose(GradeCurveKind kind) {
    editor_->setKind(kind);
    showStage();
}

void CurvesPage::showStage() {
    editor_->setCurves(stage().curves);
    for (std::size_t i = 0; i < kinds_.size(); ++i) {
        QFont font = this->font();
        font.setBold(!stage().curves.isNeutral(static_cast<GradeCurveKind>(i)));
        if (font != kinds_[i]->font()) {
            kinds_[i]->setFont(font);
        }
    }
    reset_->setEnabled(!stage().curves.isNeutral(editor_->kind()));
}
