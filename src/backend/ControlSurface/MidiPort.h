#pragma once

#include <QStringList>

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

// MIDI of the system (Windows: winmm, macOS: CoreMIDI): an input and an output.
class MidiPort {
public:
    // Short messages; a thread of the system, must not wait.
    using Handler = std::function<void(std::uint8_t status, std::uint8_t first, std::uint8_t second)>;

    static QStringList inputs();
    static QStringList outputs();
    // By name; an empty output: none. Null with `error`.
    static std::unique_ptr<MidiPort> open(const QString& input, const QString& output, Handler handler, QString* error);

    virtual ~MidiPort() = default;
    // One message, a system exclusive one as well.
    virtual void send(const std::vector<std::uint8_t>& message) = 0;
};
