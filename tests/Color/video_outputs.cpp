// Video outputs: the packed pictures against a computation on the CPU, sound and
// timecode over the loopback, and the NDI device against a stand-in for the
// library.

#include "HdrSuites.h"

#include "../Support/TestCheck.h"
#include "backend/Audio/Playback/AudioMixer.h"
#include "backend/Color/Signal/SignalMapping.h"
#include "backend/Concurrency/FramePacer.h"
#include "backend/RenderCore/Display/VulkanVideoSettings.h"
#include "backend/VideoOutput/Devices/LoopbackDevice.h"
#include "backend/VideoOutput/Devices/NdiDevice.h"
#include "backend/VideoOutput/VideoOutput.h"
#include "backend/VideoOutput/VulkanOutputPacker.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QLibrary>

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <cstring>
#include <random>
#include <set>
#include <thread>

using fxtest::check;
using fxtest::require;

namespace {

QString text(const char* value) { return QString::fromUtf8(value); }

void formats() {
    check(outputRowBytes(OutputPacking::Yuv422, 1920) == 5120 && outputRowBytes(OutputPacking::Yuv422, 1280) == 3456 && outputRowBytes(OutputPacking::Rgb444, 1920) == 7680 &&
              outputRowBytes(OutputPacking::Rgb444, 2048) == 8192 && outputRowBytes(OutputPacking::Deep422, 1920) == 3840,
          text("Bytes of a row"));
    check(OutputTimecode::of(text("01:02:03;04")) == OutputTimecode{1, 2, 3, 4, true} && OutputTimecode::of(text("23:59:59:29")) == OutputTimecode{23, 59, 59, 29, false} &&
              OutputTimecode::of(text("abc")) == OutputTimecode() && OutputTimecode::of(text("1:2:3:4:5")) == OutputTimecode(),
          text("Timecodes"));
    // 100 frames of 59.94 a second take 1.668 s, however long each of them lasts.
    FramePacer pacer(60000, 1001);
    QElapsedTimer clock;
    clock.start();
    std::int64_t missed = 0;
    for (int frame = 0; frame < 101; ++frame) {
        missed += pacer.wait();
    }
    const double seconds = static_cast<double>(clock.nsecsElapsed()) * 1e-9;
    check(std::abs(seconds - 100.0 * 1001 / 60000) < 0.012, text("The pace of 59.94: %1 s, %2 left out").arg(seconds).arg(missed));
}

struct Gpu {
    std::shared_ptr<VulkanFrameUploader> uploader;
    int requester = -1;
    QString failure;

    explicit Gpu(std::shared_ptr<VulkanFrameUploader> shared) : uploader(std::move(shared)) {
        requester = uploader->registerRequester([this](const QString& reason) { failure = reason; });
    }
    ~Gpu() { uploader->unregisterRequester(requester); }
    void wait(const std::function<bool()>& done, const char* what) {
        QElapsedTimer clock;
        clock.start();
        while (!done()) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 2);
            require(clock.elapsed() < 10000 && failure.isEmpty(), text(what) + QStringLiteral(": ") + failure);
        }
    }
    void pipeline(const VideoSignal& output, float peak) {
        const auto before = uploader->colorPipeline();
        ColorPipelineLuts luts;
        luts.output = output;
        luts.outputPeakNits = peak;
        VulkanVideoSettings::setColorPipeline(luts);
        wait([&] { return uploader->colorPipeline() && uploader->colorPipeline() != before; }, "colours");
    }
    std::shared_ptr<const GpuVideoFrame> convert(const std::shared_ptr<const VideoFrameDescriptor>& frame) {
        std::shared_ptr<const GpuVideoFrame> result;
        std::mutex mutex;
        uploader->request(requester, frame, [&](std::shared_ptr<const GpuVideoFrame> ready) {
            const std::lock_guard<std::mutex> lock(mutex);
            result = std::move(ready);
        });
        wait([&] {
            const std::lock_guard<std::mutex> lock(mutex);
            return result != nullptr;
        }, "a frame");
        return result;
    }
};

