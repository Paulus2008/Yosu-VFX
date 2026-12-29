#include "StageStrip.h"

#include "App/Theme/UiMetrics.h"

#include <QContextMenuEvent>
#include <QCoreApplication>
#include <QHelpEvent>
#include <QInputDialog>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QToolTip>

namespace {

// In line heights.
constexpr double BoxWidth = 7.5;
constexpr double BoxHeight = 1.5;
constexpr double GapAcross = 1.4;
constexpr double GapDown = 0.35;
constexpr int Margin = 3;

} // namespace

StageStrip::StageStrip(QWidget* parent) : QWidget(parent), stages_(1) {
    setObjectName(QStringLiteral("gradeStages"));
    setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
    arrange();
}

QString StageStrip::nameOf(const GradeStage& stage, int index) {
    return stage.name.isEmpty() ? QCoreApplication::translate("StageStrip", "Stage %1").arg(index + 1) : stage.name;
}

void StageStrip::setStages(const std::vector<GradeStage>& stages, int selected) {
    if (stages == stages_ && selected == selected_) {
        return;
    }
    stages_ = stages;
    selected_ = selected;
    arrange();
    update();
}

void StageStrip::arrange() {
    const int before = columns_ * 1000 + rows_;
    cells_.assign(stages_.size(), {});
    columns_ = 0;
    rows_ = 1;
    for (std::size_t i = 0; i < stages_.size(); ++i) {
        Cell& cell = cells_[i];
        if (i > 0 && stages_[i].parallel) {
            cell = {cells_[i - 1].column, cells_[i - 1].row + 1, 1};
        } else {
            cell.column = columns_++;
        }
        rows_ = std::max(rows_, cell.row + 1);
    }
    for (std::size_t i = cells_.size(); i-- > 0;) {
        const bool last = i + 1 == cells_.size() || cells_[i + 1].column != cells_[i].column;
        cells_[i].rows = last ? cells_[i].row + 1 : cells_[i + 1].rows;
    }
    if (before != columns_ * 1000 + rows_) {
        updateGeometry();
    }
}

QSize StageStrip::sizeHint() const {
    const auto px = [this](double lines) { return UiMetrics::scaled(font(), lines); };
    return {2 * Margin + columns_ * px(BoxWidth) + (columns_ + 1) * px(GapAcross),
            2 * Margin + rows_ * px(BoxHeight) + (rows_ - 1) * px(GapDown)};
}

QRect StageStrip::boxOf(int stage) const {
    if (!has(stage)) {
        return {};
    }
    const auto px = [this](double lines) { return UiMetrics::scaled(font(), lines); };
    const Cell& cell = cells_[static_cast<std::size_t>(stage)];
    const int step = px(BoxHeight) + px(GapDown);
    const int top = (height() - cell.rows * step + px(GapDown)) / 2;
    return {Margin + px(GapAcross) + cell.column * (px(BoxWidth) + px(GapAcross)), top + cell.row * step, px(BoxWidth), px(BoxHeight)};
}

QRect StageStrip::dotOf(int stage) const {
    const QRect box = boxOf(stage);
    return {box.left(), box.top(), box.height(), box.height()};
}

int StageStrip::stageAt(const QPoint& position) const {
    for (int i = 0; i < static_cast<int>(stages_.size()); ++i) {
        if (boxOf(i).contains(position)) {
            return i;
        }
    }
    return -1;
}

