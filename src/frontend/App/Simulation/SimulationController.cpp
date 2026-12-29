#include "SimulationController.h"

#include "SimulationPanel.h"
#include "backend/Concurrency/Parallel.h"
#include "backend/Effects/Stack/SimulationGraph.h"
#include "backend/Effects/Stack/SubnetGraph.h"

#include <QEventLoop>
#include <QFileDialog>
#include <QFileInfo>
#include <QMessageBox>
#include <QMetaObject>
#include <QProgressDialog>
#include <QTimer>
#include <QUuid>

#include <algorithm>
#include <cmath>
#include <exception>
#include <utility>

using Badge = SimulationPanel::Badge;

SimulationController::SimulationController(SimulationPanel* panel, SimulationStore& store, Host host, Timing timing, QObject* parent)
    : QObject(parent), panel_(panel), store_(store), host_(std::move(host)), timing_(timing), session_(QUuid::createUuid().toString(QUuid::Id128)) {
    panel_->setHandlers({[this] { bake(); }, [this] { cancel(); }, [this] { remove(); }, [this] { freeze(); }, [this] {
                             const bool meshes = puts(EffectPorts::Liquid) || puts(EffectPorts::Deformables);
                             const QString path = QFileDialog::getSaveFileName(panel_, tr("Export Simulation"), meshes ? QStringLiteral("simulation.abc") : QStringLiteral("volume.vdb"),
                                                                               (meshes ? tr("Alembic mesh (*.abc)") + QStringLiteral(";;") : QString()) + tr("OpenVDB, a file a frame (*.vdb)"));
                             if (!path.isEmpty()) {
                                 exportBake(path);
                             }
                         }});
    clock_.start();
    connect(&timer_, &QTimer::timeout, this, [this] { look(); });
    timer_.start(timing_.look);
}

SimulationController::~SimulationController() {
    cancel_ = true;
    join();
}

void SimulationController::join() {
    if (thread_.joinable()) {
        thread_.join();
    }
}

const TimelineClip* SimulationController::clipOf(int clipId) const {
    const auto& clips = host_.timeline().clips();
    const auto found = std::find_if(clips.begin(), clips.end(), [clipId](const TimelineClip& clip) { return clip.id == clipId; });
    return found == clips.end() || !found->effects ? nullptr : &*found;
}

QString SimulationController::ownerOf(const Target& target) const {
    const QString project = host_.projectKey();
    return QStringLiteral("%1|%2|%3").arg(project.isEmpty() ? session_ : project).arg(target.clipId).arg(target.nodeId);
}

SimulationController::Watched* SimulationController::watched(const Target& target) {
    const auto found = std::find_if(watched_.begin(), watched_.end(), [&target](const Watched& w) { return w.target == target; });
    return found == watched_.end() ? nullptr : &*found;
}

void SimulationController::projectChanged() {
    cancel();
    watched_.clear();
    session_ = QUuid::createUuid().toString(QUuid::Id128);
    lastStatus_.clear();
    look();
}

Badge SimulationController::badgeOf(const Watched& w) const {
    return running_ && baking_ == w.target ? Badge::Baking
           : w.state.frozen                ? (w.state.bake ? Badge::Frozen : Badge::FrozenMissing)
           : w.state.bake                  ? Badge::Ready
           : w.wanted                      ? Badge::Stale
                                           : Badge::NotBaked;
}

// Every container of the timeline, as it is now.
void SimulationController::look() {
    const TimelineComposer::Format format = host_.format();
    const qint64 now = clock_.elapsed();
    std::vector<Watched> seen;
    bool changed = false;
    for (const TimelineClip& clip : host_.timeline().clips()) {
        if (!clip.effects) {
            continue;
        }
        for (const EffectInstance& node : clip.effects->instances()) {
            const Target target{clip.id, node.nodeId};
            if (SimulationGraph::opOf(*clip.effects, node.nodeId) != SimulationOp::Subnet && !SubnetGraph::isContainer(node)) {
                continue;
            }
            const Watched* before = watched(target);
            Watched w = before ? *before : Watched();
            w.target = target;
            w.state = SimulationBaker::stateOf(clip, node.nodeId, format, store_);
            if (!before || before->state.identity != w.state.identity) {
                w.since = now;
            }
            w.wanted = w.wanted || w.state.bake || !store_.bakesOf(ownerOf(target)).empty();
            w.badge = badgeOf(w);
            changed = changed || !before || before->badge != w.badge || before->state.identity != w.state.identity;
            seen.push_back(std::move(w));
        }
    }
    changed = changed || seen.size() != watched_.size();
    watched_ = std::move(seen);
    if (changed) {
        refreshPanel();
        if (host_.statesChanged) {
            host_.statesChanged();
        }
    }
    if (running_) {
        // What it bakes is no longer what is wanted: from the start again.
        const Watched* w = watched(baking_);
        if (bakingIdentity_ != 0 && !cancel_ && (!w || (w->state.rebakes && w->state.identity != bakingIdentity_))) {
            restarting_ = true;
            cancel_ = true;
        }
        return;
    }
    const auto next = std::find_if(watched_.begin(), watched_.end(), [&](const Watched& w) {
        return w.badge == Badge::Stale && w.state.rebakes && w.refused != w.state.identity && now - w.since >= timing_.rest &&
               canBake(w.target);
    });
    if (next != watched_.end()) {
        bakeTargets(host_.project(), {next->target}, true, [this](const QString& error, bool cancelled) {
            if (!error.isEmpty()) {
                host_.status(tr("The automatic bake failed: %1").arg(error));
            } else if (!cancelled) {
                host_.status(tr("Container baked again."));
            }
        });
    }
}

