#pragma once

#include "MackieProtocol.h"
#include "MidiPort.h"
#include "SurfaceDevice.h"

#include <mutex>

// A Mackie Control (or a surface that speaks like one) at a MIDI connection.
class MackieSurface final : public SurfaceDevice {
public:
    // Null with `error`.
    static std::unique_ptr<MackieSurface> open(const QString& input, const QString& output, EventHandler handler, QString* error);

    QString name() const override { return name_; }
    QString status() const override { return QStringLiteral("Connected: %1").arg(name_); }
    void show(const SurfaceState& state) override;

private:
    MackieSurface(QString name, EventHandler handler) : name_(std::move(name)), handler_(std::move(handler)) {}

    QString name_;
    EventHandler handler_;
    std::mutex mutex_; // protocol_: held for the few steps of a message
    MackieProtocol protocol_;
    std::unique_ptr<MidiPort> port_; // last: closed first
};
