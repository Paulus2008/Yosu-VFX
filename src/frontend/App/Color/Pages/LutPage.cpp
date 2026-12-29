#include "LutPage.h"

#include <QComboBox>
#include <QFileDialog>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QVBoxLayout>

LutPage::LutPage(QWidget* parent) : StagePage(parent) {
    auto* columns = new QHBoxLayout(this);
    columns->setContentsMargins(0, 4, 0, 0);
    columns->setSpacing(10);
    const auto group = [&](const QString& title) {
        auto* box = new QGroupBox(title, this);
        columns->addWidget(box, 1);
        return new QVBoxLayout(box);
    };
    const auto button = [this](QVBoxLayout* into, const QString& name, const QString& text, const QString& tip, auto&& clicked) {
        auto* made = new QPushButton(text, this);
        made->setObjectName(name);
        made->setToolTip(tip);
        connect(made, &QPushButton::clicked, this, clicked);
        into->addWidget(made);
        return made;
    };

    QVBoxLayout* lut = group(tr("3D LUT of this stage"));
    table_ = new QLabel(this);
    table_->setObjectName(QStringLiteral("gradeLutName"));
    table_->setWordWrap(true);
    lut->addWidget(table_);
    button(lut, QStringLiteral("gradeLutImport"), tr("Import .cube…"), tr("Loads a 3D or 1D table; it is saved with the project"),
           [this] { askForTable(); });
    code_ = new QComboBox(this);
    code_->setObjectName(QStringLiteral("gradeLutCode"));
    code_->setToolTip(tr("Which values the table was made for"));
    code_->addItem(tr("Values: working space"), static_cast<int>(LutCode::Working));
    code_->addItem(tr("Values: ACEScct"), static_cast<int>(LutCode::AcesCct));
    code_->addItem(tr("Values: display, gamma 2.4"), static_cast<int>(LutCode::Gamma24));
    connect(code_, &QComboBox::activated, this, [this](int row) {
        change([&](GradeStage& stage) { stage.lut.code = static_cast<LutCode>(code_->itemData(row).toInt()); });
    });
    lut->addWidget(code_);
    amount_ = addRow(lut, QStringLiteral("lutAmount"), tr("Amount"), {0.0, 1.0, 1.0, 2, {}},
                     [](const GradeStage& stage) { return static_cast<double>(stage.lut.amount); },
                     [](GradeStage& stage, double value) { stage.lut.amount = static_cast<float>(value); });
    remove_ = button(lut, QStringLiteral("gradeLutRemove"), tr("Remove LUT"), QString(), [this] {
        change([](GradeStage& stage) { stage.lut = {}; });
    });
    lut->addStretch(1);

    QVBoxLayout* out = group(tr("Grade as LUT"));
    auto* note = new QLabel(tr("All stages without their windows, as one table."), this);
    note->setWordWrap(true);
    out->addWidget(note);
    points_ = new QComboBox(this);
    points_->setObjectName(QStringLiteral("gradeLutPoints"));
    for (const int points : {17, 33, 65}) {
        points_->addItem(tr("%1 points").arg(points), points);
    }
    points_->setCurrentIndex(1);
    out->addWidget(points_);
    button(out, QStringLiteral("gradeLutExport"), tr("Export .cube…"), tr("For other programs, monitors and cameras"), [this] { askForExport(); });
    out->addStretch(1);

    QVBoxLayout* shot = group(tr("Shot Match"));
    reference_ = new QLabel(this);
    reference_->setObjectName(QStringLiteral("gradeMatchReference"));
    reference_->setWordWrap(true);
    shot->addWidget(reference_);
    button(shot, QStringLiteral("gradeMatchTake"), tr("Use as Reference"), tr("Remembers the colors of the picture at the playhead"), [this] {
        if (handlers_.takeReference) {
            handlers_.takeReference();
        }
    });
    match_ = button(shot, QStringLiteral("gradeMatchApply"), tr("Match to Reference"),
                    tr("Adds a stage that brings this clip to the colors of the reference"), [this] {
                        if (handlers_.match) {
                            handlers_.match();
                        }
                    });
    shot->addStretch(1);
    setReference({});
}

void LutPage::setReference(const QString& label) {
    reference_->setText(label.isEmpty() ? tr("No reference yet. Move the playhead onto the shot to match and take it.")
                                        : tr("Reference: %1").arg(label));
    match_->setEnabled(!label.isEmpty());
}

bool LutPage::importTable(const QString& path, QString* error) {
    const CubeLut::Handle table = CubeLut::load(path, error);
    if (!table) {
        return false;
    }
    change([&](GradeStage& stage) { stage.lut = {table, GradeLut::codeFor(*table, moment().linear), 1.0F}; });
    return true;
}

void LutPage::askForTable() {
    const QString path = QFileDialog::getOpenFileName(this, tr("Import LUT"), QString(), tr("LUT (*.cube)"));
    if (QString error; !path.isEmpty() && !importTable(path, &error)) {
        QMessageBox::warning(this, tr("Import LUT"), error);
    }
}

void LutPage::askForExport() {
    QString path = QFileDialog::getSaveFileName(this, tr("Export Grade as LUT"), QStringLiteral("grade.cube"), tr("LUT (*.cube)"));
    if (path.isEmpty() || !handlers_.exportGrade) {
        return;
    }
    if (!path.endsWith(QLatin1String(".cube"), Qt::CaseInsensitive)) {
        path += QLatin1String(".cube");
    }
    handlers_.exportGrade(path, points_->currentData().toInt());
}

void LutPage::showStage() {
    const GradeLut& lut = stage().lut;
    table_->setText(!lut.table             ? tr("No LUT")
                    : lut.table->isCurves() ? tr("%1 (1D, %2 points)").arg(lut.table->name()).arg(lut.table->size())
                                            : tr("%1 (%2 × %2 × %2)").arg(lut.table->name()).arg(lut.table->size()));
    code_->setCurrentIndex(code_->findData(static_cast<int>(lut.code)));
    for (QWidget* widget : std::initializer_list<QWidget*>{code_, remove_, amount_}) {
        widget->setEnabled(lut.table != nullptr);
    }
    showRows();
}
