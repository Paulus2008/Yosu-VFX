// DirectOutput and AudioInput through ASIO drivers. Compiled on Windows only.
//
// Drivers are apartment-bound COM objects and there is one stream per process
// (their callbacks have no context). So one control thread loads, opens and
// closes them; the methods of AsioOutput hand it their work and wait, but no
// longer than `patience`: a driver that hangs costs the ASIO output, not the
// program. Samples are asked for by a thread of the driver.
//
// Recording: what is to be captured is known to the whole process (Capture).
// A stream that plays on the device takes its inputs along; while none plays,
// AsioInput runs one without outputs and gives way when one is started.

#include "AsioDriver.h"
#include "DirectBackends.h"

#include "backend/Audio/Record/AudioInput.h"

#include <QLoggingCategory>
#include <QObject>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <deque>
#include <future>
#include <map>
#include <mutex>
#include <thread>
#include <utility>

namespace {

Q_LOGGING_CATEGORY(lcAsio, "fx.audio.asio")

constexpr DWORD WatchMs = 500;     // how often a running stream is looked after
constexpr int SilentWatches = 6;   // so often without a callback: it is gone

using Format = DirectOutput::Format;

// --- Drivers of this machine -----------------------------------------------------

class InstalledDrivers final : public asio::Drivers {
public:
    std::vector<Entry> list() const override {
        std::vector<Entry> result;
        HKEY root = nullptr;
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\ASIO", 0, KEY_READ, &root) != ERROR_SUCCESS) {
            return result;
        }
        wchar_t key[256];
        for (DWORD index = 0;; ++index) {
            DWORD length = 256;
            if (RegEnumKeyExW(root, index, key, &length, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) {
                break;
            }
            const auto text = [&](const wchar_t* value) {
                wchar_t data[256] = L"";
                DWORD bytes = sizeof(data);
                const bool read = RegGetValueW(root, key, value, RRF_RT_REG_SZ, nullptr, data, &bytes) == ERROR_SUCCESS;
                return read ? QString::fromWCharArray(data) : QString();
            };
            const QString id = text(L"CLSID");
            const QString name = text(L"Description");
            if (!id.isEmpty()) {
                result.push_back({id, name.isEmpty() ? QString::fromWCharArray(key) : name});
            }
        }
        RegCloseKey(root);
        return result;
    }

    asio::Driver* load(const QString& id) const override {
        CLSID classId;
        void* driver = nullptr;
        // Drivers answer to their class id instead of an interface id.
        if (FAILED(CLSIDFromString(reinterpret_cast<const wchar_t*>(id.utf16()), &classId)) ||
            FAILED(CoCreateInstance(classId, nullptr, CLSCTX_INPROC_SERVER, classId, &driver))) {
            return nullptr;
        }
        return static_cast<asio::Driver*>(driver);
    }
};

// A loaded and initialised driver, for the scope of its owner.
class LoadedDriver {
public:
    LoadedDriver(const asio::Drivers& drivers, const QString& id) : driver_(drivers.load(id)) {
        if (!driver_) {
            error_ = QObject::tr("the ASIO driver cannot be loaded");
        } else if (driver_->init(GetDesktopWindow()) != 1) {
            error_ = lastError();
        }
    }
    ~LoadedDriver() {
        if (driver_) {
            driver_->Release();
        }
    }
    LoadedDriver(const LoadedDriver&) = delete;
    LoadedDriver& operator=(const LoadedDriver&) = delete;