void SimulationController::setTarget(int clipId, int nodeId) {
    const Target target{clipId, nodeId};
    if (!(target == target_)) {
        lastStatus_.clear();
    }
    target_ = target;
    const TimelineClip* clip = clipOf(clipId);
    const std::shared_ptr<const EffectStack> graph = clip ? clip->effects : nullptr;
    if (graph != shownGraph_) {
        look(); // an edit shows at once
    }
    if (graph != shownGraph_ || !(target == shown_)) {
        refreshPanel();
    }
}

bool SimulationController::canBake(const Target& target) const {
    const TimelineClip* clip = clipOf(target.clipId);
    if (!clip || !SubnetGraph::isContainer(*clip->effects, target.nodeId)) {
        return clip && !SimulationGraph::outputsOf(*clip->effects, target.nodeId).empty();
    }
    const std::vector<SubnetGraph::Port> outputs = SubnetGraph::outputsOf(*clip->effects, target.nodeId);
    return std::any_of(outputs.begin(), outputs.end(), [](const SubnetGraph::Port& port) { return SubnetGraph::isBaked(port.stream); });
}

bool SimulationController::puts(int port) const {
    const TimelineClip* clip = clipOf(target_.clipId);
    return clip && SimulationGraph::isWired(*clip->effects, target_.nodeId, port);
}

void SimulationController::refreshPanel() {
    const TimelineClip* clip = clipOf(target_.clipId);
    shownGraph_ = clip ? clip->effects : nullptr;
    shown_ = target_;
    if (running_) {
        panel_->setRunning(done_, total_, baking_ == target_ ? tr("Runs in the background; you can go on working.")
                                                             : tr("Another container is being baked."));
        return;
    }
    const Watched* w = watched(target_);
    SimulationPanel::Idle idle;
    if (!w || !clip) {
        panel_->setIdle(idle);
        return;
    }
    const bool vfx = w->state.pictures;
    panel_->setKind(vfx ? SimulationPanel::Kind::Container : SimulationPanel::Kind::Simulation);
    const SimulationStore::Bake& bake = w->state.bake;
    idle.badge = badgeOf(*w);
    idle.canBake = canBake(target_);
    idle.canExport = !vfx && (puts(EffectPorts::Second) || puts(EffectPorts::Liquid) || puts(EffectPorts::Deformables));
    const QString stored = tr("%1 frames, %2 MB.").arg(bake.last + 1).arg(static_cast<double>(bake.bytes) / 1048576.0, 0, 'f', 1);
    switch (idle.badge) {
    case Badge::Frozen: idle.status = stored + QLatin1Char(' ') + tr("Shown whatever changes, until you let go of it."); break;
    case Badge::FrozenMissing: idle.status = tr("The frozen frames are not on this computer: the viewer and the export compute them instead."); break;
    case Badge::Ready:
        idle.status = stored + QLatin1Char(' ') + (vfx ? tr("Read instead of rendered; whatever the container depends on makes it stale.")
                                                       : tr("Looks (size, color, thickness, fire) stay free; whatever changes the simulation makes it stale."));
        break;
    case Badge::Stale:
        idle.status = (vfx ? tr("The graph inside, an input, a file or the timeline changed: the container is rendered live.")
                           : tr("The simulation, a file, the frame rate or the speed changed: the viewer simulates its preview.")) + QLatin1Char(' ') +
                      (!w->state.rebakes                        ? tr("Bake it again to update it.")
                       : w->refused == w->state.identity ? tr("It is not baked by itself again until something changes.")
                                                         : tr("It is baked again by itself."));
        break;
    default:
        idle.status = vfx ? (idle.canBake ? tr("%1 frames to bake, 32 bit float with every layer. Until then the container is rendered live.").arg(w->state.last + 1)
                                          : tr("No picture reaches the Subnet Output: double-click the node and wire one into it."))
                      : idle.canBake ? tr("%1 frames to bake. Until then the viewer simulates the reduced preview, an export the full simulation "
                                        "while it runs.").arg(w->state.last + 1)
                                   : tr("Nothing reaches the Sim Output: double-click the node and wire particles or a volume into it.");
    }
    if (!lastStatus_.isEmpty()) {
        idle.status += QLatin1Char('\n') + lastStatus_;
    }
    panel_->setIdle(idle);
}

