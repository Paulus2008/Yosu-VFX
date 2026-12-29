#include "SimulationPanel.h"

#include <QGridLayout>
#include <QLabel>
#include <QProgressBar>
#include <QPushButton>
#include <QVBoxLayout>

#include <algorithm>

SimulationPanel::SimulationPanel(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("simulationPanel"));
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 6, 0, 6);
    title_ = new QLabel(this);
    layout->addWidget(title_);
    badge_ = new QLabel(this);
    badge_->setObjectName(QStringLiteral("simulationBadge"));
    layout->addWidget(badge_, 0, Qt::AlignLeft);

    const auto make = [this](const char* name, const QString& text, const QString& tip, std::function<void()> Handlers::* handler) {
        auto* button = new QPushButton(text, this);
        button->setObjectName(QString::fromLatin1(name));
        button->setToolTip(tip);
        connect(button, &QPushButton::clicked, this, [this, handler] {
            if (handlers_.*handler) {
                (handlers_.*handler)();
            }
        });
        return button;
    };
    bake_ = make("simulationBake", {}, {}, &Handlers::bake);
    cancel_ = make("simulationCancel", tr("Cancel"), tr("Stop the bake. Nothing of it is kept."), &Handlers::cancel);
    remove_ = make("simulationRemove", tr("Delete Bake"), tr("Delete the stored frames: the viewer computes them again."),
                   &Handlers::remove);
    freeze_ = make("simulationFreeze", tr("Freeze Cache"),
                   tr("Protect a finished shot: the stored frames are shown and exported from now on, whatever changes in the graph, in the "
                      "files or on the timeline, and nothing replaces or deletes them. Click again to let go."),
                   &Handlers::freeze);
    freeze_->setCheckable(true);
    export_ = make("simulationExport", tr("Export…"),
                   tr("Write the bake for other programs. OpenVDB (.vdb), a file a frame: density, temperature, flames and vel of a volume, surface "
                      "(the distance to it) and vel of a liquid. Alembic (.abc): the mesh round the liquid of all frames with its velocities (v)."),
                   &Handlers::exportBake);
    auto* buttons = new QGridLayout();
    buttons->addWidget(bake_, 0, 0, 1, 2);
    buttons->addWidget(freeze_, 1, 0);
    buttons->addWidget(export_, 1, 1);
    buttons->addWidget(cancel_, 2, 0);
    buttons->addWidget(remove_, 2, 1);
    layout->addLayout(buttons);

    progress_ = new QProgressBar(this);
    progress_->setObjectName(QStringLiteral("simulationProgress"));
    progress_->setFormat(tr("%v / %m frames"));
    layout->addWidget(progress_);
    status_ = new QLabel(this);
    status_->setObjectName(QStringLiteral("simulationStatus"));
    status_->setWordWrap(true);
    status_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(status_);
    setKind(Kind::Simulation);
    setIdle({});
}

void SimulationPanel::setKind(Kind kind) {
    const bool container = kind == Kind::Container;
    title_->setText(container ? tr("<b>Container Cache</b>") : tr("<b>Final Simulation</b>"));
    bake_->setText(container ? tr("Bake Container") : tr("Bake Final Simulation"));
    bake_->setToolTip(container ? tr("Render what the container puts out for every frame of the clip, in the background, and store it: pictures in 32 bit "
                                     "float with every layer, deep streams as samples. From then on the viewer and the export read these frames.")
                                : tr("Simulate every frame from Start to End with all particles and voxels, in the background, and store it. "
                                     "From then on the viewer, Render 3D, deep nodes and the export show exactly these frames."));
    export_->setVisible(!container);
}

QString SimulationPanel::nameOf(Badge badge) {
    switch (badge) {
    case Badge::NotBaked: return tr("Not baked: preview");
    case Badge::Ready: return tr("Baked / Ready");
    case Badge::Stale: return tr("Dirty / Stale");
    case Badge::Baking: return tr("Baking…");
    case Badge::Frozen: return tr("Frozen");
    case Badge::FrozenMissing: return tr("Frozen, bake missing");
    }
    return {};
}

void SimulationPanel::setBadge(Badge badge) {
    const char* colour = badge == Badge::Ready     ? "#5ad278"
                         : badge == Badge::Frozen  ? "#7cc4f0"
                         : badge == Badge::Baking  ? "#c8ccd2"
                         : badge == Badge::NotBaked ? "#e0b060" : "#f08a6a";
    badge_->setText(nameOf(badge));
    badge_->setStyleSheet(QStringLiteral("color: #101410; background: %1; border-radius: 4px; padding: 2px 8px;").arg(QLatin1String(colour)));
}

void SimulationPanel::setIdle(const Idle& state) {
    const bool frozen = state.badge == Badge::Frozen || state.badge == Badge::FrozenMissing;
    const bool stored = state.badge == Badge::Ready || state.badge == Badge::Frozen;
    setBadge(state.badge);
    bake_->setEnabled(state.canBake && !stored && !frozen);
    cancel_->setEnabled(false);
    remove_->setEnabled(state.badge == Badge::Ready);
    freeze_->setEnabled(stored || frozen);
    freeze_->setChecked(frozen);
    export_->setEnabled(stored && state.canExport);
    progress_->setVisible(false);
    status_->setText(state.status);
}

void SimulationPanel::setRunning(int done, int total, const QString& status) {
    setBadge(Badge::Baking);
    for (QPushButton* button : {bake_, remove_, freeze_, export_}) {
        button->setEnabled(false);
    }
    cancel_->setEnabled(true);
    progress_->setVisible(true);
    progress_->setRange(0, std::max(total, 1));
    progress_->setValue(done);
    status_->setText(status);
}
