// DirectOutput on Windows: WASAPI in exclusive mode, driven by the event of the
// device. Compiled on Windows only.

#include "DirectBackends.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <initguid.h>
#include <audioclient.h>
#include <avrt.h>
#include <functiondiscoverykeys_devpkey.h>
#include <mmdeviceapi.h>

#include <QLoggingCategory>
#include <QObject>

#include <future>
#include <thread>
#include <utility>

namespace {

Q_LOGGING_CATEGORY(lcDirect, "fx.audio.direct")

// Longer than the usual 10 ms: a mix of many tracks has time for a hiccup,
// and seeking still feels immediate.
constexpr REFERENCE_TIME PreferredPeriod = 20 * 10000; // 100 ns
constexpr DWORD DeviceTimeoutMs = 2000;

// Reference to a COM object.
template<typename Interface>
class Com {
public:
    Com() = default;
    ~Com() { reset(); }
    Com(const Com&) = delete;
    Com& operator=(const Com&) = delete;
    void reset() {
        if (object_) {
            object_->Release();
            object_ = nullptr;
        }
    }
    Interface** put() {
        reset();
        return &object_;
    }
    void** putVoid() { return reinterpret_cast<void**>(put()); }
    Interface* operator->() const { return object_; }
    explicit operator bool() const { return object_ != nullptr; }

private:
    Interface* object_ = nullptr;
};

// COM for the current thread, whichever kind it already has.
class Apartment {
public:
    Apartment() : entered_(SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) {}
    ~Apartment() {
        if (entered_) {
            CoUninitialize();
        }
    }
    Apartment(const Apartment&) = delete;
    Apartment& operator=(const Apartment&) = delete;

private:
    bool entered_;
};

struct Handle {
    HANDLE value = nullptr;
    ~Handle() {
        if (value) {
            CloseHandle(value);
        }
    }
};

bool openClient(const QString& id, Com<IAudioClient>* client) {
    Com<IMMDeviceEnumerator> enumerator;
    Com<IMMDevice> device;
    return SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                      __uuidof(IMMDeviceEnumerator), enumerator.putVoid())) &&
           SUCCEEDED(enumerator->GetDevice(reinterpret_cast<const wchar_t*>(id.utf16()), device.put())) &&
           SUCCEEDED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, client->putVoid()));
}