SimulationController::CacheStates SimulationController::statesIn(int clipId) const {
    CacheStates states;
    for (const Watched& w : watched_) {
        if (const Badge badge = badgeOf(w); w.target.clipId == clipId && badge != Badge::NotBaked) {
            states.emplace_back(w.target.nodeId, badge);
        }
    }
    return states;
}

void SimulationController::start(Work work, Finished finished) {
    join();
    cancel_ = false;
    restarting_ = false;
    running_ = true;
    done_ = 0;
    total_ = 0;
    thread_ = std::thread([this, work = std::move(work), finished = std::move(finished)] {
        lowerThreadPriority(); // yields to the GUI and playback
        QString error;
        try {
            error = work(cancel_, [this](int done, int total) {
                QMetaObject::invokeMethod(this, [this, done, total] {
                    done_ = done;
                    total_ = total;
                    refreshPanel();
                }, Qt::QueuedConnection);
            });
        } catch (const std::exception& failure) {
            error = QString::fromUtf8(failure.what());
        }
        QMetaObject::invokeMethod(this, [this, error, finished] {
            join();
            running_ = false;
            finished(error, cancel_);
            look();
            refreshPanel();
            host_.bakesChanged();
            if (host_.statesChanged) {
                host_.statesChanged();
            }
        }, Qt::QueuedConnection);
    });
    look();
    refreshPanel();
}

void SimulationController::bakeTargets(VideoExportRequest project, const std::vector<Target>& targets, bool restartable, Finished finished) {
    std::vector<QString> owners;
    std::vector<std::pair<Target, std::uint64_t>> identities; // as they are baked now
    for (const Target& target : targets) {
        owners.push_back(ownerOf(target));
        const Watched* const w = watched(target);
        identities.emplace_back(target, w ? w->state.identity : 0);
    }
    baking_ = targets.front();
    Watched* first = watched(baking_);
    bakingIdentity_ = restartable && first ? first->state.identity : 0;
    if (first) {
        first->wanted = true;
        first->refused = 0;
    }
    const auto ended = [this, identities = std::move(identities), finished = std::move(finished)](const QString& error, bool cancelled) {
        if (Watched* w = watched(baking_); w && !restarting_ && (cancelled || !error.isEmpty())) {
            const auto baked = std::find_if(identities.begin(), identities.end(), [this](const auto& each) { return each.first == baking_; });
            w->refused = baked != identities.end() ? baked->second : 0; // the same again would end the same
        }
        baking_ = {};
        bakingIdentity_ = 0;
        finished(error, cancelled);
    };
    start([this, project = std::move(project), targets, owners = std::move(owners)](const std::atomic<bool>& cancel, const SimulationBaker::Progress& progress) {
        QString error;
        for (std::size_t i = 0; i < targets.size() && error.isEmpty() && !cancel; ++i) {
            if (i > 0) {
                QMetaObject::invokeMethod(this, [this, target = targets[i]] { baking_ = target; }, Qt::QueuedConnection);
            }
            error = SimulationBaker::bake(project, targets[i], owners[i], store_, cancel, progress);
        }
        return error;
    }, ended);
}

void SimulationController::bake() {
    look();
    const Watched* w = watched(target_);
    if (running_ || !w || w->state.frozen) {
        return;
    }
    bakeTargets(host_.project(), {target_}, true, [this, pictures = w->state.pictures](const QString& error, bool cancelled) {
        lastStatus_ = !error.isEmpty() ? tr("The bake failed: %1").arg(error) : cancelled && !restarting_ ? tr("Bake canceled.") : QString();
        host_.status(!lastStatus_.isEmpty() ? lastStatus_ : cancelled ? tr("The container changed: it is baked again.") : pictures ? tr("Container baked.") : tr("Simulation baked."));
    });
}

void SimulationController::cancel() {
    if (running_) {
        restarting_ = false;
        cancel_ = true;
    }
}

