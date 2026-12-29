#pragma once

#include "SimulationBaker.h"
#include "SimulationPanel.h"

#include <QElapsedTimer>
#include <QObject>
#include <QString>
#include <QTimer>

#include <atomic>
#include <functional>
#include <memory>
#include <thread>
#include <utility>
#include <vector>

class QWidget;

// Keeps the caches of the Simulation Subnets and VFX Subnets for the editor: the buttons of the panel,
// before an export those that are missing, and Auto-Rebake on Change: twice a second
// every container of the timeline is compared with its bake (parameters, files on the
// drive, frame rate, size, speed); what no longer fits is stale at once and, when it
// has come to rest, baked again from the first frame. One bake at a time, on a thread
// of its own with its own decoders and renderer; the project is copied first, so it may
// be edited meanwhile.
class SimulationController final : public QObject {
public:
    using Target = SimulationBaker::Target;
    using CacheStates = std::vector<std::pair<int, SimulationPanel::Badge>>; // by node id
    struct Host {
        std::function<const TimelineModel&()> timeline;
        std::function<TimelineComposer::Format()> format; // its rate and size count
        std::function<VideoExportRequest()> project;      // format: does not matter
        std::function<QString()> projectKey; // names the project (its file); empty while it has none
        std::function<void(const Target&, const QString& text)> setText; // of a container, as an edit
        std::function<void(const QString& message)> status;
        std::function<void()> bakesChanged;  // the pictures look different now
        std::function<void()> statesChanged; // of what statesIn() says
    };
    struct Timing {
        int look = 500;  // ms between two looks at the project
        int rest = 1500; // ms without a change before it is baked again
    };

    SimulationController(SimulationPanel* panel, SimulationStore& store, Host host, Timing timing, QObject* parent = nullptr);
    SimulationController(SimulationPanel* panel, SimulationStore& store, Host host, QObject* parent = nullptr)
        : SimulationController(panel, store, std::move(host), Timing(), parent) {}
    ~SimulationController() override;

    // Another project is open: nothing of the last one is baked any more.
    void projectChanged();
    // The container whose bake the panel shows; -1: none.
    void setTarget(int clipId, int nodeId);
    // The containers in the graph of a clip that have a bake, or had one.
    CacheStates statesIn(int clipId) const;
    bool isRunning() const noexcept { return running_; }
    void bake();
    void cancel(); // of the user: not begun again until something changes
    void remove();
    void freeze(); // or thaws
    void exportBake(const QString& path); // SimulationBaker::exportBake
    // How many simulations of an export have no bake and do not get one by themselves.
    int unbakedFor(const VideoExportRequest& request) const;
    // Before an export: bakes those that ask for it (`all`: every one without a bake)
    // and waits for them under a progress window. False: no export.
    bool readyForExport(const VideoExportRequest& request, bool all, QWidget* window);

private:
    using Finished = std::function<void(const QString& error, bool cancelled)>;
    using Work = std::function<QString(const std::atomic<bool>& cancel, const SimulationBaker::Progress& progress)>;
    struct Watched { // a container
        Target target;
        SimulationBaker::State state;
        std::uint64_t refused = 0; // identity that failed or was cancelled
        qint64 since = 0;          // it has been what it is
        bool wanted = false;       // it was baked, or was to be
        SimulationPanel::Badge badge = SimulationPanel::Badge::NotBaked;
    };
    void look();
    void bakeTargets(VideoExportRequest project, const std::vector<Target>& targets, bool restartable, Finished finished);
    void start(Work work, Finished finished);
    bool runModal(const VideoExportRequest& request, const std::vector<Target>& targets, QWidget* window);
    const TimelineClip* clipOf(int clipId) const;
    QString ownerOf(const Target& target) const;
    Watched* watched(const Target& target);
    SimulationPanel::Badge badgeOf(const Watched& container) const;
    void refreshPanel();
    bool canBake(const Target& target) const;
    bool puts(int port) const; // the container of the panel, SimulationGraph::isWired
    void join();

    SimulationPanel* panel_;
    SimulationStore& store_;
    Host host_;
    Timing timing_;
    QString session_; // the owner of bakes of a project without a file
    std::vector<Watched> watched_;
    QTimer timer_;
    QElapsedTimer clock_;
    Target target_;
    Target baking_;                   // shown while it runs
    std::uint64_t bakingIdentity_ = 0; // begun again when it changes; 0: not
    bool restarting_ = false;
    int done_ = 0;
    int total_ = 0;
    QString lastStatus_;
    std::thread thread_;
    std::atomic<bool> cancel_{false};
    bool running_ = false; // this thread only
    // What the panel shows: setTarget() comes with every move of the playhead.
    std::shared_ptr<const EffectStack> shownGraph_;
    Target shown_;
};