WAVEFORMATEXTENSIBLE waveFormat(const DirectOutput::Format& format) {
    const int bytes = DirectOutput::sampleBytes(format.type);
    // KSDATAFORMAT_SUBTYPE_PCM and _IEEE_FLOAT differ in the first number.
    const GUID subFormat{format.type == DirectOutput::SampleType::Float32 ? 3UL : 1UL, 0x0000, 0x0010,
                         {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};
    WAVEFORMATEXTENSIBLE wave{};
    wave.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    wave.Format.nChannels = static_cast<WORD>(format.channels);
    wave.Format.nSamplesPerSec = static_cast<DWORD>(format.sampleRate);
    wave.Format.wBitsPerSample = static_cast<WORD>(bytes * 8);
    wave.Format.nBlockAlign = static_cast<WORD>(format.channels * bytes);
    wave.Format.nAvgBytesPerSec = wave.Format.nSamplesPerSec * wave.Format.nBlockAlign;
    wave.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
    wave.Samples.wValidBitsPerSample =
        format.type == DirectOutput::SampleType::Int24In32 ? 24 : wave.Format.wBitsPerSample;
    wave.dwChannelMask = format.speakerMask;
    wave.SubFormat = subFormat;
    return wave;
}

QString failure(const char* step, HRESULT result) {
    if (result == AUDCLNT_E_DEVICE_IN_USE) {
        return QObject::tr("another program uses the device");
    }
    if (result == AUDCLNT_E_EXCLUSIVE_MODE_NOT_ALLOWED) {
        return QObject::tr("Windows does not allow exclusive use of the device");
    }
    if (result == AUDCLNT_E_DEVICE_INVALIDATED) {
        return QObject::tr("the device was removed");
    }
    return QStringLiteral("%1, 0x%2").arg(QLatin1String(step))
        .arg(static_cast<quint32>(result), 8, 16, QLatin1Char('0'));
}

class WasapiOutput final : public DirectOutput {
public:
    ~WasapiOutput() override { stop(); }

    std::vector<Device> devices() const override {
        const Apartment apartment;
        std::vector<Device> result;
        Com<IMMDeviceEnumerator> enumerator;
        Com<IMMDeviceCollection> collection;
        UINT count = 0;
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                    __uuidof(IMMDeviceEnumerator), enumerator.putVoid())) ||
            FAILED(enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, collection.put())) ||
            FAILED(collection->GetCount(&count))) {
            return result;
        }
        for (UINT index = 0; index < count; ++index) {
            Com<IMMDevice> device;
            Com<IPropertyStore> properties;
            LPWSTR id = nullptr;
            if (FAILED(collection->Item(index, device.put())) || FAILED(device->GetId(&id))) {
                continue;
            }
            Device found{QString::fromWCharArray(id), {}};
            CoTaskMemFree(id);
            PROPVARIANT name;
            PropVariantInit(&name);
            if (SUCCEEDED(device->OpenPropertyStore(STGM_READ, properties.put())) &&
                SUCCEEDED(properties->GetValue(PKEY_Device_FriendlyName, &name)) && name.vt == VT_LPWSTR) {
                found.name = QString::fromWCharArray(name.pwszVal);
            }
            PropVariantClear(&name);
            result.push_back(found.name.isEmpty() ? Device{found.id, found.id} : found);
        }
        return result;
    }

    std::vector<QString> outputs(const QString& device) const override {
        const Apartment apartment;
        Com<IAudioClient> client;
        std::vector<QString> names;
        if (!openClient(device, &client)) {
            return names;
        }
        // Exclusive mode has fixed numbers of channels: the largest counts.
        int most = 0;
        for (const Format& format : candidates(2, 0)) {
            const WAVEFORMATEXTENSIBLE wave = waveFormat(format);
            if (format.channels > most &&
                client->IsFormatSupported(AUDCLNT_SHAREMODE_EXCLUSIVE, &wave.Format, nullptr) == S_OK) {
                most = format.channels;
            }
        }
        for (int output = 1; output <= most; ++output) {
            names.push_back(QObject::tr("Output %1").arg(output));
        }
        return names;
    }

    std::optional<Format> findFormat(const QString& device, int channels,
                                     std::uint32_t speakerMask) const override {
        const Apartment apartment;
        Com<IAudioClient> client;
        if (!openClient(device, &client)) {
            return std::nullopt;
        }
        for (const Format& format : candidates(channels, speakerMask)) {
            const WAVEFORMATEXTENSIBLE wave = waveFormat(format);
            if (client->IsFormatSupported(AUDCLNT_SHAREMODE_EXCLUSIVE, &wave.Format, nullptr) == S_OK) {
                return format;
            }
        }
        return std::nullopt;
    }

    bool start(const QString& device, const Format& format, const std::vector<int>& routing, Callbacks callbacks,
               QString* error) override {
        stop();
        stop_.value = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        std::promise<QString> opened;
        std::future<QString> result = opened.get_future();
        thread_ = std::thread([this, device, format, routing, callbacks = std::move(callbacks),
                               &opened]() mutable {
            run(device, format, routing, callbacks, opened);
        });
        *error = result.get();
        if (!error->isEmpty()) {
            stop();
            return false;
        }
        return true;
    }

    void stop() override {
        if (thread_.joinable()) {
            SetEvent(stop_.value);
            thread_.join();
        }
        if (stop_.value) {
            CloseHandle(stop_.value);
            stop_.value = nullptr;
        }
    }