void SimulationController::remove() {
    look();
    Watched* w = watched(target_);
    if (running_ || !w || w->state.frozen || !w->state.bake) {
        return;
    }
    store_.remove(w->state.identity);
    w->wanted = false; // nor by itself
    lastStatus_.clear();
    look();
    refreshPanel();
    host_.bakesChanged();
}

void SimulationController::freeze() {
    look();
    const Watched* w = watched(target_);
    if (running_ || !w || (!w->state.frozen && !w->state.bake)) {
        refreshPanel();
        return;
    }
    const std::uint64_t bake = w->state.bake.identity;
    const bool frozen = w->state.frozen;
    // Copies of the container may be frozen with the same frames.
    const bool shared = std::count_if(watched_.begin(), watched_.end(), [bake](const Watched& o) { return o.state.frozen && o.state.bake.identity == bake; }) > 1;
    QString error;
    if (w->state.bake && !(frozen && shared) && !store_.lock(bake, !frozen, &error)) {
        lastStatus_ = error;
        refreshPanel();
        return;
    }
    lastStatus_.clear();
    host_.setText(target_, frozen ? QString() : SimulationGraph::frozenText(bake));
    look();
    refreshPanel();
    host_.bakesChanged();
}

void SimulationController::exportBake(const QString& path) {
    const Watched* w = watched(target_);
    const TimelineClip* clip = clipOf(target_.clipId);
    if (running_ || !w || !clip || !w->state.bake) {
        return;
    }
    SimulationBaker::Numbering numbering;
    numbering.first = static_cast<int>(std::lround(clip->effects->instances()[static_cast<std::size_t>(clip->effects->indexOfNode(target_.nodeId))]
                                                       .valuesAt(0)[SubnetValues::Start]));
    numbering.framesPerSecond = host_.format().rate.framesPerSecond();
    int there = 0; // a single file was asked for by the dialog
    for (int step = 0; step <= w->state.bake.last && SimulationBaker::isSequence(path); ++step) {
        there += QFileInfo::exists(SimulationBaker::fileOf(path, numbering.first + step)) ? 1 : 0;
    }
    if (there > 0 && QMessageBox::question(panel_, tr("Export Simulation"), tr("%n file(s) of this sequence exist already. Replace them?", nullptr, there),
                                           QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes) {
        return;
    }
    start([this, bake = w->state.bake, surfaces = SimulationBaker::surfacesOf(host_.project(), target_, store_), path,
           numbering](const std::atomic<bool>& cancel, const SimulationBaker::Progress& progress) {
        return SimulationBaker::exportBake(store_, bake, surfaces, path, numbering, cancel, progress);
    }, [this](const QString& error, bool cancelled) {
        lastStatus_ = !error.isEmpty() ? tr("The export failed: %1").arg(error) : cancelled ? tr("Export canceled.") : tr("Simulation exported.");
        host_.status(lastStatus_);
    });
}

int SimulationController::unbakedFor(const VideoExportRequest& request) const {
    const SimulationBaker::Unbaked missing = SimulationBaker::unbaked(request, store_);
    return static_cast<int>(missing.all.size() - missing.automatic.size());
}

bool SimulationController::readyForExport(const VideoExportRequest& request, bool all, QWidget* window) {
    if (running_) {
        QMessageBox::information(window, tr("Export Video"), tr("A simulation is being baked. Export when it is done, or cancel it."));
        return false;
    }
    const SimulationBaker::Unbaked missing = SimulationBaker::unbaked(request, store_);
    const std::vector<Target>& targets = all ? missing.all : missing.automatic;
    return targets.empty() || runModal(request, targets, window);
}

bool SimulationController::runModal(const VideoExportRequest& request, const std::vector<Target>& targets, QWidget* window) {
    QProgressDialog progress(tr("Baking simulations…"), tr("Cancel"), 0, 1, window);
    progress.setWindowModality(Qt::WindowModal);
    progress.setMinimumDuration(0);
    progress.setAutoClose(false);
    progress.setAutoReset(false);
    QTimer shown;
    connect(&shown, &QTimer::timeout, &progress, [this, &progress] {
        progress.setMaximum(std::max(total_, 1));
        progress.setValue(std::min(done_, progress.maximum()));
    });
    connect(&progress, &QProgressDialog::canceled, this, [this] { cancel(); });
    QEventLoop loop;
    bool ready = false;
    bakeTargets(request, targets, false, [&](const QString& error, bool cancelled) {
        ready = error.isEmpty() && !cancelled;
        if (!error.isEmpty()) {
            QMessageBox::warning(window, tr("Export Video"), tr("The bake failed: %1").arg(error));
        }
        loop.quit();
    });
    shown.start(100);
    loop.exec();
    return ready;
}
