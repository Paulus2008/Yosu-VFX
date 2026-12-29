#include "MidiPort.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
// after windows.h
#include <mmeapi.h>
#elif defined(__APPLE__)
#include <CoreMIDI/CoreMIDI.h>
#endif

#if defined(_WIN32)

namespace {

class WindowsPort final : public MidiPort {
public:
    explicit WindowsPort(Handler handler) : handler_(std::move(handler)) {}
    ~WindowsPort() override {
        if (in_) {
            midiInStop(in_);
            midiInClose(in_); // no call after it
        }
        if (out_) {
            midiOutReset(out_);
            midiOutClose(out_);
        }
    }

    bool open(const QString& input, const QString& output, QString* error) {
        const auto from = MidiPort::inputs().indexOf(input);
        const auto to = MidiPort::outputs().indexOf(output);
        if (from < 0 || (to < 0 && !output.isEmpty())) {
            *error = QStringLiteral("The MIDI device is not connected: %1").arg(from < 0 ? input : output);
            return false;
        }
        if (midiInOpen(&in_, static_cast<UINT>(from), reinterpret_cast<DWORD_PTR>(&WindowsPort::received), reinterpret_cast<DWORD_PTR>(this), CALLBACK_FUNCTION) != MMSYSERR_NOERROR) {
            in_ = nullptr;
            *error = QStringLiteral("Another program uses the MIDI input %1.").arg(input);
            return false;
        }
        if (to >= 0 && midiOutOpen(&out_, static_cast<UINT>(to), 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR) {
            out_ = nullptr;
            *error = QStringLiteral("Another program uses the MIDI output %1.").arg(output);
            return false;
        }
        midiInStart(in_);
        return true;
    }

    void send(const std::vector<std::uint8_t>& message) override {
        if (!out_ || message.empty()) {
            return;
        }
        if (message[0] != 0xF0) {
            DWORD packed = 0;
            for (std::size_t index = 0; index < std::min<std::size_t>(3, message.size()); ++index) {
                packed |= static_cast<DWORD>(message[index]) << (8 * index);
            }
            midiOutShortMsg(out_, packed);
            return;
        }
        // The memory has to stay until the driver is done with it: a few that take turns.
        Long& slot = longs_[next_];
        if (slot.header.dwFlags & MHDR_PREPARED) {
            if (!(slot.header.dwFlags & MHDR_DONE)) {
                return; // hopelessly behind; the next change writes it
            }
            midiOutUnprepareHeader(out_, &slot.header, sizeof(MIDIHDR));
        }
        next_ = (next_ + 1) % std::size(longs_);
        slot.bytes = message;
        slot.header = {};
        slot.header.lpData = reinterpret_cast<LPSTR>(slot.bytes.data());
        slot.header.dwBufferLength = slot.header.dwBytesRecorded = static_cast<DWORD>(slot.bytes.size());
        if (midiOutPrepareHeader(out_, &slot.header, sizeof(MIDIHDR)) == MMSYSERR_NOERROR) {
            midiOutLongMsg(out_, &slot.header, sizeof(MIDIHDR));
        }
    }

private:
    static void CALLBACK received(HMIDIIN, UINT message, DWORD_PTR self, DWORD_PTR first, DWORD_PTR) {
        if (message == MIM_DATA) {
            static_cast<WindowsPort*>(reinterpret_cast<void*>(self))
                ->handler_(static_cast<std::uint8_t>(first), static_cast<std::uint8_t>(first >> 8), static_cast<std::uint8_t>(first >> 16));
        }
    }

    struct Long {
        MIDIHDR header{};
        std::vector<std::uint8_t> bytes;
    };
    Handler handler_;
    HMIDIIN in_ = nullptr;
    HMIDIOUT out_ = nullptr;
    Long longs_[16];
    std::size_t next_ = 0;
};

} // namespace

QStringList MidiPort::inputs() {
    QStringList names;
    for (UINT device = 0; device < midiInGetNumDevs(); ++device) {
        MIDIINCAPSW about{};
        names.append(midiInGetDevCapsW(device, &about, sizeof(about)) == MMSYSERR_NOERROR ? QString::fromWCharArray(about.szPname) : QString());
    }
    return names;
}

QStringList MidiPort::outputs() {
    QStringList names;
    for (UINT device = 0; device < midiOutGetNumDevs(); ++device) {
        MIDIOUTCAPSW about{};
        names.append(midiOutGetDevCapsW(device, &about, sizeof(about)) == MMSYSERR_NOERROR ? QString::fromWCharArray(about.szPname) : QString());
    }
    return names;
}

std::unique_ptr<MidiPort> MidiPort::open(const QString& input, const QString& output, Handler handler, QString* error) {
    auto port = std::make_unique<WindowsPort>(std::move(handler));
    return port->open(input, output, error) ? std::move(port) : nullptr;
}

#elif defined(__APPLE__)

namespace {

QString nameOf(MIDIEndpointRef endpoint) {
    CFStringRef name = nullptr;
    MIDIObjectGetStringProperty(endpoint, kMIDIPropertyDisplayName, &name);
    const QString result = name ? QString::fromCFString(name) : QString();
    if (name) {
        CFRelease(name);
    }
    return result;
}

class MacPort final : public MidiPort {
public:
    explicit MacPort(Handler handler) : handler_(std::move(handler)) {}
    ~MacPort() override {
        if (client_) {
            MIDIClientDispose(client_); // its ports as well
        }
    }

