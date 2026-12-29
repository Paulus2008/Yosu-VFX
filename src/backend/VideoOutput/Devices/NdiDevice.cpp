#include "NdiDevice.h"

#include <QDir>
#include <QFileInfo>
#include <QLibrary>
#include <QStringList>

#include <algorithm>
#include <limits>

// The part of the interface of NDI 5 and 6 that is used here, as its header
// files lay it out (Processing.NDI.structs.h, Processing.NDI.Send.h; MIT).
struct NdiDevice::Library {
    static constexpr std::uint32_t code(char a, char b, char c, char d) {
        return static_cast<std::uint32_t>(a) | static_cast<std::uint32_t>(b) << 8 | static_cast<std::uint32_t>(c) << 16 | static_cast<std::uint32_t>(d) << 24;
    }
    static constexpr std::int64_t Synthesize = std::numeric_limits<std::int64_t>::max();

    struct Create {
        const char* name = nullptr;
        const char* groups = nullptr;
        bool clockVideo = false;
        bool clockAudio = false;
    };
    struct Video {
        int width = 0;
        int height = 0;
        std::uint32_t fourCc = code('P', '2', '1', '6');
        int rateNum = 25;
        int rateDen = 1;
        float aspect = 0.0F;
        int frameFormat = 1; // progressive
        std::int64_t timecode = Synthesize;
        std::uint8_t* data = nullptr;
        int stride = 0;
        const char* metadata = nullptr;
        std::int64_t timestamp = 0;
    };
    struct Audio {
        int sampleRate = VideoOutputDevice::SampleRate;
        int channels = 2;
        int samples = 0;
        std::int64_t timecode = Synthesize;
        std::uint32_t fourCc = code('F', 'L', 'T', 'p');
        std::uint8_t* data = nullptr;
        int channelStride = 0;
        const char* metadata = nullptr;
        std::int64_t timestamp = 0;
    };

    QLibrary file;
    bool (*initialize)() = nullptr;
    void (*destroy)() = nullptr;
    void* (*create)(const Create*) = nullptr;
    void (*release)(void*) = nullptr;
    void (*sendVideo)(void*, const Video*) = nullptr;
    void (*sendAudio)(void*, const Audio*) = nullptr;

    ~Library() {
        if (destroy) {
            destroy();
        }
        // Not unloaded: threads of the library may still be leaving it.
    }

    bool load(const QString& path) {
        file.setFileName(path);
        const auto find = [this](auto& function, const char* name) {
            function = reinterpret_cast<std::decay_t<decltype(function)>>(file.resolve(name));
            return function != nullptr;
        };
        decltype(destroy) finish = nullptr;
        if (!file.load() || !find(initialize, "NDIlib_initialize") || !find(finish, "NDIlib_destroy") || !find(create, "NDIlib_send_create") ||
            !find(release, "NDIlib_send_destroy") || !find(sendVideo, "NDIlib_send_send_video_v2") || !find(sendAudio, "NDIlib_send_send_audio_v3") || !initialize()) {
            return false;
        }
        destroy = finish;
        return true;
    }
};

std::shared_ptr<VideoOutputDevice> NdiDevice::from(const QString& library) {
    auto loaded = std::make_unique<Library>();
    return loaded->load(library) ? std::make_shared<NdiDevice>(std::move(loaded)) : nullptr;
}

std::shared_ptr<VideoOutputDevice> NdiDevice::installed() {
#if defined(_WIN32)
    const QString name = QStringLiteral("Processing.NDI.Lib.x64.dll");
    QStringList folders;
#else
    const QString name = QStringLiteral("libndi.dylib");
    QStringList folders{QStringLiteral("/usr/local/lib"), QStringLiteral("/Library/NDI SDK for Apple/lib/macOS")};
#endif
    // The runtime says with a variable where it is. Only whole paths: nothing is
    // looked for in the working directory.
    for (const char* variable : {"NDI_RUNTIME_DIR_V5", "NDI_RUNTIME_DIR_V6"}) {
        if (const QString folder = qEnvironmentVariable(variable); QDir::isAbsolutePath(folder)) {
            folders.prepend(folder);
        }
    }
    for (const QString& folder : folders) {
        const QString path = QDir(folder).filePath(name);
        if (QFileInfo::exists(path)) {
            if (std::shared_ptr<VideoOutputDevice> device = from(path)) {
                return device;
            }
        }
    }
    return nullptr;
}

