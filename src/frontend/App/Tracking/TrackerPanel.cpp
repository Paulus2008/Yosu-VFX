#include "TrackerPanel.h"

#include <QCheckBox>
#include <QGridLayout>
#include <QLabel>
#include <QProgressBar>
#include <QPushButton>
#include <QVBoxLayout>

TrackerPanel::TrackerPanel(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("trackerPanel"));
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 6, 0, 6);
    auto* title = new QLabel(tr("<b>Analysis</b>"), this);
    layout->addWidget(title);

    auto* buttons = new QGridLayout();
    auto make = [this](const char* name, const QString& text, const QString& tip) {
        auto* button = new QPushButton(text, this);
        button->setObjectName(QString::fromLatin1(name));
        button->setToolTip(tip);
        return button;
    };
    analyze_ = make("trackerAnalyze", tr("Analyze"),
                    tr("Measure the motion over the whole clip in the background. Frames whose "
                       "picture, region, mask, model or analysis settings did not change are "
                       "taken from the cache."));
    cancel_ = make("trackerCancel", tr("Cancel"),
                   tr("Stop after the current frame. What was measured is kept: the next "
                      "Analyze continues from there."));
    reapply_ = make("trackerApply", tr("Apply Keys"),
                    tr("Write the keys again from the cached analysis (after changing "
                       "smoothing, output, keyframe tolerance, minimum confidence or markers)."));
    clear_ = make("trackerClear", tr("Clear"),
                  tr("Remove the analysis, its keys and its markers."));
    buttons->addWidget(analyze_, 0, 0);
    buttons->addWidget(cancel_, 0, 1);
    buttons->addWidget(reapply_, 1, 0);
    buttons->addWidget(clear_, 1, 1);
    layout->addLayout(buttons);

    progress_ = new QProgressBar(this);
    progress_->setObjectName(QStringLiteral("trackerProgress"));
    progress_->setRange(0, 1);
    progress_->setValue(0);
    progress_->setTextVisible(true);
    layout->addWidget(progress_);
    status_ = new QLabel(this);
    status_->setObjectName(QStringLiteral("trackerStatus"));
    status_->setWordWrap(true);
    status_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(status_);
    vectors_ = new QCheckBox(tr("Show vectors in the viewer"), this);
    vectors_->setObjectName(QStringLiteral("trackerShowVectors"));
    vectors_->setChecked(true);
    layout->addWidget(vectors_);

    connect(analyze_, &QPushButton::clicked, this, [this] {
        if (handlers_.analyze) {
            handlers_.analyze();
        }
    });
    connect(cancel_, &QPushButton::clicked, this, [this] {
        if (handlers_.cancel) {
            handlers_.cancel();
        }
    });
    connect(reapply_, &QPushButton::clicked, this, [this] {
        if (handlers_.reapply) {
            handlers_.reapply();
        }
    });
    connect(clear_, &QPushButton::clicked, this, [this] {
        if (handlers_.clear) {
            handlers_.clear();
        }
    });
    connect(vectors_, &QCheckBox::toggled, this, [this](bool on) {
        if (handlers_.showVectors) {
            handlers_.showVectors(on);
        }
    });
    setIdle(false, tr("Not analyzed yet."));
}

void TrackerPanel::setHandlers(Handlers handlers) {
    handlers_ = std::move(handlers);
}

void TrackerPanel::setIdle(bool hasAnalysis, const QString& status) {
    analyze_->setEnabled(true);
    cancel_->setEnabled(false);
    reapply_->setEnabled(hasAnalysis);
    clear_->setEnabled(hasAnalysis);
    status_->setText(status);
    if (progress_->maximum() <= 1) {
        progress_->setRange(0, 1);
        progress_->setValue(hasAnalysis ? 1 : 0);
    }
}

void TrackerPanel::setRunning(int done, int total, int computed, int reused) {
    analyze_->setEnabled(false);
    cancel_->setEnabled(true);
    reapply_->setEnabled(false);
    clear_->setEnabled(false);
    progress_->setRange(0, std::max(1, total));
    progress_->setValue(std::clamp(done, 0, std::max(1, total)));
    progress_->setFormat(tr("%v / %m frames"));
    status_->setText(tr("Analyzing… %1 measured, %2 from the cache.").arg(computed).arg(reused));
}

bool TrackerPanel::showVectors() const {
    return vectors_->isChecked();
}
