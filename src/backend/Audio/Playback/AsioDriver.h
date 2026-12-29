#pragma once

// The binary interface of ASIO drivers on 64-bit Windows, written down here
// from its public behaviour: no header of the ASIO SDK is used or needed.
// Every driver is a COM object with these methods, listed in the registry
// under HKEY_LOCAL_MACHINE\SOFTWARE\ASIO with its class id. Internal to
// backend/Audio/Playback (and the driver of the tests).
//
// ASIO is a trademark and software of Steinberg Media Technologies GmbH.

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <unknwn.h>

#include <QString>

#include <vector>

namespace asio {

static_assert(sizeof(void*) == 8, "32-bit drivers have another calling convention");

constexpr long Ok = 0;

// How the samples of a channel are stored (little endian ones).
enum SampleType : long {
    Int16 = 16,
    Int24 = 17,
    Int32 = 18,
    Float32 = 19,
    Float64 = 20,
    Int32Low24 = 27 // 24 bits in the lower three of four bytes
};

// What a driver asks or tells its host.
enum Message : long {
    IsSupported = 1, // value: another of these
    EngineVersion = 2,
    ResetRequest = 3, // the driver has to be opened again (its settings changed)
    LatenciesChanged = 6
};

#pragma pack(push, 4)
struct BufferInfo {
    long isInput;
    long channel;
    void* buffers[2]; // filled in by the driver
};
struct ChannelInfo {
    long channel; // asked for, as isInput
    long isInput;
    long isActive;
    long group;
    long type;
    char name[32];
};
struct Callbacks {
    void (*bufferSwitch)(long index, long processNow);
    void (*sampleRateChanged)(double rate);
    long (*message)(long selector, long value, void* data, double* option);
    void* (*bufferSwitchTimeInfo)(void* time, long index, long processNow);
};
#pragma pack(pop)

struct Driver : IUnknown {
    virtual long STDMETHODCALLTYPE init(void* window) = 0; // 1: works
    virtual void STDMETHODCALLTYPE driverName(char* name) = 0;
    virtual long STDMETHODCALLTYPE driverVersion() = 0;
    virtual void STDMETHODCALLTYPE errorMessage(char* text) = 0; // up to 124 bytes
    virtual long STDMETHODCALLTYPE start() = 0;
    virtual long STDMETHODCALLTYPE stop() = 0;
    virtual long STDMETHODCALLTYPE channels(long* inputs, long* outputs) = 0;
    virtual long STDMETHODCALLTYPE latencies(long* input, long* output) = 0;
    virtual long STDMETHODCALLTYPE bufferSize(long* least, long* most, long* preferred, long* step) = 0;
    virtual long STDMETHODCALLTYPE canSampleRate(double rate) = 0;
    virtual long STDMETHODCALLTYPE sampleRate(double* rate) = 0;
    virtual long STDMETHODCALLTYPE setSampleRate(double rate) = 0;
    virtual long STDMETHODCALLTYPE clockSources(void* sources, long* count) = 0;
    virtual long STDMETHODCALLTYPE setClockSource(long index) = 0;
    virtual long STDMETHODCALLTYPE samplePosition(void* position, void* time) = 0;
    virtual long STDMETHODCALLTYPE channelInfo(ChannelInfo* info) = 0;
    virtual long STDMETHODCALLTYPE createBuffers(BufferInfo* infos, long count, long frames,
                                                 Callbacks* callbacks) = 0;
    virtual long STDMETHODCALLTYPE disposeBuffers() = 0;
    virtual long STDMETHODCALLTYPE controlPanel() = 0;
    virtual long STDMETHODCALLTYPE future(long selector, void* data) = 0;
    virtual long STDMETHODCALLTYPE outputReady() = 0;
};

// Where the drivers come from: the registry, or a test.
class Drivers {
public:
    struct Entry {
        QString id; // class id
        QString name;
    };
    virtual ~Drivers() = default;
    virtual std::vector<Entry> list() const = 0;
    // With a reference for the caller; null: cannot be loaded. The calling
    // thread is a single-threaded COM apartment and stays the only one that
    // uses the driver.
    virtual Driver* load(const QString& id) const = 0;
};

} // namespace asio