    asio::Driver* operator->() const { return driver_; }
    QString error() const { return error_; } // empty: it works
    QString lastError() const {
        char text[256] = "";
        driver_->errorMessage(text);
        text[255] = 0;
        return text[0] ? QString::fromLocal8Bit(text) : QObject::tr("the ASIO driver reports an error");
    }

private:
    asio::Driver* driver_;
    QString error_;
};

std::optional<DirectOutput::SampleType> sampleTypeOf(long type) {
    using Type = DirectOutput::SampleType;
    switch (type) {
    case asio::Int16: return Type::Int16;
    case asio::Int24: return Type::Int24;
    case asio::Int32: return Type::Int32;
    case asio::Float32: return Type::Float32;
    case asio::Float64: return Type::Float64;
    case asio::Int32Low24: return Type::Int24Low32;
    default: return std::nullopt; // big endian, DSD
    }
}

// What a driver offers.
struct Offer {
    std::vector<QString> outputs;
    std::vector<QString> inputs;
    int sampleRate = 0; // 0: none that can be used
    std::optional<DirectOutput::SampleType> type;
};

Offer offerOf(const asio::Drivers& drivers, const QString& id) {
    Offer offer;
    const LoadedDriver driver(drivers, id);
    if (!driver.error().isEmpty()) {
        qCWarning(lcAsio) << "not usable:" << driver.error();
        return offer;
    }
    long inputs = 0;
    long outputs = 0;
    if (driver->channels(&inputs, &outputs) != asio::Ok) {
        return offer;
    }
    for (const long isInput : {0L, 1L}) {
        for (long channel = 0; channel < (isInput != 0 ? inputs : outputs); ++channel) {
            asio::ChannelInfo info{channel, isInput, 0, 0, 0, ""};
            const bool known = driver->channelInfo(&info) == asio::Ok;
            info.name[31] = 0;
            (isInput != 0 ? offer.inputs : offer.outputs)
                .push_back(known ? QString::fromLocal8Bit(info.name).trimmed() : QString());
            if (isInput == 0 && channel == 0 && known) {
                offer.type = sampleTypeOf(info.type);
            }
        }
    }
    for (const int rate : {48000, 44100, 96000}) {
        if (driver->canSampleRate(rate) == asio::Ok) {
            offer.sampleRate = rate;
            break;
        }
    }
    return offer;
}

// --- What is recorded -------------------------------------------------------------

struct Capture {
    QString device;
    std::vector<int> inputs;
    AudioInput::Callbacks callbacks;
    std::atomic<bool> active{true}; // off: nothing is delivered any more
};
// The one of the process. Streams look at it when they open their driver.
std::mutex captureMutex; // no audio thread takes it
std::shared_ptr<Capture> currentCapture;

std::shared_ptr<Capture> captureOn(const QString& device) {
    const std::lock_guard<std::mutex> lock(captureMutex);
    return currentCapture && currentCapture->device == device ? currentCapture : nullptr;
}

// --- The stream -------------------------------------------------------------------

class Stream;
// The callbacks of a driver find the stream here. `callbacksRunning` counts
// those that may hold it.
std::atomic<Stream*> activeStream{nullptr};
std::atomic<int> callbacksRunning{0};

// One playing driver. Built, looked after and destroyed on the control thread.
class Stream {
public:
    Stream(const asio::Drivers& drivers, const QString& id, const Format& format, std::vector<int> routing,
           DirectOutput::Callbacks callbacks, HANDLE wake, const std::atomic<bool>& givenUp)
        : drivers_(drivers), id_(id), format_(format), routing_(std::move(routing)),
          callbacks_(std::move(callbacks)), wake_(wake), givenUp_(givenUp) {
        error_ = open();
    }
    ~Stream() { close(); }
    Stream(const Stream&) = delete;
    Stream& operator=(const Stream&) = delete;

    QString error() const { return error_; }

    // Any thread, for the stream that runs, if it is on `device`: opens it again,
    // with the inputs that are wanted now.
    static bool reopen(const QString& device) {
        bool found = false;
        withStream([&](Stream& stream) {
            if (stream.id_ == device) {
                found = true;
                stream.reset_.store(true);
                SetEvent(stream.wake_);
            }
        });
        return found;
    }

