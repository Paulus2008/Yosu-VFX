#include "StrokeProperties.h"

#include "App/Theme/UiMetrics.h"
#include "backend/Effects/Catalog/Library/EffectLibrary.h"

#include <QColorDialog>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QVBoxLayout>
#include <QScopedValueRollback>
#include <QSpinBox>
#include <QToolButton>

#include <algorithm>
#include <cmath>

StrokeProperties::StrokeProperties(QWidget* parent) : QWidget(parent), form_(new QFormLayout(this)) {
    setObjectName(QStringLiteral("strokeProperties"));
    form_->setContentsMargins(0, 0, 0, 0);
    form_->setRowWrapPolicy(QFormLayout::WrapLongRows);
    form_->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    const QString percent = QStringLiteral(" %");
    tool_ = choice("strokeTool", {tr("Paint"), tr("Erase"), tr("Clone"), tr("Reveal")}, tr("What the stroke does; it can be changed later"));
    size_ = real("strokeSize", 0.05, 200.0, 0.5, percent, tr("Diameter, of the picture's height"));
    hardness_ = real("strokeHardness", 0.0, 100.0, 5.0, percent, tr("100 %: a sharp edge, 0 %: soft from the middle on"));
    opacity_ = real("strokeOpacity", 0.0, 100.0, 5.0, percent, tr("Of the whole stroke, also where it crosses itself"));
    blend_ = choice("strokeBlend", EffectLibrary::mergeModeNames(), tr("How the stroke goes onto what is below"));

    colourRow_ = new QWidget(this);
    auto* channels = new QVBoxLayout(colourRow_);
    channels->setContentsMargins(0, 0, 0, 0);
    swatch_ = new QToolButton(colourRow_);
    swatch_->setObjectName(QStringLiteral("strokeSwatch"));
    swatch_->setToolTip(tr("Choose the color; the numbers go beyond 1 (HDR)"));
    channels->addWidget(swatch_);
    constexpr std::array<const char*, 3> Names{"strokeRed", "strokeGreen", "strokeBlue"};
    for (std::size_t c = 0; c < 3; ++c) {
        colour_[c] = real(Names[c], -1000.0, 1000.0, 0.05, {}, tr("Linear value in the working space"));
        colour_[c]->setPrefix(QStringList{tr("R "), tr("G "), tr("B ")}[static_cast<qsizetype>(c)]);
        channels->addWidget(colour_[c]);
    }
    range_ = choice("strokeRange", {tr("All Frames"), tr("Single Frame"), tr("Custom Range")}, tr("On which frames the stroke is seen"));
    first_ = whole("strokeFirst", tr("First source frame"));
    last_ = whole("strokeLast", tr("Last source frame"));
    source_ = choice("strokeSource", {tr("Painting so far"), tr("Input"), tr("Bg2")}, tr("Which picture it takes from"));
    frameOffset_ = whole("strokeFrameOffset", tr("Frames later (or earlier, negative) in that picture"));
    offsetX_ = real("strokeOffsetX", -300.0, 300.0, 0.1, percent, tr("From the stroke to its source, of the picture's width"));
    offsetY_ = real("strokeOffsetY", -300.0, 300.0, 0.1, percent, tr("From the stroke to its source, of the picture's height"));
    rotation_ = real("strokeRotation", -360.0, 360.0, 1.0, QStringLiteral("°"), tr("Turns what is cloned about the start of the stroke"));
    scale_ = real("strokeScale", 1.0, 1000.0, 5.0, percent, tr("Size of what is cloned"));

    form_->addRow(tr("Tool"), tool_);
    form_->addRow(tr("Size"), size_);
    form_->addRow(tr("Hardness"), hardness_);
    form_->addRow(tr("Opacity"), opacity_);
    form_->addRow(tr("Color"), colourRow_);
    form_->addRow(tr("Blend"), blend_);
    form_->addRow(tr("Frames"), range_);
    form_->addRow(tr("First"), first_);
    form_->addRow(tr("Last"), last_);
    form_->addRow(tr("Source"), source_);
    form_->addRow(tr("Time offset"), frameOffset_);
    form_->addRow(tr("Offset X"), offsetX_);
    form_->addRow(tr("Offset Y"), offsetY_);
    form_->addRow(tr("Rotation"), rotation_);
    form_->addRow(tr("Scale"), scale_);
    connect(swatch_, &QToolButton::clicked, this, [this] {
        // Shown with the display's gamma, kept linear.
        const auto shown = [this](std::size_t c) { return std::clamp(std::pow(std::max(stroke_.colour[c], 0.0F), 1.0F / 2.2F), 0.0F, 1.0F); };
        const QColor picked = QColorDialog::getColor(QColor::fromRgbF(shown(0), shown(1), shown(2)), this);
        if (picked.isValid()) {
            stroke_.colour = {std::pow(picked.redF(), 2.2F), std::pow(picked.greenF(), 2.2F), std::pow(picked.blueF(), 2.2F)};
            refresh();
            if (handler_) {
                handler_(stroke_);
            }
        }
    });
    refresh();
}