QImage noise(const QSize& size) {
    QImage image(size, QImage::Format_RGBA8888);
    std::mt19937 random(7);
    for (int y = 0; y < size.height(); ++y) {
        for (int x = 0; x < size.width(); ++x) {
            image.setPixelColor(x, y, QColor(static_cast<int>(random() % 256), static_cast<int>(random() % 256), static_cast<int>(random() % 256)));
        }
    }
    return image;
}

void packing(Gpu& gpu) {
    const QSize size(98, 18); // the last group of v210 is not full
    const QImage image = noise(size);
    const auto frame = gpu.convert(VideoFrameDescriptor::fromImage(image));
    VulkanOutputPacker packer(gpu.uploader->context());
    QString error;
    for (const auto& [signal, peak] : {std::pair(VideoSignal(), 100.0F), std::pair(VideoSignal{SignalTransfer::Pq, SignalPrimaries::P3D65}, 4000.0F),
                                       std::pair(VideoSignal{SignalTransfer::Hlg, SignalPrimaries::Rec2020}, 1000.0F)}) {
        gpu.pipeline(signal, peak);
        const VideoSignal out = signal.isHdr() ? VideoSignal{signal.transfer, SignalPrimaries::Rec2020} : VideoSignal();
        const SignalMapping mapping = SignalMapping::between(signal, peak, out);
        const auto codeAt = [&](int x, int y) {
            const QColor c = image.pixelColor(std::clamp(x, 0, size.width() - 1), y);
            return mapping.apply({static_cast<float>(c.redF()), static_cast<float>(c.greenF()), static_cast<float>(c.blueF())});
        };
        for (const OutputPacking packing : {OutputPacking::Yuv422, OutputPacking::Rgb444, OutputPacking::Deep422}) {
            const OutputFormat format{size, FrameRate(25, 1), packing};
            const auto picture = packer.pack(frame, gpu.uploader->colorPipeline(), format, {1, 2, 3, 4, false}, &error);
            require(picture != nullptr, error);
            check(picture->signal == out && picture->timecode == OutputTimecode{1, 2, 3, 4, false}, text("Signal and timecode"));
            const double unit = packing == OutputPacking::Deep422 ? 256.0 : 4.0;
            const VideoSignal::Weights weights = out.weights();
            double most = 0.0;
            QString worst;
            std::vector<std::uint16_t> planes[3] = {std::vector<std::uint16_t>(98), std::vector<std::uint16_t>(98), std::vector<std::uint16_t>(98)};
            for (int y = 0; y < size.height(); ++y) {
                unpackRow(*picture, y, planes[0].data(), planes[1].data(), planes[2].data());
                for (int x = 0; x < size.width(); ++x) {
                    const std::array<float, 3> c = codeAt(x, y);
                    double expected[3];
                    if (packing == OutputPacking::Rgb444) {
                        for (std::size_t i = 0; i < 3; ++i) {
                            expected[i] = (16.0 + 219.0 * static_cast<double>(c[i])) * unit;
                        }
                    } else {
                        const int even = x / 2 * 2;
                        const std::array<float, 3> on = codeAt(even, y);
                        const std::array<float, 3> left = codeAt(even - 1, y);
                        const std::array<float, 3> right = codeAt(even + 1, y);
                        std::array<float, 3> mean{};
                        for (std::size_t i = 0; i < 3; ++i) {
                            mean[i] = 0.25F * left[i] + 0.5F * on[i] + 0.25F * right[i];
                        }
                        expected[0] = (16.0 + 219.0 * static_cast<double>(weights.luma(c.data()))) * unit;
                        expected[1] = (128.0 + 224.0 * static_cast<double>(weights.cb(mean.data()))) * unit;
                        expected[2] = (128.0 + 224.0 * static_cast<double>(weights.cr(mean.data()))) * unit;
                    }
                    for (std::size_t i = 0; i < 3; ++i) {
                        double off = std::abs(expected[i] - planes[i][static_cast<std::size_t>(x)]) / unit * 4.0;
                        if (signal.transfer == SignalTransfer::Pq && packing == OutputPacking::Rgb444 && expected[i] < 64.0 + 0.1 * 876.0) {
                            off /= 4.0; // under 0.04 nits a step of PQ is less than the rounding of the matrix
                        }
                        if (off > most) {
                            most = off;
                            const QColor from = image.pixelColor(x, y);
                            worst = text("%1,%2,%3 [%4]: %5 for %6").arg(from.red()).arg(from.green()).arg(from.blue()).arg(i).arg(planes[i][static_cast<std::size_t>(x)]).arg(expected[i]);
                        }
                    }
                }
            }
            // Half a step is rounding, the rest pow() of the GPU against that of the CPU.
            check(most < 1.25, text("Packing %1, curve %2: %3 steps of 10 bit apart, %4").arg(static_cast<int>(packing)).arg(static_cast<int>(signal.transfer)).arg(most).arg(worst));
        }
    }
    gpu.pipeline({}, 100.0F);
    // Black, and black bars beside a picture of another shape.
    for (const OutputPacking packing : {OutputPacking::Yuv422, OutputPacking::Rgb444, OutputPacking::Deep422}) {
        const OutputFormat format{QSize(96, 96), FrameRate(25, 1), packing};
        const auto black = packer.pack(nullptr, nullptr, format, {}, &error);
        const auto fitted = packer.pack(frame, gpu.uploader->colorPipeline(), format, {}, &error);
        require(black && fitted, error);
        std::vector<std::uint16_t> a[3], b[3];
        for (int i = 0; i < 3; ++i) {
            a[i].resize(96);
            b[i].resize(96);
        }
        unpackRow(*black, 50, a[0].data(), a[1].data(), a[2].data());
        unpackRow(*fitted, 5, b[0].data(), b[1].data(), b[2].data());
        const int unit = packing == OutputPacking::Deep422 ? 256 : 4;
        check(a[0][13] == 16 * unit && a[1][13] == (packing == OutputPacking::Rgb444 ? 16 : 128) * unit && a[0] == b[0] && a[1] == b[1] && a[2] == b[2], text("Black and bars"));
        unpackRow(*fitted, 48, b[0].data(), b[1].data(), b[2].data());
        check(a[0] != b[0], text("The picture between them"));
    }
    // A signal has no alpha: over black.
    {
        QImage sheer(QSize(96, 16), QImage::Format_RGBA8888);
        sheer.fill(QColor(255, 255, 255, 102));
        const OutputFormat format{sheer.size(), FrameRate(25, 1), OutputPacking::Rgb444};
        const auto picture = packer.pack(gpu.convert(VideoFrameDescriptor::fromImage(sheer)), gpu.uploader->colorPipeline(), format, {}, &error);
        require(picture != nullptr, error);
        std::vector<std::uint16_t> planes[3] = {std::vector<std::uint16_t>(96), std::vector<std::uint16_t>(96), std::vector<std::uint16_t>(96)};
        unpackRow(*picture, 8, planes[0].data(), planes[1].data(), planes[2].data());
        const int expected = (16 * 5 + 219 * 2) * 4 / 5;
        check(std::abs(planes[0][40] - expected) <= 2 && planes[0][40] == planes[2][40], text("40 % of white in the signal: ") + QString::number(planes[0][40]));
    }
    // Held pictures are not written again, and there is an end.
    std::vector<std::shared_ptr<const OutputPicture>> held;
    const OutputFormat small{QSize(96, 16), FrameRate(25, 1), OutputPacking::Yuv422};
    for (int count = 0; count < VulkanOutputPacker::Pictures; ++count) {
        held.push_back(packer.pack(nullptr, nullptr, small, {}, &error));
    }
    check(std::all_of(held.begin(), held.end(), [](const auto& each) { return each != nullptr; }) && !packer.pack(nullptr, nullptr, small, {}, &error) && error.isEmpty(), text("All are held"));
    held.pop_back();
    check(packer.pack(nullptr, nullptr, small, {}, &error) != nullptr, text("One is free again"));

    // Cost at UHD.
    const auto large = gpu.convert(VideoFrameDescriptor::fromImage(noise(QSize(640, 360)).scaled(3840, 2160)));
    const OutputFormat uhd{QSize(3840, 2160), FrameRate(60, 1), OutputPacking::Yuv422};
    double best = 1000.0;
    for (int round = 0; round < 20; ++round) {
        QElapsedTimer clock;
        clock.start();
        const auto picture = packer.pack(large, gpu.uploader->colorPipeline(), uhd, {}, &error);
        require(picture != nullptr, error);
        best = std::min(best, static_cast<double>(clock.nsecsElapsed()) * 1e-6);
    }
    std::printf("UHD to v210 in host memory: %.2f ms\n", best);
    check(best < 12.0, text("Packing is too slow for 60 frames a second."));
}