NdiDevice::NdiDevice(std::unique_ptr<Library> library) : library_(std::move(library)) {}

NdiDevice::~NdiDevice() { stop(); }

bool NdiDevice::start(const OutputFormat& format, int channels, Callbacks callbacks, QString* error) {
    stop();
    if (format.packing != OutputPacking::Deep422) {
        *error = QStringLiteral("NDI takes 16 bit 4:2:2 only.");
        return false;
    }
    Library::Create create;
    create.name = "Yosu VFX";
    sender_ = library_->create(&create);
    if (!sender_) {
        *error = QStringLiteral("NDI could not open a sender.");
        return false;
    }
    format_ = format;
    channels_ = channels;
    run(format, std::move(callbacks));
    return true;
}

void NdiDevice::stop() {
    PacedDevice::stop();
    if (sender_) {
        library_->release(sender_);
        sender_ = nullptr;
    }
}

void NdiDevice::deliver(const Frame& frame) {
    // The time of day of the timecode, in 100 ns.
    const OutputTimecode& t = frame.timecode;
    const std::int64_t seconds = (t.hours * 60 + t.minutes) * 60 + t.seconds;
    const std::int64_t timecode = seconds * 10000000 + t.frames * std::int64_t(10000000) * format_.rate.den / format_.rate.num;
    if (frame.samples && frame.sampleFrames > 0) {
        const auto count = static_cast<std::size_t>(frame.sampleFrames);
        sound_.resize(count * static_cast<std::size_t>(channels_));
        for (std::size_t channel = 0; channel < static_cast<std::size_t>(channels_); ++channel) {
            for (std::size_t sample = 0; sample < count; ++sample) {
                sound_[channel * count + sample] = static_cast<float>(frame.samples[sample * static_cast<std::size_t>(channels_) + channel]) / 2147483648.0F;
            }
        }
        Library::Audio audio;
        audio.channels = channels_;
        audio.samples = frame.sampleFrames;
        audio.timecode = timecode;
        audio.data = reinterpret_cast<std::uint8_t*>(sound_.data());
        audio.channelStride = frame.sampleFrames * static_cast<int>(sizeof(float));
        library_->sendAudio(sender_, &audio);
    }
    Library::Video video;
    video.width = format_.size.width();
    video.height = format_.size.height();
    video.rateNum = static_cast<int>(format_.rate.num);
    video.rateDen = static_cast<int>(format_.rate.den);
    video.timecode = timecode;
    // Read by the library until it returns, never written.
    video.data = const_cast<std::uint8_t*>(reinterpret_cast<const std::uint8_t*>(frame.picture->bytes.get()));
    video.stride = static_cast<int>(format_.rowBytes());
    const VideoSignal& signal = frame.picture->signal;
    const bool pq = signal.transfer == SignalTransfer::Pq;
    video.metadata = !signal.isHdr() ? "<ndi_color_info transfer=\"bt_709\" matrix=\"bt_709\" primaries=\"bt_709\"/>"
                     : pq           ? "<ndi_color_info transfer=\"bt_2100_pq\" matrix=\"bt_2020\" primaries=\"bt_2020\"/>"
                                    : "<ndi_color_info transfer=\"bt_2100_hlg\" matrix=\"bt_2020\" primaries=\"bt_2020\"/>";
    library_->sendVideo(sender_, &video);
}