    // Now and then, and when `wake` was set: false when the stream has ended.
    bool lookAfter() {
        QString reason;
        const double rate = newRate_.exchange(0.0);
        const qint64 periods = periods_.load(std::memory_order_relaxed);
        silent_ = periods == seenPeriods_ ? silent_ + 1 : 0;
        seenPeriods_ = periods;
        if (rate > 0.0 && std::abs(rate - format_.sampleRate) > 1.0) {
            reason = QObject::tr("the device changed to %1 Hz").arg(rate);
        } else if (reset_.exchange(false)) {
            // Other settings in the panel of the driver: open it again, the
            // count of frames runs on.
            close();
            reason = open();
            silent_ = 0;
        } else if (silent_ >= SilentWatches) {
            reason = QObject::tr("the device stopped");
        }
        if (reason.isEmpty()) {
            return true;
        }
        close();
        callbacksRunning.fetch_add(1);
        if (!givenUp_) {
            callbacks_.failed(reason);
        }
        callbacksRunning.fetch_sub(1);
        return false;
    }

private:
    QString open() {
        driver_ = std::make_unique<LoadedDriver>(drivers_, id_);
        LoadedDriver& driver = *driver_;
        if (!driver.error().isEmpty()) {
            return driver.error();
        }
        double rate = 0.0;
        if ((driver->sampleRate(&rate) != asio::Ok || std::abs(rate - format_.sampleRate) > 1.0) &&
            driver->setSampleRate(format_.sampleRate) != asio::Ok) {
            return QObject::tr("the device does not run at %1 Hz").arg(format_.sampleRate);
        }
        long least = 0;
        long most = 0;
        long preferred = 0;
        long step = 0;
        if (driver->bufferSize(&least, &most, &preferred, &step) != asio::Ok || preferred <= 0) {
            return driver.lastError();
        }
        frames_ = static_cast<int>(preferred); // what the user set in the panel of the driver
        targets_.clear();
        std::vector<asio::BufferInfo> buffers;
        for (std::size_t channel = 0; channel < routing_.size(); ++channel) {
            if (routing_[channel] < 0) {
                continue;
            }
            asio::ChannelInfo info{routing_[channel], 0, 0, 0, 0, ""};
            const auto type = driver->channelInfo(&info) == asio::Ok ? sampleTypeOf(info.type) : std::nullopt;
            if (!type) {
                return QObject::tr("output %1 cannot be used").arg(routing_[channel] + 1);
            }
            buffers.push_back({0, routing_[channel], {nullptr, nullptr}});
            targets_.push_back({static_cast<int>(channel), *type, {nullptr, nullptr}});
        }
        mix_.assign(static_cast<std::size_t>(frames_) * routing_.size(), 0.0F);
        sources_.clear();
        capture_ = captureOn(id_);
        for (std::size_t input = 0; capture_ && input < capture_->inputs.size(); ++input) {
            asio::ChannelInfo info{capture_->inputs[input], 1, 0, 0, 0, ""};
            const auto type = driver->channelInfo(&info) == asio::Ok ? sampleTypeOf(info.type) : std::nullopt;
            if (!type) {
                if (routing_.empty()) {
                    return QObject::tr("input %1 cannot be used").arg(capture_->inputs[input] + 1);
                }
                capture_.reset(); // the output goes on without
                sources_.clear();
                buffers.resize(targets_.size());
                break;
            }
            buffers.push_back({1, capture_->inputs[input], {nullptr, nullptr}});
            sources_.push_back({static_cast<int>(input), *type, {nullptr, nullptr}});
        }
        captured_.assign(static_cast<std::size_t>(frames_) * sources_.size(), 0.0F);
        static asio::Callbacks hooks{
            [](long index, long) { onBuffer(index); },
            [](double value) { withStream([value](Stream& stream) { stream.rateChanged(value); }); },
            [](long selector, long value, void*, double*) { return onMessage(selector, value); },
            [](void*, long index, long) -> void* {
                onBuffer(index);
                return nullptr;
            }};
        if (buffers.empty() ||
            driver->createBuffers(buffers.data(), static_cast<long>(buffers.size()), frames_, &hooks) != asio::Ok) {
            return buffers.empty() ? QObject::tr("no output is chosen") : driver.lastError();
        }
        hasBuffers_ = true;
        for (std::size_t index = 0; index < sources_.size(); ++index) {
            for (std::size_t half = 0; half < 2; ++half) {
                sources_[index].buffers[half] = static_cast<std::byte*>(buffers[targets_.size() + index].buffers[half]);
            }
        }
        for (std::size_t index = 0; index < targets_.size(); ++index) {
            for (std::size_t half = 0; half < 2; ++half) {
                targets_[index].buffers[half] = static_cast<std::byte*>(buffers[index].buffers[half]);
                std::memset(targets_[index].buffers[half], 0,
                            static_cast<std::size_t>(frames_ * DirectOutput::sampleBytes(targets_[index].type)));
            }
        }
        readLatency();
        needsReady_ = driver->outputReady() == asio::Ok;
        Stream* none = nullptr;
        if (!activeStream.compare_exchange_strong(none, this)) {
            return QObject::tr("another ASIO output is playing");
        }
        if (driver->start() != asio::Ok) {
            return driver.lastError();
        }
        started_ = true;
        qCInfo(lcAsio) << "open:" << targets_.size() << "outputs," << format_.sampleRate << "Hz," << frames_
                       << "frames per period," << latency_.load() << "frames of latency";
        return {};
    }