void sound() {
    AudioTap tap;
    std::vector<float> block(2 * 480);
    std::vector<std::int32_t> out(2 * 1920);
    tap.write(block.data(), 2, 1, 2, 480, 48000);
    tap.setChannels(2);
    check(tap.read(out.data(), 1920) == 0, text("Switched off nothing is written."));
    // Equal rates: sample for sample, 50 ms behind what is written ahead.
    std::int64_t written = 0;
    const auto write = [&](int rate, int frames, double pitch) {
        block.resize(static_cast<std::size_t>(frames) * 2);
        for (int frame = 0; frame < frames; ++frame, ++written) {
            const auto value = static_cast<float>(0.5 * std::sin(static_cast<double>(written) * pitch));
            block[static_cast<std::size_t>(frame) * 2] = value;
            block[static_cast<std::size_t>(frame) * 2 + 1] = -value;
        }
        tap.write(block.data(), 2, 1, 2, frames, rate);
    };
    tap.setAhead(2400);
    for (int count = 0; count < 9; ++count) {
        write(48000, 480, 0.05);
    }
    std::int64_t read = -1;
    bool exact = true;
    for (int round = 0; round < 200; ++round) {
        const int there = tap.read(out.data(), 1920);
        require(there == 1920, text("Sound is missing in round %1: %2").arg(round).arg(there));
        if (read < 0) {
            for (read = 0; read < 9000 && std::abs(out[20] / 2147483647.0 - 0.5 * std::sin(static_cast<double>(read) * 0.05)) > 1e-6; ++read) {
            }
            read -= 10;
        }
        for (int frame = 8; frame < 1920; frame += 97) {
            exact = exact && std::abs(out[static_cast<std::size_t>(frame) * 2] / 2147483647.0 - 0.5 * std::sin(static_cast<double>(read + frame) * 0.05)) < 1e-6 &&
                    out[static_cast<std::size_t>(frame) * 2 + 1] == -out[static_cast<std::size_t>(frame) * 2];
        }
        read += 1920;
        for (int count = 0; count < 4; ++count) {
            write(48000, 480, 0.05);
        }
    }
    check(exact, text("Equal rates: bit for bit"));
    // It stops: what is there, then silence, then again.
    int rest = 0;
    for (int there = 1; there > 0;) {
        there = tap.read(out.data(), 1920);
        rest += there;
    }
    check(rest > 2000 && rest < 9600 && out[100] == 0, text("%1 samples after the end").arg(rest));

    // 44.1 kHz with a clock 0.05 % fast: no gap, clean, and the distance stays.
    AudioTap other;
    other.setChannels(2);
    other.setAhead(4410);
    written = 0;
    const double pitch = 2.0 * M_PI * 1000.0 / 44100.0;
    double owed = 0.0;
    double error = 0.0;
    std::int64_t missing = 0;
    double phase = 0.0;
    std::vector<double> heard;
    for (int round = 0; round < 1500; ++round) {
        owed += 44100.0 / 25.0 * 1.0005;
        const int now = static_cast<int>(owed);
        owed -= now;
        block.resize(static_cast<std::size_t>(now) * 2);
        for (int frame = 0; frame < now; ++frame, ++written) {
            block[static_cast<std::size_t>(frame) * 2] = block[static_cast<std::size_t>(frame) * 2 + 1] = static_cast<float>(0.5 * std::sin(static_cast<double>(written) * pitch));
        }
        other.write(block.data(), 2, 1, 2, now, 44100);
        const int there = other.read(out.data(), 1920);
        missing += round > 20 ? 1920 - there : 0;
        if (round >= 1400) {
            for (int frame = 0; frame < 1920; ++frame) {
                heard.push_back(out[static_cast<std::size_t>(frame) * 2] / 2147483647.0);
            }
        }
    }
    // What is no sine of about 1000 Hz: next = 2 cos(w) now - before.
    const double w = 2.0 * M_PI * 1000.0 * 1.0005 / 48000.0;
    for (std::size_t index = 2; index < heard.size(); ++index) {
        error = std::max(error, std::abs(heard[index] + heard[index - 2] - 2.0 * std::cos(w) * heard[index - 1]));
        phase += heard[index] * heard[index];
    }
    check(missing == 0 && error < 1e-3 && std::sqrt(phase / static_cast<double>(heard.size())) > 0.34, text("Resampled: %1 missing, %2 off").arg(missing).arg(error));

    // The mixer writes what it plays, before the volume of the monitor.
    AudioMixer mixer;
    mixer.setOutputEnabled(false);
    std::vector<float> tone(96000);
    for (std::size_t sample = 0; sample < tone.size(); ++sample) {
        tone[sample] = 0.25F;
    }
    mixer.setSourceSamplesForTesting(text("tone"), tone);
    AudioMixerClip clip;
    clip.id = 1;
    clip.sourcePath = text("tone");
    clip.durationFrames = 24;
    clip.trackId = 1;
    mixer.setClips({clip});
    mixer.setMasterVolume(0.0F);
    mixer.tap()->setChannels(2);
    mixer.tap()->setAhead(0);
    mixer.cue(0, 1000);
    std::vector<float> played(2 * 9600);
    mixer.render(0, played.data(), 9600);
    check(mixer.tap()->read(out.data(), 1920) == 1920 && std::abs(out[3000] / 2147483647.0 - 0.25) < 0.01 && played[5000] == 0.0F,
          text("The mix without the volume of the monitor: %1").arg(out[3000] / 2147483647.0));
}