QDoubleSpinBox* StrokeProperties::real(const char* name, double minimum, double maximum, double step, const QString& suffix, const QString& tip) {
    auto* box = new QDoubleSpinBox(this);
    box->setObjectName(QLatin1String(name));
    box->setRange(minimum, maximum);
    box->setDecimals(suffix.isEmpty() ? 3 : 2);
    box->setSingleStep(step);
    box->setSuffix(suffix);
    box->setToolTip(tip);
    box->setMinimumWidth(UiMetrics::scaled(font(), 3.0));
    connect(box, &QDoubleSpinBox::valueChanged, this, [this] { changed(); });
    return box;
}

QSpinBox* StrokeProperties::whole(const char* name, const QString& tip) {
    auto* box = new QSpinBox(this);
    box->setObjectName(QLatin1String(name));
    box->setRange(-1000000, 100000000);
    box->setToolTip(tip);
    connect(box, &QSpinBox::valueChanged, this, [this] { changed(); });
    return box;
}

QComboBox* StrokeProperties::choice(const char* name, const QStringList& entries, const QString& tip) {
    auto* box = new QComboBox(this);
    box->setObjectName(QLatin1String(name));
    box->addItems(entries);
    box->setToolTip(tip);
    connect(box, &QComboBox::currentIndexChanged, this, [this] { changed(); });
    return box;
}

void StrokeProperties::setStroke(const RotoStroke& stroke) {
    stroke_ = stroke;
    refresh();
}

void StrokeProperties::refresh() {
    const QScopedValueRollback<bool> quiet(refreshing_, true);
    const auto percent = [](float value) { return static_cast<double>(value) * 100.0; };
    tool_->setCurrentIndex(static_cast<int>(stroke_.tool));
    size_->setValue(percent(stroke_.size));
    hardness_->setValue(percent(stroke_.hardness));
    opacity_->setValue(percent(stroke_.opacity));
    for (std::size_t c = 0; c < 3; ++c) {
        colour_[c]->setValue(static_cast<double>(stroke_.colour[c]));
    }
    const auto shown = [this](std::size_t c) {
        return static_cast<int>(std::clamp(std::pow(std::max(stroke_.colour[c], 0.0F), 1.0F / 2.2F), 0.0F, 1.0F) * 255.0F);
    };
    swatch_->setStyleSheet(QStringLiteral("background-color: rgb(%1, %2, %3);").arg(shown(0)).arg(shown(1)).arg(shown(2)));
    blend_->setCurrentIndex(stroke_.blend);
    range_->setCurrentIndex(static_cast<int>(stroke_.range));
    first_->setValue(static_cast<int>(stroke_.first));
    last_->setValue(static_cast<int>(stroke_.last));
    source_->setCurrentIndex(static_cast<int>(stroke_.source));
    frameOffset_->setValue(stroke_.frameOffset);
    offsetX_->setValue(percent(stroke_.offsetX));
    offsetY_->setValue(percent(stroke_.offsetY));
    rotation_->setValue(static_cast<double>(stroke_.rotation));
    scale_->setValue(percent(stroke_.scale));
    // Only what the tool uses.
    const bool paints = stroke_.tool == RotoStroke::Tool::Paint;
    const bool copies = stroke_.tool == RotoStroke::Tool::Clone || stroke_.tool == RotoStroke::Tool::Reveal;
    const bool clones = stroke_.tool == RotoStroke::Tool::Clone;
    form_->setRowVisible(colourRow_, paints);
    form_->setRowVisible(first_, stroke_.range != RotoStroke::Range::All);
    form_->setRowVisible(last_, stroke_.range == RotoStroke::Range::Custom);
    form_->setRowVisible(source_, copies);
    form_->setRowVisible(frameOffset_, copies && stroke_.effectiveSource() != RotoStroke::Source::Painting);
    for (QWidget* field : std::initializer_list<QWidget*>{offsetX_, offsetY_, rotation_, scale_}) {
        form_->setRowVisible(field, clones);
    }
}

void StrokeProperties::changed() {
    if (refreshing_) {
        return;
    }
    // Only the field that changed: the boxes round what they show.
    const auto take = [](const QDoubleSpinBox* box, float* value, double unit) {
        const double shown = QString::number(static_cast<double>(*value) * unit, 'f', box->decimals()).toDouble();
        if (std::abs(box->value() - shown) > 1e-9) {
            *value = static_cast<float>(box->value() / unit);
        }
    };
    stroke_.tool = static_cast<RotoStroke::Tool>(tool_->currentIndex());
    take(size_, &stroke_.size, 100.0);
    take(hardness_, &stroke_.hardness, 100.0);
    take(opacity_, &stroke_.opacity, 100.0);
    for (std::size_t c = 0; c < 3; ++c) {
        take(colour_[c], &stroke_.colour[c], 1.0);
    }
    stroke_.blend = blend_->currentIndex();
    stroke_.range = static_cast<RotoStroke::Range>(range_->currentIndex());
    stroke_.first = first_->value();
    stroke_.last = last_->value();
    stroke_.source = static_cast<RotoStroke::Source>(source_->currentIndex());
    stroke_.frameOffset = frameOffset_->value();
    take(offsetX_, &stroke_.offsetX, 100.0);
    take(offsetY_, &stroke_.offsetY, 100.0);
    take(rotation_, &stroke_.rotation, 1.0);
    take(scale_, &stroke_.scale, 100.0);
    refresh();
    if (handler_) {
        handler_(stroke_);
    }
}

void StrokeProperties::setToolEditable(bool editable) { tool_->setEnabled(editable); }