private:
    // The device thread. `opened` gets an empty string, or why it failed; it
    // is not touched after that.
    void run(const QString& device, const Format& format, const std::vector<int>& routing, const Callbacks& callbacks,
             std::promise<QString>& opened) {
        const Apartment apartment;
        const Handle due{CreateEventW(nullptr, FALSE, FALSE, nullptr)};
        const WAVEFORMATEXTENSIBLE wave = waveFormat(format);
        Com<IAudioClient> client;
        REFERENCE_TIME usual = 0;
        REFERENCE_TIME shortest = 0;
        if (!openClient(device, &client) || FAILED(client->GetDevicePeriod(&usual, &shortest))) {
            opened.set_value(QObject::tr("the device is not there"));
            return;
        }
        const auto initialize = [&](REFERENCE_TIME period) {
            return client->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                      period, period, &wave.Format, nullptr);
        };
        HRESULT result = initialize(std::max(usual, PreferredPeriod));
        UINT32 frames = 0;
        if (result == AUDCLNT_E_BUFFER_SIZE_NOT_ALIGNED && SUCCEEDED(client->GetBufferSize(&frames))) {
            // The device says which size fits; it takes a new client to ask again.
            const auto period = static_cast<REFERENCE_TIME>(
                10000.0 * 1000.0 / format.sampleRate * frames + 0.5);
            result = openClient(device, &client) ? initialize(period) : E_FAIL;
        } else if (result == AUDCLNT_E_INVALID_DEVICE_PERIOD || result == E_INVALIDARG) {
            result = openClient(device, &client) ? initialize(usual) : E_FAIL;
        }
        Com<IAudioRenderClient> buffer;
        Com<IAudioClock> clock;
        UINT64 frequency = 0;
        const char* step = "Initialize";
        const auto next = [&](const char* name, HRESULT outcome) {
            step = name;
            result = outcome;
            return SUCCEEDED(result);
        };
        const bool ready =
            SUCCEEDED(result) && next("GetBufferSize", client->GetBufferSize(&frames)) &&
            next("SetEventHandle", client->SetEventHandle(due.value)) &&
            next("RenderClient", client->GetService(__uuidof(IAudioRenderClient), buffer.putVoid())) &&
            next("Clock", client->GetService(__uuidof(IAudioClock), clock.putVoid())) &&
            next("Frequency", clock->GetFrequency(&frequency));
        if (!ready || frequency == 0) {
            opened.set_value(failure(step, result));
            return;
        }
        // All memory of the loop.
        std::vector<float> mix(static_cast<std::size_t>(frames) * routing.size());
        qint64 written = 0;
        const auto fill = [&] {
            BYTE* data = nullptr;
            if (!next("GetBuffer", buffer->GetBuffer(frames, &data))) {
                return false;
            }
            callbacks.render(mix.data(), static_cast<int>(frames));
            writeSamples(mix.data(), routing, static_cast<int>(frames), format,
                         reinterpret_cast<std::byte*>(data));
            written += frames;
            return next("ReleaseBuffer", buffer->ReleaseBuffer(frames, 0));
        };
        DWORD task = 0;
        const HANDLE priority = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task);
        // The first buffer has to be there before the device starts.
        const bool running = fill() && next("Start", client->Start());
        opened.set_value(running ? QString() : failure(step, result));
        if (running) {
            qCInfo(lcDirect) << "exclusive:" << format.channels << "channels," << format.sampleRate
                             << "Hz," << sampleBytes(format.type) * 8 << "bit," << frames
                             << "frames per period";
            const HANDLE events[] = {stop_.value, due.value};
            bool alive = true;
            while (alive) {
                const DWORD woken = WaitForMultipleObjects(2, events, FALSE, DeviceTimeoutMs);
                if (woken == WAIT_OBJECT_0) {
                    break;
                }
                if (woken != WAIT_OBJECT_0 + 1) {
                    callbacks.failed(QObject::tr("the device stopped"));
                    break;
                }
                alive = fill();
                UINT64 position = 0;
                if (alive && next("GetPosition", clock->GetPosition(&position, nullptr))) {
                    const double seconds = static_cast<double>(position) / static_cast<double>(frequency);
                    const auto played = static_cast<qint64>(seconds * format.sampleRate);
                    callbacks.position(static_cast<qint64>(seconds * 1e6), std::max<qint64>(0, written - played));
                }
                if (!alive) {
                    callbacks.failed(failure(step, result));
                }
            }
            client->Stop();
        }
        if (priority) {
            AvRevertMmThreadCharacteristics(priority);
        }
    }

    std::thread thread_;
    Handle stop_;
};

} // namespace

std::unique_ptr<DirectOutput> createWasapiOutput() {
    return std::make_unique<WasapiOutput>();
}