void loopback(Gpu& gpu) {
    auto device = std::make_shared<LoopbackDevice>();
    auto tap = std::make_shared<AudioTap>();
    VideoOutput output(gpu.uploader, tap);
    QString error;
    QString failure;
    check(!output.start(device, {QSize(0, 0), FrameRate(25, 1)}, 2, {}, &error) && !error.isEmpty(), text("No size, no output"));
    const OutputFormat format{QSize(1920, 1080), FrameRate(60000, 1001), OutputPacking::Yuv422};
    require(output.start(device, format, 2, [&](const QString& reason) { failure = reason; }, &error), error);
    // A film of 90 pictures; its timecode is written in its brightness.
    std::vector<std::shared_ptr<const VideoFrameDescriptor>> film;
    for (int index = 0; index < 90; ++index) {
        QImage image(192, 108, QImage::Format_RGBA8888);
        image.fill(QColor(index * 2, index * 2, index * 2));
        film.push_back(VideoFrameDescriptor::fromImage(image));
    }
    FramePacer pacer(60000, 1001);
    std::vector<LoopbackDevice::Captured> all;
    int wrong = 0;
    double longest = 0.0;
    std::vector<float> silence(2 * 801, 0.125F);
    for (int index = 0; index < 90; ++index) {
        pacer.wait();
        tap->write(silence.data(), 2, 1, 2, index % 5 < 4 ? 801 : 800, 48000);
        QElapsedTimer clock;
        clock.start();
        output.show(film[static_cast<std::size_t>(index)], OutputTimecode{0, 0, static_cast<std::uint8_t>(index / 60), static_cast<std::uint8_t>(index % 60), false});
        longest = std::max(longest, static_cast<double>(clock.nsecsElapsed()) * 1e-6);
        for (LoopbackDevice::Captured& each : device->take()) {
            if (each.picture && each.timecode.seconds * 60 + each.timecode.frames > 0) {
                std::vector<std::uint16_t> y(1920), cb(1920), cr(1920);
                unpackRow(*each.picture, 500, y.data(), cb.data(), cr.data());
                const int number = each.timecode.seconds * 60 + each.timecode.frames;
                wrong += std::abs(y[900] - (16.0 + 219.0 * number * 2 / 255.0) * 4.0) > 2.0 ? 1 : 0;
            }
            each.picture.reset();
            all.push_back(std::move(each));
        }
    }
    const VideoOutput::Statistics statistics = output.statistics();
    output.stop();
    std::set<int> seen;
    std::int64_t samples = 0;
    bool forward = true;
    int before = 0;
    for (const LoopbackDevice::Captured& each : all) {
        const int number = each.timecode.seconds * 60 + each.timecode.frames;
        forward = forward && number >= before;
        before = number;
        seen.insert(number);
        samples += static_cast<std::int64_t>(each.samples.size() / 2);
    }
    std::printf("loopback: %d frames, %d different pictures, %lld late, %lld samples missing, %.2f ms a picture, show() at most %.2f ms\n", static_cast<int>(all.size()),
                static_cast<int>(seen.size()), static_cast<long long>(statistics.late), static_cast<long long>(statistics.silent), statistics.packMs, longest);
    const double perFrame = static_cast<double>(samples) / static_cast<double>(all.size());
    check(failure.isEmpty() && wrong == 0 && forward && seen.size() > 75 && all.size() > 80, text("Pictures with their timecode: %1 wrong, %2 seen").arg(wrong).arg(seen.size()));
    check(std::abs(perFrame - 800.8) < 0.5 && !all.back().samples.empty() && std::abs(all.back().samples[0] / 2147483647.0 - 0.125) < 1e-4,
          text("Sound: %1 samples a frame").arg(perFrame));
    check(longest < 5.0, text("show() waited."));

    // Paused, the colours change: a new picture goes out without show().
    require(output.start(device, format, 2, [&](const QString& reason) { failure = reason; }, &error), error);
    output.show(film[40], {});
    gpu.wait([&] { return output.statistics().pictures > 0; }, "the picture");
    gpu.pipeline({SignalTransfer::Pq, SignalPrimaries::Rec2020}, 1000.0F);
    std::shared_ptr<const OutputPicture> last;
    gpu.wait([&] {
        for (LoopbackDevice::Captured& each : device->take()) {
            last = each.picture ? each.picture : last;
        }
        return last && last->signal.isHdr();
    }, "HDR on the output");
    last.reset();
    output.show(nullptr, {});
    for (int round = 0; round < 10; ++round) { // on and off, with conversions under way
        output.show(film[static_cast<std::size_t>(round)], {});
        output.stop();
        require(output.start(device, {QSize(1280, 720), FrameRate(50, 1), round % 2 ? OutputPacking::Rgb444 : OutputPacking::Deep422}, 8, [&](const QString& reason) { failure = reason; }, &error), error);
    }
    output.stop();
    check(failure.isEmpty(), failure);
    gpu.pipeline({}, 100.0F);
}

