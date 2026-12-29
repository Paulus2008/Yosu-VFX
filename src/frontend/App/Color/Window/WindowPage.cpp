#include "WindowPage.h"

#include "backend/Effects/Catalog/MaskValues.h"
#include "backend/Effects/Roto/RotoParameters.h"

#include <QCheckBox>
#include <QComboBox>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QSignalBlocker>
#include <QVBoxLayout>

namespace {

using Kind = GradeWindow::Kind;

// Index of a value in the mask node of a window; -1: this shape has none.
bool hasBox(const GradeWindow& w) { return w.kind() == Kind::Circle || w.kind() == Kind::Rectangle; }
bool hasCentre(const GradeWindow& w) { return hasBox(w) || w.kind() == Kind::Gradient; }
int centreX(const GradeWindow& w) { return hasCentre(w) ? MaskValues::CenterX : -1; }
int centreY(const GradeWindow& w) { return hasCentre(w) ? MaskValues::CenterY : -1; }
int boxWidth(const GradeWindow& w) { return hasBox(w) ? MaskValues::Width : -1; }
int boxHeight(const GradeWindow& w) { return hasBox(w) ? MaskValues::Height : -1; }
int rotation(const GradeWindow& w) { return hasCentre(w) ? MaskValues::rotationOf(w.node()->effectId) : -1; }
int softness(const GradeWindow& w) {
    return !w.isActive() ? -1 : w.kind() == Kind::Path ? static_cast<int>(RotoValues::Feather) : MaskValues::featherOf(w.node()->effectId);
}
int opacity(const GradeWindow& w) {
    return !w.isActive() ? -1 : w.kind() == Kind::Path ? static_cast<int>(RotoValues::Opacity) : MaskValues::opacityOf(w.node()->effectId);
}
int invert(const GradeWindow& w) {
    return !w.isActive() ? -1 : w.kind() == Kind::Path ? static_cast<int>(RotoValues::Invert) : MaskValues::invertOf(w.node()->effectId);
}

} // namespace

