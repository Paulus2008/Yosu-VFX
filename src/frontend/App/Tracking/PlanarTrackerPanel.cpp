#include "PlanarTrackerPanel.h"

#include <QGridLayout>
#include <QLabel>
#include <QProgressBar>
#include <QPushButton>

PlanarTrackerPanel::PlanarTrackerPanel(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("planarTrackerPanel"));
    const auto button = [this](const char* name, const QString& text, const QString& tip, std::function<void()> Handlers::*member) {
        auto* result = new QPushButton(text, this);
        result->setObjectName(QLatin1String(name));
        result->setToolTip(tip);
        connect(result, &QPushButton::clicked, this, [this, member] {
            if (handlers_.*member) {
                (handlers_.*member)();
            }
        });
        return result;
    };
    analyze_ = button("planarAnalyze", tr("Analyze"),
                      tr("Follow the surface between the four corners from the reference frame to both ends of the clip, in the background"),
                      &Handlers::analyze);
    cancel_ = button("planarCancel", tr("Cancel"), tr("Stop after the current frame; what was followed is kept"), &Handlers::cancel);
    clear_ = button("planarClear", tr("Clear"), tr("Remove the keys; the corners stay where they are at the reference frame"), &Handlers::clear);
    mask_ = button("planarMask", tr("Occluder Mask"),
                   tr("Add a Bézier mask for what covers the surface: the tracker ignores what lies inside"), &Handlers::addMask);
    export_ = button("planarExport", tr("Export Corner Pin"),
                     tr("Add a Corner Pin 2D with a copy of the corner keys (or wire the tracker into the Tracker port of one)"),
                     &Handlers::exportPin);
    progress_ = new QProgressBar(this);
    progress_->setObjectName(QStringLiteral("planarProgress"));
    progress_->setRange(0, 1);
    status_ = new QLabel(this);
    status_->setObjectName(QStringLiteral("planarStatus"));
    status_->setWordWrap(true);
    status_->setTextInteractionFlags(Qt::TextSelectableByMouse);

    auto* grid = new QGridLayout(this);
    grid->setContentsMargins(4, 4, 4, 4);
    grid->addWidget(analyze_, 0, 0);
    grid->addWidget(cancel_, 0, 1);
    grid->addWidget(mask_, 1, 0);
    grid->addWidget(clear_, 1, 1);
    grid->addWidget(export_, 2, 0, 1, 2);
    grid->addWidget(progress_, 3, 0, 1, 2);
    grid->addWidget(status_, 4, 0, 1, 2);
    setIdle(false, false, {});
}

void PlanarTrackerPanel::setIdle(bool hasKeys, bool hasMask, const QString& status) {
    analyze_->setEnabled(true);
    cancel_->setEnabled(false);
    clear_->setEnabled(hasKeys);
    mask_->setEnabled(!hasMask);
    export_->setEnabled(hasKeys);
    progress_->hide();
    status_->setText(status);
}

void PlanarTrackerPanel::setRunning(int done, int total) {
    for (QPushButton* button : {analyze_, clear_, mask_, export_}) {
        button->setEnabled(false);
    }
    cancel_->setEnabled(true);
    progress_->setRange(0, total);
    progress_->setValue(done);
    progress_->setFormat(tr("%v / %m frames"));
    progress_->show();
    status_->setText(tr("Following the surface…"));
}
