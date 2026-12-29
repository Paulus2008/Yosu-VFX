#include "AudioInput.h"

#include "backend/Audio/Playback/DirectBackends.h"

#include <QAudioDevice>
#include <QAudioSource>
#include <QIODevice>
#include <QMediaDevices>
#include <QObject>
#include <QThread>

#include <algorithm>
#include <utility>

namespace {

constexpr int BufferMs = 20;

// Takes what QAudioSource writes, on the thread of the source.
class CaptureDevice final : public QIODevice {
public:
    CaptureDevice(const QAudioFormat& format, std::vector<int> inputs, std::function<void(const float*, int)> captured)
        : format_(format), inputs_(std::move(inputs)), captured_(std::move(captured)), samples_(BlockFrames * inputs_.size()) {
        open(QIODevice::WriteOnly);
    }
    bool isSequential() const override { return true; }

protected:
    qint64 readData(char*, qint64) override { return -1; }
    qint64 writeData(const char* data, qint64 bytes) override {
        const int frameBytes = format_.bytesPerFrame();
        const int sampleBytes = format_.bytesPerSample();
        const auto frames = static_cast<int>(bytes / frameBytes);
        for (int done = 0; done < frames;) {
            const int count = std::min(frames - done, BlockFrames);
            float* out = samples_.data();
            for (int frame = 0; frame < count; ++frame) {
                const char* const from = data + static_cast<std::ptrdiff_t>(done + frame) * frameBytes;
                for (const int input : inputs_) {
                    *out++ = format_.normalizedSampleValue(from + input * sampleBytes);
                }
            }
            captured_(samples_.data(), count);
            done += count;
        }
        return bytes;
    }

private:
    static constexpr int BlockFrames = 512;
    QAudioFormat format_;
    std::vector<int> inputs_;
    std::function<void(const float*, int)> captured_;
    std::vector<float> samples_;
};

class SystemInput final : public AudioInput {
public:
    ~SystemInput() override { stop(); }

    std::vector<Device> devices() const override {
        std::vector<Device> result;
        const QAudioDevice standard = QMediaDevices::defaultAudioInput();
        for (const QAudioDevice& device : QMediaDevices::audioInputs()) {
            const Device entry{QString::fromUtf8(device.id()), device.description()};
            device == standard ? static_cast<void>(result.insert(result.begin(), entry)) : result.push_back(entry);
        }
        return result;
    }
    std::vector<QString> inputs(const QString& device) const override {
        const QAudioDevice found = deviceOf(device);
        std::vector<QString> names;
        for (int channel = 0; !found.isNull() && channel < found.preferredFormat().channelCount(); ++channel) {
            names.push_back(QObject::tr("Input %1").arg(channel + 1));
        }
        return names;
    }
    int start(const QString& id, const std::vector<int>& inputs, Callbacks callbacks, QString* error) override {
        stop();
        const QAudioDevice device = deviceOf(id);
        if (device.isNull()) {
            *error = QObject::tr("the device is not there");
            return 0;
        }
        QAudioFormat format = device.preferredFormat();
        if (*std::max_element(inputs.begin(), inputs.end()) >= format.channelCount()) {
            *error = QObject::tr("the device has only %1 inputs").arg(format.channelCount());
            return 0;
        }
        format.setSampleFormat(QAudioFormat::Float);
        for (const int rate : {48000, format.sampleRate()}) {
            QAudioFormat wanted = format;
            wanted.setSampleRate(rate);
            if (device.isFormatSupported(wanted)) {
                format = wanted;
                break;
            }
        }
        if (!device.isFormatSupported(format)) {
            format = device.preferredFormat();
        }
        // The source lives on a thread of its own: a busy GUI loses nothing.
        thread_ = std::make_unique<QThread>();
        thread_->setObjectName(QStringLiteral("FX audio input"));
        context_ = new QObject;
        context_->moveToThread(thread_.get());
        thread_->start(QThread::TimeCriticalPriority);
        bool running = false;
        QMetaObject::invokeMethod(context_, [&] {
            auto* sink = new CaptureDevice(format, inputs, std::move(callbacks.captured));
            sink->setParent(context_);
            auto* source = new QAudioSource(device, format, context_);
            source->setBufferSize(format.bytesForDuration(BufferMs * 1000));
            source->start(sink);
            running = source->error() == QAudio::NoError;
            QObject::connect(source, &QAudioSource::stateChanged, context_,
                             [source, failed = std::move(callbacks.failed)](QAudio::State state) {
                if (state == QAudio::StoppedState && source->error() != QAudio::NoError) {
                    failed(QObject::tr("the input device stopped"));
                }
            });
        }, Qt::BlockingQueuedConnection);
        if (!running) {
            stop();
            *error = QObject::tr("the input device cannot be opened (is it in use, or the microphone access switched off?)");
            return 0;
        }
        return format.sampleRate();
    }
    void stop() override {
        if (thread_) {
            QMetaObject::invokeMethod(context_, [this] {
                for (QAudioSource* source : context_->findChildren<QAudioSource*>()) {
                    source->disconnect();
                    source->stop();
                }
                delete context_;
            }, Qt::BlockingQueuedConnection);
            context_ = nullptr;
            thread_->quit();
            thread_->wait();
            thread_.reset();
        }
    }

private:
    static QAudioDevice deviceOf(const QString& id) {
        for (const QAudioDevice& device : QMediaDevices::audioInputs()) {
            if (QString::fromUtf8(device.id()) == id) {
                return device;
            }
        }
        return {};
    }