    bool open(const QString& input, const QString& output, QString* error) {
        const auto from = MidiPort::inputs().indexOf(input);
        const auto to = MidiPort::outputs().indexOf(output);
        if (from < 0 || (to < 0 && !output.isEmpty())) {
            *error = QStringLiteral("The MIDI device is not connected: %1").arg(from < 0 ? input : output);
            return false;
        }
        if (MIDIClientCreate(CFSTR("Yosu VFX"), nullptr, nullptr, &client_) != noErr ||
            MIDIInputPortCreate(client_, CFSTR("In"), &MacPort::received, this, &in_) != noErr || MIDIOutputPortCreate(client_, CFSTR("Out"), &out_) != noErr ||
            MIDIPortConnectSource(in_, MIDIGetSource(static_cast<ItemCount>(from)), nullptr) != noErr) {
            *error = QStringLiteral("The MIDI device cannot be opened: %1").arg(input);
            return false;
        }
        target_ = to >= 0 ? MIDIGetDestination(static_cast<ItemCount>(to)) : 0;
        return true;
    }

    void send(const std::vector<std::uint8_t>& message) override {
        if (!target_ || message.empty() || message.size() > 256) {
            return;
        }
        Byte memory[512];
        auto* list = reinterpret_cast<MIDIPacketList*>(memory);
        MIDIPacket* packet = MIDIPacketListInit(list);
        if (MIDIPacketListAdd(list, sizeof(memory), packet, 0, message.size(), message.data())) {
            MIDISend(out_, target_, list);
        }
    }

private:
    static void received(const MIDIPacketList* list, void* self, void*) {
        auto* port = static_cast<MacPort*>(self);
        const MIDIPacket* packet = &list->packet[0];
        for (UInt32 index = 0; index < list->numPackets; ++index, packet = MIDIPacketNext(packet)) {
            for (UInt16 at = 0; at < packet->length;) {
                const std::uint8_t status = packet->data[at];
                if (status < 0x80 || status >= 0xF0) {
                    ++at; // inside a system message
                    continue;
                }
                const int size = (status & 0xF0) == 0xC0 || (status & 0xF0) == 0xD0 ? 2 : 3;
                if (at + size > packet->length) {
                    break;
                }
                port->handler_(status, packet->data[at + 1], size == 3 ? packet->data[at + 2] : 0);
                at = static_cast<UInt16>(at + size);
            }
        }
    }

    Handler handler_;
    MIDIClientRef client_ = 0;
    MIDIPortRef in_ = 0;
    MIDIPortRef out_ = 0;
    MIDIEndpointRef target_ = 0;
};

} // namespace

QStringList MidiPort::inputs() {
    QStringList names;
    for (ItemCount index = 0; index < MIDIGetNumberOfSources(); ++index) {
        names.append(nameOf(MIDIGetSource(index)));
    }
    return names;
}

QStringList MidiPort::outputs() {
    QStringList names;
    for (ItemCount index = 0; index < MIDIGetNumberOfDestinations(); ++index) {
        names.append(nameOf(MIDIGetDestination(index)));
    }
    return names;
}

std::unique_ptr<MidiPort> MidiPort::open(const QString& input, const QString& output, Handler handler, QString* error) {
    auto port = std::make_unique<MacPort>(std::move(handler));
    return port->open(input, output, error) ? std::move(port) : nullptr;
}

#else

QStringList MidiPort::inputs() { return {}; }
QStringList MidiPort::outputs() { return {}; }
std::unique_ptr<MidiPort> MidiPort::open(const QString&, const QString&, Handler, QString* error) {
    *error = QStringLiteral("There is no MIDI on this system.");
    return nullptr;
}

#endif