    void close() {
        if (!driver_) {
            return;
        }
        if (started_) {
            (*driver_)->stop();
            started_ = false;
        }
        // Nobody gets the stream any more; who has it finishes first.
        Stream* self = this;
        activeStream.compare_exchange_strong(self, nullptr);
        while (callbacksRunning.load() > 0) {
            Sleep(1);
        }
        if (hasBuffers_) {
            (*driver_)->disposeBuffers();
            hasBuffers_ = false;
        }
        driver_.reset();
    }

    void readLatency() {
        long input = 0;
        long output = 0;
        latency_.store((*driver_)->latencies(&input, &output) == asio::Ok ? std::max(0L, output) : 2L * frames_);
    }

    // --- Threads of the driver ---

    template<typename Work>
    static void withStream(const Work& work) {
        callbacksRunning.fetch_add(1);
        Stream* const stream = activeStream.load();
        if (stream && !stream->givenUp_) {
            work(*stream);
        }
        callbacksRunning.fetch_sub(1);
    }

    static void onBuffer(long index) {
        withStream([index](Stream& stream) { stream.fill(index == 0 ? 0 : 1); });
    }

    static long onMessage(long selector, long value) {
        switch (selector) {
        case asio::IsSupported:
            return value == asio::EngineVersion || value == asio::ResetRequest || value == asio::LatenciesChanged;
        case asio::EngineVersion: return 2;
        case asio::ResetRequest:
            withStream([](Stream& stream) {
                stream.reset_.store(true);
                SetEvent(stream.wake_);
            });
            return 1;
        case asio::LatenciesChanged:
            withStream([](Stream& stream) { stream.readLatency(); });
            return 1;
        default: return 0;
        }
    }

    void rateChanged(double rate) {
        newRate_.store(rate);
        SetEvent(wake_);
    }

