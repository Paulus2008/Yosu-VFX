#include "GradeKeyRow.h"

#include "App/Effects/KeyframeStrip.h"

#include <QComboBox>
#include <QHBoxLayout>
#include <QToolButton>

#include <algorithm>

GradeKeyRow::GradeKeyRow(Handlers handlers, QWidget* parent) : QWidget(parent), handlers_(std::move(handlers)) {
    auto* layout = new QHBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(4);
    const auto button = [this, layout](const char* name, const QString& text, const QString& tip) {
        auto* made = new QToolButton(this);
        made->setObjectName(QLatin1String(name));
        made->setText(text);
        made->setToolTip(tip);
        layout->addWidget(made);
        return made;
    };
    previous_ = button("gradeKeyPrevious", QStringLiteral("◀"), tr("To the key before"));
    key_ = button("gradeKeyToggle", QStringLiteral("◆"), tr("Sets or removes a key of this tool at the playhead. A tool with keys gets one wherever it is changed."));
    key_->setCheckable(true);
    next_ = button("gradeKeyNext", QStringLiteral("▶"), tr("To the next key"));
    interpolation_ = new QComboBox(this);
    interpolation_->setObjectName(QStringLiteral("gradeKeyInterpolation"));
    interpolation_->setToolTip(tr("How the key at the playhead, or the last one before it, runs to the next"));
    for (const auto& [name, mode] : {std::pair(tr("Smooth"), KeyframeInterpolation::Bezier), std::pair(tr("Ease"), KeyframeInterpolation::EaseInOut),
                                     std::pair(tr("Linear"), KeyframeInterpolation::Linear), std::pair(tr("Hold"), KeyframeInterpolation::Hold)}) {
        interpolation_->addItem(name, static_cast<int>(mode));
    }
    layout->addWidget(interpolation_);
    strip_ = new KeyframeStrip(this);
    strip_->setObjectName(QStringLiteral("gradeKeyStrip"));
    strip_->setToolTip(tr("Keys of this tool over the clip: drag a key to move it, click beside it to move the playhead"));
    strip_->setSeekHandler([this](std::int64_t frame) { handlers_.seek(frame); });
    strip_->setMoveHandler([this](std::int64_t from, std::int64_t to) {
        change([&](GradeStage& stage) { stage.moveKey(part_, from, to); });
    });
    layout->addWidget(strip_, 1);

    connect(previous_, &QToolButton::clicked, this, [this] { step(false); });
    connect(next_, &QToolButton::clicked, this, [this] { step(true); });
    connect(key_, &QToolButton::clicked, this, [this] {
        change([this](GradeStage& stage) { stage.toggleKey(part_, playhead_); });
    });
    connect(interpolation_, &QComboBox::activated, this, [this](int row) {
        const auto mode = static_cast<KeyframeInterpolation>(interpolation_->itemData(row).toInt());
        const auto after = std::upper_bound(frames_.begin(), frames_.end(), playhead_);
        if (after != frames_.begin()) {
            change([&](GradeStage& stage) { stage.setInterpolation(part_, *std::prev(after), mode); });
        }
    });
}

template <typename Change>
void GradeKeyRow::change(Change&& apply) {
    GradeStage next = stage_;
    apply(next);
    if (next != stage_) {
        handlers_.changed(next);
    }
}

void GradeKeyRow::step(bool forward) {
    const auto after = std::upper_bound(frames_.begin(), frames_.end(), playhead_);
    const auto here = std::lower_bound(frames_.begin(), frames_.end(), playhead_);
    if (forward ? after != frames_.end() : here != frames_.begin()) {
        handlers_.seek(forward ? *after : *std::prev(here));
    }
}

void GradeKeyRow::show(const GradeStage& stage, GradePart part, std::int64_t first, std::int64_t count, std::int64_t playhead) {
    stage_ = stage;
    part_ = part;
    playhead_ = playhead;
    frames_ = stage.keyFrames(part);
    strip_->setRange(first, count);
    strip_->setPlayhead(playhead);
    strip_->setKeys(frames_);
    const bool possible = part == GradePart::Window ? stage.window.isActive() : part != GradePart::Lut || stage.lut.table != nullptr;
    const auto after = std::upper_bound(frames_.begin(), frames_.end(), playhead);
    key_->setEnabled(possible && count > 0);
    key_->setChecked(stage.hasKey(part, playhead));
    previous_->setEnabled(!frames_.empty() && frames_.front() < playhead);
    next_->setEnabled(after != frames_.end());
    // A path runs from drawing to drawing in its own way.
    interpolation_->setEnabled(after != frames_.begin() && !(part == GradePart::Window && stage.window.kind() == GradeWindow::Kind::Path));
    if (after != frames_.begin()) {
        interpolation_->setCurrentIndex(interpolation_->findData(static_cast<int>(stage.interpolationAt(part, *std::prev(after)))));
    }
}
