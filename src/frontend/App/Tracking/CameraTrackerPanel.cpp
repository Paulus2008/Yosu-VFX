#include "CameraTrackerPanel.h"

#include "backend/Tracking/Camera/CameraTrackerParameters.h"

#include <QCheckBox>
#include <QGridLayout>
#include <QLabel>
#include <QProgressBar>
#include <QPushButton>
#include <QVBoxLayout>

CameraTrackerPanel::CameraTrackerPanel(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("cameraTrackerPanel"));
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 6, 0, 6);
    layout->addWidget(new QLabel(tr("<b>Camera Solve</b>"), this));

    const auto make = [this](const char* name, const QString& text, const QString& tip) {
        auto* button = new QPushButton(text, this);
        button->setObjectName(QString::fromLatin1(name));
        button->setToolTip(tip);
        return button;
    };
    analyze_ = make("cameraTrackerAnalyze", tr("Analyze"),
                    tr("Track features, solve the camera and align it, in the background. Only what changed is "
                       "computed again: features from the first changed frame, the solve after lens or solve "
                       "settings, the alignment after alignment settings."));
    cancel_ = make("cameraTrackerCancel", tr("Cancel"),
                   tr("Stop after the current frame. The tracked frames are kept: Analyze continues there."));
    clear_ = make("cameraTrackerClear", tr("Clear"), tr("Remove the analysis and its markers."));
    bake_ = make("cameraTrackerBake", tr("Bake to Keyframes"),
                 tr("Write the solved camera as keyframes (translate, rotate, focal length) into every Camera 3D "
                    "on this tracker and switch them to Baked. Keys outside the solved range stay."));
    undoBake_ = make("cameraTrackerUndoBake", tr("Undo Bake"),
                     tr("Take back the newest bake: the baked values (translate, rotate, focal length, Track Mode, lens) "
                        "return to what they were; other edits stay. Saved with the project, several bakes "
                        "step by step."));
    auto* buttons = new QGridLayout();
    buttons->addWidget(analyze_, 0, 0);
    buttons->addWidget(cancel_, 0, 1);
    buttons->addWidget(bake_, 1, 0);
    buttons->addWidget(undoBake_, 1, 1);
    buttons->addWidget(clear_, 2, 0);
    layout->addLayout(buttons);

    progress_ = new QProgressBar(this);
    progress_->setObjectName(QStringLiteral("cameraTrackerProgress"));
    progress_->setRange(0, 1);
    progress_->setValue(0);
    layout->addWidget(progress_);
    status_ = new QLabel(this);
    status_->setObjectName(QStringLiteral("cameraTrackerStatus"));
    status_->setWordWrap(true);
    status_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(status_);

    const auto box = [this, layout](const char* name, const QString& text) {
        auto* check = new QCheckBox(text, this);
        check->setObjectName(QString::fromLatin1(name));
        check->setChecked(true);
        layout->addWidget(check);
        connect(check, &QCheckBox::toggled, this, [this] { emitOptions(); });
        return check;
    };
    features_ = box("cameraTrackerFeatures", tr("Show features (click one to pick it)"));
    trails_ = box("cameraTrackerTrails", tr("Show trails"));
    errors_ = box("cameraTrackerErrors", tr("Show reprojection errors"));
    reference_ = box("cameraTrackerReference", tr("Show ground grid and origin"));

    picked_ = new QLabel(this);
    picked_->setObjectName(QStringLiteral("cameraTrackerPicked"));
    layout->addWidget(picked_);
    roles_ = new QWidget(this);
    auto* roles = new QGridLayout(roles_);
    roles->setContentsMargins(0, 0, 0, 0);
    using namespace CameraTrackerValues;
    const std::pair<const char*, int> entries[] = {{"Origin", OriginPoint}, {"X Axis", AxisPoint},
                                                   {"Ground A", GroundA},   {"Ground B", GroundB},
                                                   {"Ground C", GroundC},   {"Scale A", ScalePointA},
                                                   {"Scale B", ScalePointB}};
    int slot = 0;
    for (const auto& [label, valueIndex] : entries) {
        auto* button = new QPushButton(tr(label), roles_);
        button->setObjectName(QStringLiteral("cameraTrackerAssign%1").arg(valueIndex));
        button->setToolTip(tr("Use the picked feature as %1 of the alignment.").arg(tr(label)));
        roles->addWidget(button, slot / 4, slot % 4);
        if (valueIndex == GroundA || valueIndex == GroundB || valueIndex == GroundC) {
            groundPoints_.push_back(button);
        }
        connect(button, &QPushButton::clicked, this, [this, index = valueIndex] {
            if (handlers_.assignPoint) {
                handlers_.assignPoint(index);
            }
        });
        ++slot;
    }
    layout->addWidget(roles_);
    setPickedPoint(-1);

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
    connect(clear_, &QPushButton::clicked, this, [this] {
        if (handlers_.clear) {
            handlers_.clear();
        }
    });
    connect(bake_, &QPushButton::clicked, this, [this] {
        if (handlers_.bake) {
            handlers_.bake();
        }
    });
    connect(undoBake_, &QPushButton::clicked, this, [this] {
        if (handlers_.undoBake) {
            handlers_.undoBake();
        }
    });
    setIdle(false, false, false, tr("Not analyzed yet."));
}

void CameraTrackerPanel::setGroundPoints(bool shown) {
    for (QPushButton* button : groundPoints_) {
        button->setVisible(shown);
    }
}

void CameraTrackerPanel::setHandlers(Handlers handlers) {
    handlers_ = std::move(handlers);
}

void CameraTrackerPanel::emitOptions() {
    if (handlers_.options) {
        handlers_.options(options());
    }
}

CameraTrackOverlay::Options CameraTrackerPanel::options() const {
    CameraTrackOverlay::Options options;
    options.features = features_->isChecked();
    options.trails = trails_->isChecked();
    options.errors = errors_->isChecked();
    options.reference = reference_->isChecked();
    return options;
}

void CameraTrackerPanel::setIdle(bool hasAnalysis, bool canBake, bool canUndoBake, const QString& status) {
    analyze_->setEnabled(true);
    cancel_->setEnabled(false);
    clear_->setEnabled(hasAnalysis);
    bake_->setEnabled(canBake);
    undoBake_->setEnabled(canUndoBake);
    status_->setText(status);
    progress_->setRange(0, 1);
    progress_->setValue(hasAnalysis ? 1 : 0);
    progress_->setFormat(QStringLiteral("%p%"));
}

void CameraTrackerPanel::setRunning(bool solving, int done, int total, int computed, int reused) {
    analyze_->setEnabled(false);
    cancel_->setEnabled(true);
    clear_->setEnabled(false);
    bake_->setEnabled(false);
    undoBake_->setEnabled(false);
    progress_->setRange(0, std::max(1, total));
    progress_->setValue(std::clamp(done, 0, std::max(1, total)));
    progress_->setFormat(solving ? tr("Solving… %p%") : tr("Tracking %v / %m frames"));
    status_->setText(solving ? tr("Solving (bundle adjustment)…")
                             : tr("Tracking… %1 frames tracked, %2 from the cache.").arg(computed).arg(reused));
}

void CameraTrackerPanel::setPickedPoint(std::int32_t id) {
    picked_->setText(id >= 0 ? tr("Picked feature: #%1").arg(id) : tr("Pick a feature in the viewer to align."));
    roles_->setEnabled(id >= 0);
}