    void fill(std::size_t half) {
        if (capture_ && capture_->active.load()) {
            const int inputs = static_cast<int>(sources_.size());
            for (const Target& source : sources_) {
                DirectOutput::readChannel(source.buffers[half], DirectOutput::sampleBytes(source.type), frames_,
                                          source.type, captured_.data() + source.channel, inputs);
            }
            capture_->callbacks.captured(captured_.data(), frames_);
        }
        if (routing_.empty()) { // recording only
            periods_.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        const int channels = static_cast<int>(routing_.size());
        callbacks_.render(mix_.data(), frames_);
        for (const Target& target : targets_) {
            DirectOutput::writeChannel(mix_.data() + target.channel, channels, frames_, target.type,
                                       target.buffers[half], DirectOutput::sampleBytes(target.type));
        }
        if (needsReady_) {
            (*driver_)->outputReady();
        }
        // What is asked for now is heard after the latency.
        const qint64 heard = std::max<qint64>(0, written_ - latency_.load(std::memory_order_relaxed));
        written_ += frames_;
        callbacks_.position(heard * 1000000 / format_.sampleRate, written_ - heard);
        periods_.fetch_add(1, std::memory_order_relaxed);
    }

    struct Target {
        int channel; // of the mix, or of what is captured
        DirectOutput::SampleType type;
        std::byte* buffers[2];
    };

    const asio::Drivers& drivers_;
    const QString id_;
    const Format format_;
    const std::vector<int> routing_;
    const DirectOutput::Callbacks callbacks_;
    const HANDLE wake_;
    const std::atomic<bool>& givenUp_; // the callbacks may be gone
    std::unique_ptr<LoadedDriver> driver_;
    QString error_;
    int frames_ = 0;
    std::vector<Target> targets_;
    std::vector<float> mix_;
    std::shared_ptr<Capture> capture_; // null: nothing is recorded here
    std::vector<Target> sources_;
    std::vector<float> captured_;
    qint64 written_ = 0;
    bool hasBuffers_ = false;
    bool started_ = false;
    bool needsReady_ = false;
    std::atomic<long> latency_{0};
    std::atomic<qint64> periods_{0};
    std::atomic<bool> reset_{false};
    std::atomic<double> newRate_{0.0};
    qint64 seenPeriods_ = -1;
    int silent_ = 0;
};

// --- The control thread --------------------------------------------------------------

// What the control thread shares with its owner. Lives as long as either: a
// thread that hangs in a driver is left behind.
struct Control {
    explicit Control(std::shared_ptr<const asio::Drivers> from)
        : drivers(std::move(from)), wake(CreateEventW(nullptr, FALSE, FALSE, nullptr)) {}
    ~Control() { CloseHandle(wake); }

    const std::shared_ptr<const asio::Drivers> drivers;
    const HANDLE wake;
    std::mutex mutex; // of `work`; no audio thread takes it
    std::deque<std::function<void()>> work;
    bool quit = false;
    std::atomic<bool> givenUp{false}; // the owner does not wait any more
    std::unique_ptr<Stream> stream; // control thread only
};

void runControl(const std::shared_ptr<Control>& control) {
    const bool entered = SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED));
    for (bool quit = false; !quit;) {
        // Drivers have windows and timers of their own: their messages count.
        MsgWaitForMultipleObjects(1, &control->wake, FALSE, control->stream ? WatchMs : INFINITE, QS_ALLINPUT);
        MSG message;
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        std::deque<std::function<void()>> work;
        {
            const std::lock_guard<std::mutex> lock(control->mutex);
            work.swap(control->work);
            quit = control->quit;
        }
        for (const std::function<void()>& each : work) {
            each();
        }
        if (control->stream && (control->givenUp || !control->stream->lookAfter())) {
            control->stream.reset();
        }
    }
    control->stream.reset();
    if (entered) {
        CoUninitialize();
    }
}

// The control thread from outside, for one owner.
class Host {
public:
    Host(std::shared_ptr<const asio::Drivers> drivers, std::chrono::milliseconds patience)
        : control_(std::make_shared<Control>(std::move(drivers))), patience_(patience) {}

    ~Host() {
        if (!thread_.joinable()) {
            return;
        }
        ask<int>([](Control& control) {
            control.stream.reset();
            return 0;
        });
        {
            const std::lock_guard<std::mutex> lock(control_->mutex);
            control_->quit = true;
        }
        SetEvent(control_->wake);
        control_->givenUp ? thread_.detach() : thread_.join();
    }

    template <typename Device>
    std::vector<Device> devices() const {
        std::vector<Device> result;
        for (const asio::Drivers::Entry& entry : control_->drivers->list()) {
            result.push_back({entry.id, QStringLiteral("ASIO: ") + entry.name});
        }
        return result;
    }

