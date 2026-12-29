#pragma once

#include "backend/ControlSurface/SurfaceDevice.h"
#include "backend/ControlSurface/SurfaceInbox.h"

#include <QObject>
#include <QTimer>

// The connected control surfaces: a Mackie Control over MIDI and the Tangent Hub.
// Their events arrive at the host on the GUI thread, bundled; what the host says is
// shown on them, ten times a second and only what changed.
class ControlSurfaces final : public QObject {
public:
    struct Host {
        std::function<void(const std::vector<SurfaceEvent>&)> apply;
        std::function<SurfaceState()> state;
    };
    struct Setup {
        QString midiInput; // empty: none
        QString midiOutput;
        bool tangent = false;

        static Setup load();
        void save() const;
    };

    explicit ControlSurfaces(Host host, QObject* parent = nullptr);
    ~ControlSurfaces() override;

    void connectTo(const Setup& setup);
    const Setup& setup() const noexcept { return setup_; }
    QStringList status() const;

private:
    struct Connection {
        std::shared_ptr<SurfaceInbox> inbox;
        std::unique_ptr<SurfaceDevice> device; // closed first
    };
    std::shared_ptr<SurfaceInbox> makeInbox();
    void take();
    void show();

    Host host_;
    Setup setup_;
    QString midiFailure_;
    QTimer timer_;
    std::vector<Connection> connections_;
};