void StageStrip::paintEvent(QPaintEvent*) {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    const QPalette::ColorGroup group = isEnabled() ? QPalette::Active : QPalette::Disabled;
    const QColor line = palette().color(group, QPalette::Mid);
    const QColor accent = palette().color(group, QPalette::Highlight);
    const int gap = UiMetrics::scaled(font(), GapAcross);
    const int middle = height() / 2;
    painter.setPen(QPen(line, 1.5));
    for (int i = 0; i < static_cast<int>(stages_.size()); ++i) {
        const QRect box = boxOf(i);
        const int y = box.center().y();
        const int from = box.left() - gap / 2;
        const int to = box.right() + gap / 2;
        painter.drawLine(from, y, box.left(), y);
        painter.drawLine(box.right(), y, to, y);
        painter.drawLine(from, middle, from, y);
        painter.drawLine(to, middle, to, y);
        painter.drawLine(from - gap / 2, middle, from, middle);
        painter.drawLine(to, middle, to + gap / 2, middle);
    }
    const int edge = UiMetrics::scaled(font(), 0.2);
    for (int i = 0; i < static_cast<int>(stages_.size()); ++i) {
        const GradeStage& stage = stages_[static_cast<std::size_t>(i)];
        const QRectF box = QRectF(boxOf(i)).adjusted(0.5, 0.5, -0.5, -0.5);
        painter.setPen(QPen(i == selected_ ? accent : line, i == selected_ ? 2.0 : 1.0));
        painter.setBrush(palette().color(group, QPalette::Button));
        painter.drawRoundedRect(box, 4.0, 4.0);
        // Filled: it changes the picture. Hollow: on, but neutral. Grey: off.
        const QRectF dot = QRectF(dotOf(i)).adjusted(box.height() * 0.32, box.height() * 0.32, -box.height() * 0.32, -box.height() * 0.32);
        painter.setPen(QPen(stage.enabled ? accent : line, 1.5));
        painter.setBrush(stage.isActive() ? QBrush(accent) : QBrush(Qt::NoBrush));
        painter.drawEllipse(dot);
        QRectF text = box.adjusted(box.height(), 0, -edge, 0);
        const QString marks = QString(stage.window.isActive() ? QStringLiteral("◐") : QString()) + (stage.qualifier.isActive() ? QStringLiteral("◆") : QString());
        painter.setPen(palette().color(stage.enabled ? group : QPalette::Disabled, QPalette::ButtonText));
        if (!marks.isEmpty()) {
            painter.drawText(text, Qt::AlignVCenter | Qt::AlignRight, marks);
            text.setRight(text.right() - UiMetrics::textWidth(font(), marks) - edge);
        }
        painter.drawText(text, Qt::AlignVCenter | Qt::AlignLeft,
                         UiMetrics::metricsOf(font()).elidedText(nameOf(stage, i), Qt::ElideRight, static_cast<int>(text.width())));
    }
}

bool StageStrip::event(QEvent* event) {
    if (event->type() == QEvent::ToolTip) {
        const auto* help = static_cast<QHelpEvent*>(event);
        const int stage = stageAt(help->pos());
        if (stage < 0) {
            QToolTip::hideText();
        } else {
            QToolTip::showText(help->globalPos(),
                               QCoreApplication::translate("StageStrip", "%1\nDot: on / off. Double-click: rename. Right-click: more")
                                   .arg(nameOf(stages_[static_cast<std::size_t>(stage)], stage)),
                               this);
        }
        return true;
    }
    return QWidget::event(event);
}

void StageStrip::changeEvent(QEvent* event) {
    if (event->type() == QEvent::FontChange) {
        updateGeometry();
    }
    QWidget::changeEvent(event);
}

void StageStrip::mousePressEvent(QMouseEvent* event) {
    const int stage = stageAt(event->position().toPoint());
    if (!has(stage)) {
        return;
    }
    if (event->button() == Qt::LeftButton && dotOf(stage).contains(event->position().toPoint())) {
        toggle(stage);
        return;
    }
    if (stage != selected_) {
        selected_ = stage;
        update();
        if (handlers_.selected) {
            handlers_.selected(stage);
        }
    }
}

void StageStrip::mouseDoubleClickEvent(QMouseEvent* event) {
    const int stage = stageAt(event->position().toPoint());
    if (!has(stage)) {
        return;
    }
    if (dotOf(stage).contains(event->position().toPoint())) {
        toggle(stage); // the second of two quick clicks
    } else {
        askName(stage);
    }
}