void ndi() {
    const QString path = QCoreApplication::applicationDirPath() + QStringLiteral("/hdr_ndi_stub");
    check(NdiDevice::from(QCoreApplication::applicationFilePath()) == nullptr && NdiDevice::from(path + QStringLiteral("missing")) == nullptr, text("What is no NDI library"));
    const std::shared_ptr<VideoOutputDevice> device = NdiDevice::from(path);
    require(device != nullptr, text("The stand-in for the NDI library"));
    QLibrary stub(path);
    const auto videos = reinterpret_cast<int (*)()>(stub.resolve("stubVideos"));
    const auto alive = reinterpret_cast<int (*)()>(stub.resolve("stubAlive"));
    const auto samplesSent = reinterpret_cast<int (*)()>(stub.resolve("stubSamples"));
    const auto last = reinterpret_cast<void (*)(int*, std::int64_t*, char*)>(stub.resolve("stubPicture"));
    const OutputFormat format{QSize(1920, 1080), FrameRate(50, 1), OutputPacking::Deep422};
    auto picture = std::make_shared<OutputPicture>();
    picture->format = format;
    picture->signal = {SignalTransfer::Hlg, SignalPrimaries::Rec2020};
    auto* codes = new std::uint16_t[format.bytes() / 2]();
    codes[0] = 0x1234;
    codes[1920 * 1080] = 0x4321;
    picture->bytes = std::shared_ptr<const std::byte>(reinterpret_cast<const std::byte*>(codes), [codes](const std::byte*) { delete[] codes; });
    std::vector<std::int32_t> samples(8 * 960, 1 << 29);
    VideoOutputDevice::Callbacks callbacks;
    callbacks.next = [&] { return VideoOutputDevice::Frame{picture, samples.data(), 960, {1, 0, 0, 25, false}}; };
    QString error;
    check(!device->start({QSize(1920, 1080), FrameRate(50, 1), OutputPacking::Yuv422}, 8, callbacks, &error), text("NDI in 16 bit only"));
    const auto begin = std::chrono::steady_clock::now();
    require(device->start(format, 8, callbacks, &error), error);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    device->stop();
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count(); // a busy computer sleeps longer
    int n[9] = {};
    std::int64_t timecode = 0;
    char metadata[256] = {};
    last(n, &timecode, metadata);
    check(std::abs(videos() - seconds * 50.0) <= 2.0 && samplesSent() == videos() * 960 && alive() == 0, text("%1 pictures in %2 s").arg(videos()).arg(seconds));
    check(n[0] == 1920 && n[1] == 1080 && n[2] == 3840 && n[3] == 50 && n[4] == 1 && n[5] == 8 && n[6] == ('P' | '2' << 8 | '1' << 16 | '6' << 24) && n[7] == 0x1234 && n[8] == 0x4321 &&
              timecode == 36005000000 && std::strstr(metadata, "bt_2100_hlg"),
          text("What NDI gets"));
}

} // namespace

void hdrtests::testVideoOutputs() {
    formats();
    sound();
    ndi();
    QString error;
    const std::shared_ptr<VulkanFrameUploader> uploader = VulkanFrameUploader::shared(&error);
    if (!uploader) {
        std::printf("video outputs without a GPU: %s\n", qPrintable(error));
        return;
    }
    Gpu gpu(uploader);
    packing(gpu);
    loopback(gpu);
    const std::vector<std::shared_ptr<VideoOutputDevice>> devices = VideoOutputDevice::all();
    for (const auto& device : devices) {
        std::printf("output device: %s, %d formats\n", qPrintable(device->name()), static_cast<int>(device->formats().size()));
    }
    check(!devices.empty() && devices.back()->id() == QStringLiteral("loopback"), text("There is always the loopback."));
}