    // Empty `routing`: records only.
    bool start(const QString& device, const Format& format, const std::vector<int>& routing,
               DirectOutput::Callbacks callbacks, QString* error) {
        const auto result = ask<QString>([=](Control& control) {
            control.stream.reset();
            auto stream = std::make_unique<Stream>(*control.drivers, device, format, routing, callbacks, control.wake,
                                                   control.givenUp);
            const QString failure = stream->error();
            if (failure.isEmpty()) {
                control.stream = std::move(stream);
            }
            return failure;
        });
        *error = result.value_or(QObject::tr("the ASIO driver does not answer"));
        playing_ = error->isEmpty() ? device : QString();
        return error->isEmpty();
    }

    void stop() {
        if (!playing_.isEmpty()) {
            playing_.clear();
            ask<int>([](Control& control) {
                control.stream.reset();
                return 0;
            });
        }
    }

    // Asks the driver, or remembers while it plays: many can be opened once.
    Offer offer(const QString& device) const {
        const auto known = offers_.find(device);
        if (device == playing_ && known != offers_.end()) {
            return known->second;
        }
        return offers_[device] = ask<Offer>([device](Control& control) {
                                     return offerOf(*control.drivers, device);
                                 }).value_or(Offer());
    }

private:
    // Runs `work` on the control thread and waits for its result; nullopt: the
    // driver hangs, and nothing is asked of it any more.
    template<typename Result, typename Work>
    std::optional<Result> ask(Work work) const {
        if (control_->givenUp) {
            return std::nullopt;
        }
        if (!thread_.joinable()) {
            thread_ = std::thread([control = control_] { runControl(control); });
        }
        auto promise = std::make_shared<std::promise<Result>>();
        std::future<Result> result = promise->get_future();
        {
            const std::lock_guard<std::mutex> lock(control_->mutex);
            // The queue belongs to `control`, which therefore outlives it.
            control_->work.push_back([promise, work, control = control_.get()] { promise->set_value(work(*control)); });
        }
        SetEvent(control_->wake);
        if (result.wait_for(patience_) != std::future_status::ready) {
            // Should it go on one day, it finds no one to play for.
            control_->givenUp = true;
            while (callbacksRunning.load() > 0) {
                Sleep(1);
            }
            qCWarning(lcAsio) << "the driver does not answer";
            return std::nullopt;
        }
        return result.get();
    }

    const std::shared_ptr<Control> control_;
    const std::chrono::milliseconds patience_;
    mutable std::thread thread_; // started when a driver is asked first
    mutable std::map<QString, Offer> offers_;
    QString playing_;
};

// Records through the stream that plays on the device, or through one of its
// own. GUI thread, as the outputs it takes turns with.
class AsioInput final : public AudioInput {
public:
    AsioInput(std::shared_ptr<const asio::Drivers> drivers, std::chrono::milliseconds patience)
        : host_(std::move(drivers), patience) {}
    ~AsioInput() override { stop(); }

    std::vector<Device> devices() const override { return host_.devices<Device>(); }
    std::vector<QString> inputs(const QString& device) const override { return offer(device).inputs; }

    int start(const QString& device, const std::vector<int>& inputs, Callbacks callbacks, QString* error) override {
        stop();
        const Offer found = offer(device);
        if (inputs.empty() || *std::max_element(inputs.begin(), inputs.end()) >= static_cast<int>(found.inputs.size()) ||
            found.sampleRate == 0) {
            *error = QObject::tr("the input is not there");
            return 0;
        }
        capture_ = std::make_shared<Capture>();
        capture_->device = device;
        capture_->inputs = inputs;
        capture_->callbacks = std::move(callbacks);
        rate_ = found.sampleRate;
        {
            const std::lock_guard<std::mutex> lock(captureMutex);
            if (currentCapture) {
                capture_.reset();
                *error = QObject::tr("another ASIO input is being recorded");
                return 0;
            }
            currentCapture = capture_;
        }
        running_ = this;
        if (!Stream::reopen(device) && !resume(error)) {
            stop();
            return 0;
        }
        return rate_;
    }