void StageStrip::contextMenuEvent(QContextMenuEvent* event) {
    const int stage = stageAt(event->pos());
    QMenu menu(this);
    const auto action = [&](const char* text, bool enabled, auto&& run) {
        menu.addAction(QCoreApplication::translate("StageStrip", text), this, run)->setEnabled(enabled);
    };
    const bool room = static_cast<int>(stages_.size()) < ColorGrade::MaximumStages;
    if (has(stage)) {
        const GradeStage& chosen = stages_[static_cast<std::size_t>(stage)];
        action(chosen.enabled ? "Switch Off" : "Switch On", true, [this, stage] { toggle(stage); });
        action("Rename…", true, [this, stage] { askName(stage); });
        action(chosen.parallel ? "Make Serial" : "Make Parallel to the One Before", stage > 0, [this, stage] {
            std::vector<GradeStage> stages = stages_;
            stages[static_cast<std::size_t>(stage)].parallel = !stages[static_cast<std::size_t>(stage)].parallel;
            report(std::move(stages), stage);
        });
        action("Reset", true, [this, stage] {
            std::vector<GradeStage> stages = stages_;
            GradeStage& reset = stages[static_cast<std::size_t>(stage)];
            GradeStage neutral;
            neutral.name = reset.name;
            neutral.parallel = reset.parallel;
            reset = std::move(neutral);
            report(std::move(stages), stage);
        });
        action("Remove", stages_.size() > 1, [this, stage] { remove(stage); });
        menu.addSeparator();
    }
    action("Add Serial Stage", room, [this] { add(false); });
    action("Add Parallel Stage", room, [this] { add(true); });
    menu.exec(event->globalPos());
}

void StageStrip::report(std::vector<GradeStage> stages, int selected) {
    stages.front().parallel = false; // there is none before it
    if (handlers_.changed) {
        handlers_.changed(stages, selected);
    }
}

void StageStrip::add(bool parallel) {
    if (static_cast<int>(stages_.size()) >= ColorGrade::MaximumStages) {
        return;
    }
    // A serial one goes behind all that are parallel to the chosen one.
    std::size_t at = static_cast<std::size_t>(selected_) + 1;
    while (!parallel && at < stages_.size() && stages_[at].parallel) {
        ++at;
    }
    std::vector<GradeStage> stages = stages_;
    GradeStage stage;
    stage.parallel = parallel;
    stages.insert(stages.begin() + static_cast<std::ptrdiff_t>(at), std::move(stage));
    report(std::move(stages), static_cast<int>(at));
}

void StageStrip::remove(int stage) {
    if (!has(stage) || stages_.size() < 2) {
        return;
    }
    std::vector<GradeStage> stages = stages_;
    const auto at = static_cast<std::size_t>(stage);
    // The first of a parallel group hands its place on.
    if (!stages[at].parallel && at + 1 < stages.size() && stages[at + 1].parallel) {
        stages[at + 1].parallel = false;
    }
    stages.erase(stages.begin() + stage);
    report(std::move(stages), std::min(stage, static_cast<int>(stages_.size()) - 2));
}

void StageStrip::rename(int stage, const QString& name) {
    if (has(stage) && stages_[static_cast<std::size_t>(stage)].name != name.trimmed()) {
        std::vector<GradeStage> stages = stages_;
        stages[static_cast<std::size_t>(stage)].name = name.trimmed();
        report(std::move(stages), stage);
    }
}

void StageStrip::toggle(int stage) {
    if (has(stage)) {
        std::vector<GradeStage> stages = stages_;
        stages[static_cast<std::size_t>(stage)].enabled = !stages[static_cast<std::size_t>(stage)].enabled;
        report(std::move(stages), selected_);
    }
}

void StageStrip::askName(int stage) {
    bool ok = false;
    const QString name = QInputDialog::getText(this, QCoreApplication::translate("StageStrip", "Rename Stage"),
                                               QCoreApplication::translate("StageStrip", "Name"), QLineEdit::Normal,
                                               stages_[static_cast<std::size_t>(stage)].name, &ok);
    if (ok) {
        rename(stage, name);
    }
}
