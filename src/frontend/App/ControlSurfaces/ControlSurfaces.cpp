#include "ControlSurfaces.h"

#include "backend/ControlSurface/MackieSurface.h"
#include "backend/ControlSurface/TangentHub.h"

#include <QSettings>
#include <QStandardPaths>

ControlSurfaces::Setup ControlSurfaces::Setup::load() {
    const QSettings settings;
    return {settings.value(QStringLiteral("surfaces/midiInput")).toString(), settings.value(QStringLiteral("surfaces/midiOutput")).toString(),
            settings.value(QStringLiteral("surfaces/tangent"), false).toBool()};
}

void ControlSurfaces::Setup::save() const {
    QSettings settings;
    settings.setValue(QStringLiteral("surfaces/midiInput"), midiInput);
    settings.setValue(QStringLiteral("surfaces/midiOutput"), midiOutput);
    settings.setValue(QStringLiteral("surfaces/tangent"), tangent);
}

ControlSurfaces::ControlSurfaces(Host host, QObject* parent) : QObject(parent), host_(std::move(host)) {
    timer_.setInterval(100);
    connect(&timer_, &QTimer::timeout, this, [this] { show(); });
}

ControlSurfaces::~ControlSurfaces() {
    // No thread of a device calls after this.
    connections_.clear();
}

std::shared_ptr<SurfaceInbox> ControlSurfaces::makeInbox() {
    return std::make_shared<SurfaceInbox>([this] { QMetaObject::invokeMethod(this, [this] { take(); }, Qt::QueuedConnection); });
}

void ControlSurfaces::connectTo(const Setup& setup) {
    connections_.clear();
    midiFailure_.clear();
    setup_ = setup;
    const auto handler = [](const std::shared_ptr<SurfaceInbox>& inbox) { return [inbox](const SurfaceEvent& event) { inbox->put(event); }; };
    if (!setup.midiInput.isEmpty()) {
        Connection made{makeInbox(), nullptr};
        made.device = MackieSurface::open(setup.midiInput, setup.midiOutput, handler(made.inbox), &midiFailure_);
        if (made.device) {
            connections_.push_back(std::move(made));
        }
    }
    if (setup.tangent) {
        Connection made{makeInbox(), nullptr};
        made.device = std::make_unique<TangentHub>(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/Tangent"), handler(made.inbox));
        connections_.push_back(std::move(made));
    }
    connections_.empty() ? timer_.stop() : timer_.start();
}

QStringList ControlSurfaces::status() const {
    QStringList lines;
    if (!midiFailure_.isEmpty()) {
        lines.append(midiFailure_);
    }
    for (const Connection& connection : connections_) {
        lines.append(connection.device->status());
    }
    return lines;
}

void ControlSurfaces::take() {
    for (const Connection& connection : connections_) {
        const std::vector<SurfaceEvent> events = connection.inbox->take();
        if (!events.empty()) {
            host_.apply(events);
        }
    }
}

void ControlSurfaces::show() {
    const SurfaceState state = host_.state();
    for (const Connection& connection : connections_) {
        connection.device->show(state);
    }
}