    void stop() override {
        if (!capture_) {
            return;
        }
        capture_->active.store(false);
        while (callbacksRunning.load() > 0) { // nobody delivers any more
            Sleep(1);
        }
        const QString device = capture_->device;
        {
            const std::lock_guard<std::mutex> lock(captureMutex);
            currentCapture.reset();
        }
        capture_.reset();
        running_ = nullptr;
        if (alone_) {
            alone_ = false;
            host_.stop();
        } else {
            Stream::reopen(device); // which goes on without the inputs
        }
    }

    // An output is about to start: the own stream makes room for it.
    static void yield() {
        if (running_ && running_->alone_) {
            running_->alone_ = false;
            running_->host_.stop();
        }
    }
    // An output has stopped, or did not start.
    static void proceed() {
        QString error;
        if (running_ && !running_->alone_ && !running_->resume(&error)) {
            running_->capture_->callbacks.failed(error);
        }
    }

private:
    Offer offer(const QString& device) const {
        // One driver, one client: what plays cannot be asked, but it was asked
        // before it did. A stream of our own is remembered by the host.
        const auto known = offers_.find(device);
        const Offer now = host_.offer(device);
        if (now.sampleRate == 0 && known != offers_.end()) {
            return known->second;
        }
        return offers_[device] = now;
    }

    bool resume(QString* error) {
        DirectOutput::Callbacks callbacks;
        callbacks.failed = capture_->callbacks.failed;
        Format format;
        format.sampleRate = rate_;
        alone_ = host_.start(capture_->device, format, {}, std::move(callbacks), error);
        return alone_;
    }

    inline static AsioInput* running_ = nullptr;
    Host host_;
    mutable std::map<QString, Offer> offers_;
    std::shared_ptr<Capture> capture_;
    int rate_ = 0;
    bool alone_ = false; // through a stream of its own
};

class AsioOutput final : public DirectOutput {
public:
    AsioOutput(std::shared_ptr<const asio::Drivers> drivers, std::chrono::milliseconds patience)
        : host_(std::move(drivers), patience) {}
    ~AsioOutput() override { stop(); }

    std::vector<Device> devices() const override { return host_.devices<Device>(); }
    std::vector<QString> outputs(const QString& device) const override { return host_.offer(device).outputs; }

    std::optional<Format> findFormat(const QString& device, int channels, std::uint32_t) const override {
        const Offer found = host_.offer(device);
        if (static_cast<int>(found.outputs.size()) < channels || found.sampleRate == 0 || !found.type) {
            return std::nullopt;
        }
        return Format{found.sampleRate, static_cast<int>(found.outputs.size()), *found.type, 0};
    }

    bool start(const QString& device, const Format& format, const std::vector<int>& routing, Callbacks callbacks,
               QString* error) override {
        AsioInput::yield();
        started_ = host_.start(device, format, routing, std::move(callbacks), error);
        if (!started_) {
            AsioInput::proceed();
        }
        return started_;
    }
    void stop() override {
        if (started_) {
            started_ = false;
            host_.stop();
            AsioInput::proceed();
        }
    }

private:
    Host host_;
    bool started_ = false;
};

} // namespace

std::unique_ptr<AudioInput> createAsioInput(std::shared_ptr<const asio::Drivers> drivers,
                                            std::chrono::milliseconds patience) {
    return std::make_unique<AsioInput>(drivers ? std::move(drivers) : std::make_shared<InstalledDrivers>(), patience);
}

std::unique_ptr<DirectOutput> createAsioOutput(std::shared_ptr<const asio::Drivers> drivers,
                                               std::chrono::milliseconds patience) {
    return std::make_unique<AsioOutput>(drivers ? std::move(drivers) : std::make_shared<InstalledDrivers>(),
                                        patience);
}
