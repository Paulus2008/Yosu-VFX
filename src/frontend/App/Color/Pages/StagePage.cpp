#include "StagePage.h"

#include <QBoxLayout>

#include <algorithm>

void StagePage::setStage(const GradeStage& stage, const GradeMoment& moment) {
    stage_ = stage;
    moment_ = moment;
    showStage();
}

GradeValueRow* StagePage::addRow(QBoxLayout* into, const QString& id, const QString& label, const GradeRange& range,
                                 std::function<double(const GradeStage&)> read, std::function<void(GradeStage&, double)> write) {
    auto* row = new GradeValueRow(label, range, this);
    row->setObjectName(QStringLiteral("parameter_%1").arg(id));
    row->setChangedHandler([this, write = std::move(write)](double value) {
        change([&](GradeStage& stage) { write(stage, value); });
    });
    into->addWidget(row);
    rows_.push_back({row, std::move(read)});
    return row;
}

void StagePage::alignRows() {
    int width = 0;
    for (std::size_t i = aligned_; i < rows_.size(); ++i) {
        width = std::max(width, rows_[i].widget->labelWidthHint());
    }
    for (; aligned_ < rows_.size(); ++aligned_) {
        rows_[aligned_].widget->setLabelWidth(width);
    }
}

void StagePage::showRows() {
    for (const Row& row : rows_) {
        row.widget->setValue(row.read(stage_));
    }
}