WindowPage::WindowPage(QWidget* parent) : StagePage(parent) {
    auto* columns = new QHBoxLayout(this);
    columns->setContentsMargins(0, 4, 0, 0);
    columns->setSpacing(10);

    auto* shape = new QGroupBox(tr("Window"), this);
    auto* left = new QVBoxLayout(shape);
    kind_ = new QComboBox(shape);
    kind_->setObjectName(QStringLiteral("gradeWindowKind"));
    for (const auto& [name, kind] : {std::pair(tr("No window"), Kind::None), std::pair(tr("Circle"), Kind::Circle),
                                     std::pair(tr("Rectangle"), Kind::Rectangle), std::pair(tr("Polygon / Bézier"), Kind::Path),
                                     std::pair(tr("Gradient"), Kind::Gradient)}) {
        kind_->addItem(name, static_cast<int>(kind));
    }
    connect(kind_, &QComboBox::activated, this, [this](int row) {
        const auto kind = static_cast<Kind>(kind_->itemData(row).toInt());
        change([kind](GradeStage& stage) {
            if (kind != stage.window.kind()) {
                const int tracker = stage.window.tracker;
                stage.window = GradeWindow::of(kind);
                stage.window.tracker = kind == Kind::None ? 0 : tracker;
            }
        });
    });
    outside_ = new QCheckBox(tr("Grade outside"), shape);
    outside_->setObjectName(QStringLiteral("gradeWindowOutside"));
    connect(outside_, &QCheckBox::toggled, this, [this](bool on) {
        change([&](GradeStage& stage) { stage.window.edit({{invert(stage.window), on ? 1.0F : 0.0F}}, moment().sourceFrame); });
    });
    tracker_ = new QComboBox(shape);
    tracker_->setObjectName(QStringLiteral("gradeWindowTracker"));
    tracker_->setToolTip(tr("The window follows a 2D or planar tracker of the clip (Effects page)"));
    connect(tracker_, &QComboBox::activated, this, [this](int row) {
        change([&](GradeStage& stage) { stage.window.tracker = tracker_->itemData(row).toInt(); });
    });
    hint_ = new QLabel(tr("The points of the path are moved in the viewer: drag a point or its handles, click the line to add one."), shape);
    hint_->setWordWrap(true);
    left->addWidget(kind_);
    left->addWidget(outside_);
    left->addWidget(tracker_);
    left->addWidget(hint_);
    left->addStretch(1);
    columns->addWidget(shape, 1);

    auto* place = new QGroupBox(tr("Position"), this);
    auto* middle = new QVBoxLayout(place);
    const auto share = [](double low, double high, double neutral) { return GradeRange{low, high, neutral, 3, {}}; };
    addValue(middle, QStringLiteral("windowX"), tr("Center X"), share(-0.5, 1.5, 0.5), &centreX);
    addValue(middle, QStringLiteral("windowY"), tr("Center Y"), share(-0.5, 1.5, 0.5), &centreY);
    addValue(middle, QStringLiteral("windowWidth"), tr("Width"), share(0.0, 2.0, 0.5), &boxWidth);
    addValue(middle, QStringLiteral("windowHeight"), tr("Height"), share(0.0, 2.0, 0.5), &boxHeight);
    alignRows();
    middle->addStretch(1);
    columns->addWidget(place, 2);

    auto* edge = new QGroupBox(tr("Edge"), this);
    auto* right = new QVBoxLayout(edge);
    addValue(right, QStringLiteral("windowRotation"), tr("Rotation"), {-180.0, 180.0, 0.0, 1, tr("°")}, &rotation);
    addValue(right, QStringLiteral("windowSoftness"), tr("Softness"), {0.0, 500.0, 80.0, 1, tr("px")}, &softness);
    addValue(right, QStringLiteral("windowOpacity"), tr("Opacity"), share(0.0, 1.0, 1.0), &opacity);
    alignRows();
    right->addStretch(1);
    columns->addWidget(edge, 2);
}

GradeValueRow* WindowPage::addValue(QBoxLayout* into, const QString& id, const QString& label, const GradeRange& range,
                                    int (*indexOf)(const GradeWindow&)) {
    GradeValueRow* row = addRow(
        into, id, label, range,
        [this, indexOf, neutral = range.neutral](const GradeStage& stage) {
            const int index = indexOf(stage.window);
            return index < 0 ? neutral : static_cast<double>(stage.window.node()->valuesAt(moment().sourceFrame)[static_cast<std::size_t>(index)]);
        },
        [this, indexOf](GradeStage& stage, double value) {
            stage.window.edit({{indexOf(stage.window), static_cast<float>(value)}}, moment().sourceFrame);
        });
    values_.emplace_back(row, indexOf);
    return row;
}

void WindowPage::showStage() {
    const GradeWindow& window = stage().window;
    const QSignalBlocker blocked(outside_);
    kind_->setCurrentIndex(kind_->findData(static_cast<int>(window.kind())));
    const int inverted = invert(window);
    outside_->setEnabled(inverted >= 0);
    outside_->setChecked(inverted >= 0 && window.node()->valuesAt(moment().sourceFrame)[static_cast<std::size_t>(inverted)] > 0.5F);

    tracker_->clear();
    tracker_->addItem(tr("No tracker"), 0);
    bool known = window.tracker == 0;
    for (const auto& [id, name] : moment().trackers) {
        tracker_->addItem(tr("Follow %1").arg(name), id);
        known = known || id == window.tracker;
    }
    if (!known) {
        tracker_->addItem(tr("Missing tracker"), window.tracker);
    }
    tracker_->setCurrentIndex(tracker_->findData(window.tracker));
    tracker_->setEnabled(window.isActive() && tracker_->count() > 1);

    hint_->setVisible(window.kind() == Kind::Path);
    for (const auto& [row, indexOf] : values_) {
        row->setEnabled(indexOf(window) >= 0);
    }
    showRows();
}