    std::unique_ptr<QThread> thread_;
    QObject* context_ = nullptr; // on that thread, with everything that belongs to the source
};

// The kinds of this system. A device id begins with the number of its kind.
class AudioInputs final : public AudioInput {
public:
    explicit AudioInputs(std::vector<std::unique_ptr<AudioInput>> kinds) : kinds_(std::move(kinds)) {}

    std::vector<Device> devices() const override {
        std::vector<Device> result;
        for (std::size_t kind = 0; kind < kinds_.size(); ++kind) {
            for (const Device& device : kinds_[kind]->devices()) {
                result.push_back({QStringLiteral("%1:%2").arg(kind).arg(device.id), device.name});
            }
        }
        return result;
    }
    std::vector<QString> inputs(const QString& device) const override {
        const AudioInput* const kind = kindOf(device);
        return kind ? kind->inputs(device.section(QLatin1Char(':'), 1)) : std::vector<QString>();
    }
    int start(const QString& device, const std::vector<int>& inputs, Callbacks callbacks, QString* error) override {
        stop();
        AudioInput* const kind = kindOf(device);
        if (!kind || inputs.empty()) {
            *error = QObject::tr("the device is not there");
            return 0;
        }
        return kind->start(device.section(QLatin1Char(':'), 1), inputs, std::move(callbacks), error);
    }
    void stop() override {
        for (const std::unique_ptr<AudioInput>& kind : kinds_) {
            kind->stop();
        }
    }

private:
    AudioInput* kindOf(const QString& device) const {
        bool ok = false;
        const std::size_t kind = device.section(QLatin1Char(':'), 0, 0).toUInt(&ok);
        return ok && kind < kinds_.size() ? kinds_[kind].get() : nullptr;
    }

    std::vector<std::unique_ptr<AudioInput>> kinds_;
};

} // namespace

std::unique_ptr<AudioInput> createSystemInput() {
    return std::make_unique<SystemInput>();
}

std::unique_ptr<AudioInput> AudioInput::create() {
    std::vector<std::unique_ptr<AudioInput>> kinds;
    kinds.push_back(createSystemInput());
#ifdef Q_OS_WIN
    kinds.push_back(createAsioInput());
#endif
    return std::make_unique<AudioInputs>(std::move(kinds));
}
