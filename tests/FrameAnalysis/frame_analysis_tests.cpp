// Background analyses: the queue, cache, prefetch and hold of AnalysisSource
// (with an analysis the test controls), the footage reader in colour, the
// temporal clean plate against a shot whose screen is known, and both kinds
// through FrameAnalyses as the viewer and the export use them.
#include "Support/GraphBuild.h"
#include "Support/MatteModel.h"

#include "backend/Effects/Stack/MatteRequest.h"
#include "backend/Effects/Stack/PlateRequest.h"
#include "backend/Export/Encode/FFmpegVideoEncoder.h"
#include "backend/FrameAnalysis/FrameAnalyses.h"
#include "backend/Keying/TemporalPlate.h"
#include "backend/Viewer/Decode/VideoProbe.h"

#include <QElapsedTimer>
#include <QGuiApplication>
#include <QTemporaryDir>
#include <qfloat16.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <functional>
#include <random>
#include <thread>

using fxtest::add;
using fxtest::check;
using fxtest::require;
using fxtest::wire;

namespace {

QString text(const char* message) { return QString::fromUtf8(message); }

double milliseconds(const QElapsedTimer& timer) { return static_cast<double>(timer.nsecsElapsed()) * 1e-6; }

template <typename Condition> bool waitFor(const Condition& condition) {
    QElapsedTimer timer;
    timer.start();
    while (!condition() && timer.elapsed() < 20000) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return condition();
}

// --- Queue, cache, prefetch, hold ------------------------------------------------

constexpr int Side = 64; // px of a test result: 8 KB

// What the fake analysis did, and a gate that keeps it busy.
struct Log {
    std::mutex mutex;
    std::condition_variable wake;
    std::vector<std::int64_t> frames;
    bool open = true;

    void setOpen(bool value) {
        {
            const std::lock_guard lock(mutex);
            open = value;
        }
        wake.notify_all();
    }
    std::vector<std::int64_t> taken() {
        const std::lock_guard lock(mutex);
        return frames;
    }
};

class FakeAnalysis final : public FrameAnalysis {
public:
    explicit FakeAnalysis(Log* log) : log_(log) {}
    QImage run(const AnalysisRequest& request, QString* error) override {
        std::unique_lock lock(log_->mutex);
        log_->frames.push_back(request.sourceFrame);
        log_->wake.wait(lock, [this] { return log_->open; });
        if (request.sourceFrame >= 900) {
            *error = QStringLiteral("no frame %1").arg(request.sourceFrame);
            return {};
        }
        QImage image(Side, Side, QImage::Format_Grayscale16);
        image.fill(0);
        image.scanLine(0)[0] = static_cast<uchar>(request.sourceFrame);
        return image;
    }

private:
    Log* log_;
};

AnalysisRequest requestOf(std::int64_t frame, int size = 256) {
    EffectMediaRequest media;
    media.media = QStringLiteral("matte:%1").arg(size);
    media.frame = frame;
    media.matte = std::make_shared<const MatteRequest>(MatteRequest{{}, QStringLiteral("none.param"), size});
    AnalysisFootage footage;
    footage.reader.path = QStringLiteral("clip.mov");
    footage.reader.sourceRate = FrameRate(24, 1);
    return AnalysisRequest(media, footage);
}

void testRequests() {
    const AnalysisRequest a = requestOf(5);
    check(a.sourceFrame == 5 && a.frameStep == 1 && a.stream == requestOf(6).stream && a.key != requestOf(6).key,
          text("One stream, a key per frame."));
    check(a.stream != requestOf(5, 512).stream, text("Other settings are another stream."));
    // 25 fps footage in a 50 fps timeline: two frames share one result.
    AnalysisFootage slow;
    slow.reader.timelineRate = FrameRate(50, 1);
    slow.reader.sourceRate = FrameRate(25, 1);
    slow.reader.conversion = FrameRateConversion::Hold;
    EffectMediaRequest media = a.media;
    media.frame = 10;
    const AnalysisRequest even(media, slow);
    media.frame = 11;
    check(AnalysisRequest(media, slow).key == even.key, text("Repeated source frames are computed once."));
    slow.reader.timelineRate = FrameRate(24, 1);
    slow.reader.sourceRate = FrameRate(60, 1);
    check(AnalysisRequest(media, slow).frameStep == 3, text("Frames a timeline frame moves on by."));
}

void testSource() {
    using State = AnalysisSource::State;
    Log log;
    std::atomic<int> wantedDone{0};
    std::atomic<int> aheadDone{0};
    const std::size_t one = Side * Side * 2;
    AnalysisSource source([&] { return std::make_unique<FakeAnalysis>(&log); },
                          [&](bool wanted) { ++(wanted ? wantedDone : aheadDone); }, 12 * one);

    // The caller never waits, however long the analysis takes.
    log.setOpen(false);
    QElapsedTimer timer;
    timer.start();
    check(source.frame(requestOf(1)).state == State::Pending, text("Nothing there, nothing to hold."));
    const double asked = milliseconds(timer);
    require(waitFor([&] { return log.taken().size() == 1; }), text("The worker starts."));
    // A scrub while it is busy: only the newest frame is left over.
    timer.restart();
    for (int i = 2; i <= 200; ++i) {
        (void)source.frame(requestOf(i));
    }
    std::printf("analysis source: first request %.3f ms, then %.4f ms each while the worker is busy\n", asked,
                milliseconds(timer) / 199.0);
    check(milliseconds(timer) < 200.0, text("Asking does not wait for the worker."));
    log.setOpen(true);
    require(waitFor([&] { return wantedDone == 2; }), text("The scrub ends."));
    check(log.taken() == std::vector<std::int64_t>{1, 200}, text("A scrub does not queue up."));
    check(source.frame(requestOf(200)).state == State::Exact, text("The last frame is there."));

    // Hold: the nearest finished frame of the stream, not of another one.
    log.setOpen(false);
    AnalysisSource::Picture held = source.frame(requestOf(203));
    check(held.state == State::Held && held.image.constScanLine(0)[0] == 200, text("A neighbour stands in."));
    check(source.frame(requestOf(203, 512)).state == State::Pending, text("Not one of another stream."));
    check(source.frame(requestOf(200 + AnalysisSource::HoldFrames + 1)).state == State::Pending,
          text("Nor one from far away."));
    log.setOpen(true);
    require(waitFor([&] { return wantedDone >= 4; }), text("The wanted frames arrive."));

    // Prefetch: in the order given, after the wanted frame, and a new list
    // replaces the old one.
    log.setOpen(false);
    (void)source.frame(requestOf(300));
    require(waitFor([&] { return log.taken().back() == 300; }), text("Busy with the wanted frame."));
    const std::size_t before = log.taken().size();
    source.prefetch({requestOf(700), requestOf(701)});
    source.prefetch({requestOf(300), requestOf(301), requestOf(302), requestOf(303)});
    (void)source.frame(requestOf(400));
    const int aheadBefore = aheadDone;
    check(!source.isSettled(requestOf(301)), text("Not there yet."));
    log.setOpen(true);
    require(waitFor([&] { return aheadDone - aheadBefore == 3; }), text("The frames ahead arrive."));
    std::vector<std::int64_t> order = log.taken();
    order.erase(order.begin(), order.begin() + static_cast<std::ptrdiff_t>(before));
    check(order == std::vector<std::int64_t>{400, 301, 302, 303}, text("Wanted first, then ahead, nearest first."));
    check(source.isSettled(requestOf(303)) && source.frame(requestOf(302)).state == State::Exact,
          text("Playback finds them finished."));

    // Bounded memory.
    std::vector<AnalysisRequest> many;
    for (int i = 0; i < 40; ++i) {
        many.push_back(requestOf(500 + i));
    }
    const int done = aheadDone;
    source.prefetch(many);
    require(waitFor([&] { return aheadDone - done == 40; }), text("Forty frames."));
    check(source.statistics().cachedBytes <= 12 * one, text("The cache is bounded."));

    // A failure is told once and not tried again: failing nodes must not
    // wake each other.
    const int settled = wantedDone;
    (void)source.frame(requestOf(900));
    require(waitFor([&] { return wantedDone == settled + 1; }), text("The failure arrives."));
    const std::size_t runs = log.taken().size();
    for (int i = 0; i < 20; ++i) {
        check(source.frame(requestOf(900)).state == State::Failed, text("It stays failed."));
    }
    check(source.frame(requestOf(900)).error == QLatin1String("no frame 900") && source.isSettled(requestOf(900)),
          text("The reason is kept with it."));
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    check(log.taken().size() == runs, text("The failed frame is not computed again."));

    // Destroyed with work left: only the running job is finished.
    source.prefetch(many);
}

// Results on the scratch drive: fetched back by the worker, not computed again.
void testSpilledResults(const QString& folder) {
    using State = AnalysisSource::State;
    constexpr int Frames = 32;
    const std::size_t one = Side * Side * 2;
    MemoryTierManager::Settings settings;
    settings.hostBytes = 8 * one;
    settings.scratchDirectory = folder;
    const auto memory = MemoryTierManager::create(settings);
    if (!check(memory->canSpill(), text("No scratch file."))) {
        return;
    }
    Log log;
    std::atomic<int> wantedDone{0};
    std::atomic<int> aheadDone{0};
    AnalysisSource source([&] { return std::make_unique<FakeAnalysis>(&log); },
                          [&](bool wanted) { ++(wanted ? wantedDone : aheadDone); }, 1000 * one, memory);
    std::vector<AnalysisRequest> all;
    for (int i = 0; i < Frames; ++i) {
        all.push_back(requestOf(i));
    }
    source.prefetch(all);
    require(waitFor([&] { return aheadDone == Frames; }), text("The results arrive."));
    require(waitFor([&] { return memory->statistics().spilled >= Frames / 2; }), text("Results move to the drive."));
    int fromDrive = 0;
    bool same = true;
    for (int i = 0; i < Frames; ++i) {
        AnalysisSource::Picture picture = source.frame(requestOf(i));
        if (picture.state != State::Exact) {
            ++fromDrive;
            require(waitFor([&] { return (picture = source.frame(requestOf(i))).state == State::Exact; }),
                    text("A result comes back from the drive."));
        }
        same = same && picture.image.constScanLine(0)[0] == i && picture.image.width() == Side;
    }
    std::printf("analysis source: %d of %d results came from the scratch drive\n", fromDrive, Frames);
    check(fromDrive > 0 && same, text("Results come back unchanged."));
    check(log.taken().size() == Frames, text("A result on the drive is not computed again."));
}

// --- Footage --------------------------------------------------------------------------

// The colours of a graded chart through a codec and back.
void testFootageColors(const QString& folder) {
    QImage chart(640, 360, QImage::Format_RGBA64);
    const QColor colors[4] = {QColor(200, 40, 40), QColor(30, 180, 50), QColor(40, 60, 210), QColor(128, 128, 128)};
    for (int y = 0; y < chart.height(); ++y) {
        for (int x = 0; x < chart.width(); ++x) {
            chart.setPixelColor(x, y, colors[x * 4 / chart.width()]);
        }
    }
    ExportFormat format;
    format.codec = ExportCodec::ProRes4444;
    format.resolution = chart.size();
    format = format.normalized();
    FFmpegVideoEncoder encoder;
    QString error;
    const QString path = folder + QStringLiteral("/chart.mov");
    require(encoder.open(path, format, FrameRate(24, 1), false, &error), error);
    for (int i = 0; i < 6; ++i) {
        require(encoder.encodeVideoFrame(chart, i, &error), error);
    }
    require(encoder.finish(&error), error);
    FootageReader reader;
    FootageReader::Options options;
    options.path = path;
    options.sourceRate = FrameRate(24, 1);
    options.sourceFrameCount = 6;
    options.analysisHeight = 180;
    require(reader.open(options, FootageReader::Samples::Color, &error), error);
    const QImage picture = reader.frame(3);
    require(picture.size() == QSize(320, 180) && picture.format() == QImage::Format_RGBA64, text("Size and format"));
    int worst = 0;
    for (int i = 0; i < 4; ++i) {
        const QColor c = picture.pixelColor(40 + i * 80, 90);
        worst = std::max({worst, std::abs(c.red() - colors[i].red()), std::abs(c.green() - colors[i].green()),
                          std::abs(c.blue() - colors[i].blue())});
    }
    std::printf("footage reader: worst colour difference %d / 255\n", worst);
    check(worst <= 3, text("The matrix and range of the file are used."));
    check(!reader.frame(50).isNull(), text("Past the end the last frame stays."));

    // What the file says about its alpha: the graphics mode of its header.
    using Alpha = VideoMetadata::Alpha;
    const auto alphaOf = [](const QString& file) {
        VideoMetadata metadata;
        (void)VideoProbe::read(file, &metadata);
        return metadata.alpha;
    };
    check(alphaOf(path) == Alpha::Unknown, text("Nothing is invented for a file that says nothing."));
    QFile movie(path);
    require(movie.open(QIODevice::ReadOnly), text("Movie"));
    QByteArray bytes = movie.readAll();
    const qsizetype header = bytes.lastIndexOf("vmhd");
    require(header > 0, text("Video header"));
    const QString marked = folder + QStringLiteral("/marked.mov");
    for (const auto& [mode, alpha] : {std::pair{0x100, Alpha::Straight}, std::pair{0x101, Alpha::Premultiplied},
                                      std::pair{0x102, Alpha::Premultiplied}, std::pair{0x40, Alpha::Unknown}}) {
        bytes[header + 8] = static_cast<char>(mode >> 8);
        bytes[header + 9] = static_cast<char>(mode & 0xFF);
        fxtest::writeFile(marked, bytes);
        check(alphaOf(marked) == alpha, QStringLiteral("QuickTime graphics mode %1").arg(mode, 0, 16));
    }
    fxtest::writeFile(marked, bytes.first(header - 40));
    (void)alphaOf(marked); // cut off: no crash, no endless search
}

// --- Temporal clean plate -----------------------------------------------------------

// A screen with uneven light, folds and marks; an actor with a half
// transparent veil around the body walks across, the camera pans.
struct Shot {
    int width = 480;
    int height = 270;
    double pan = 0.0;   // px per frame
    double walk = 12.0; // px per frame
    float noise = 0.0F;

    void screen(double x, double y, float* c) const {
        const double light = 0.75 + 0.2 * std::sin(x * 0.008) + 0.04 * std::sin(x * 0.11 + y * 0.03);
        const bool mark = std::fmod(x + 4000.0, 96.0) < 7.0 && std::fmod(y + 4000.0, 80.0) < 7.0;
        const double dark = mark ? 0.72 : 1.0;
        c[0] = static_cast<float>(0.08 * light * dark);
        c[1] = static_cast<float>(0.7 * light * dark);
        c[2] = static_cast<float>(0.12 * light * dark);
    }
    float actor(double x, double y, std::int64_t frame) const {
        const double dx = x - (width * 0.5 + (static_cast<double>(frame) - 20.0) * walk);
        const double r = std::hypot(dx, (y - height * 0.6) * 0.7);
        return r < 34.0 ? 1.0F : r < 52.0 ? 0.25F : 0.0F; // body, veil
    }
    QImage plate(std::int64_t frame) const { return render(frame, false); }
    QImage picture(std::int64_t frame) const { return render(frame, true); }

private:
    QImage render(std::int64_t frame, bool withActor) const {
        QImage image(width, height, QImage::Format_RGBA32FPx4);
        std::mt19937 random(static_cast<unsigned>(frame) * 7919U + 1U);
        std::normal_distribution<float> grain(0.0F, 1.0F);
        for (int y = 0; y < height; ++y) {
            auto* row = reinterpret_cast<float*>(image.scanLine(y));
            for (int x = 0; x < width; ++x, row += 4) {
                screen(x + pan * static_cast<double>(frame), y, row);
                const float a = withActor ? actor(x, y, frame) : 0.0F;
                for (int c = 0; c < 3; ++c) {
                    row[c] += (0.45F - row[c]) * a;
                    if (withActor && noise > 0.0F) {
                        row[c] = std::max(0.0F, row[c] + noise * grain(random));
                    }
                }
                row[3] = 1.0F;
            }
        }
        return image;
    }
};

struct PlateError {
    double mean = 0.0;    // behind the actor and the veil
    double covered = 0.0; // share of those pixels without a sample
};
PlateError errorOf(const QImage& plate, const Shot& shot, std::int64_t frame) {
    const QImage found = plate.convertToFormat(QImage::Format_RGBA32FPx4);
    const QImage truth = shot.plate(frame);
    PlateError result;
    double count = 0.0;
    for (int y = 0; y < found.height(); ++y) {
        const auto* a = reinterpret_cast<const float*>(found.constScanLine(y));
        const auto* b = reinterpret_cast<const float*>(truth.constScanLine(y));
        for (int x = 0; x < found.width(); ++x) {
            if (shot.actor(x, y, frame) <= 0.0F) {
                continue;
            }
            count += 1.0;
            if (a[4 * x + 3] < 0.5F) {
                result.covered += 1.0;
                continue;
            }
            for (int c = 0; c < 3; ++c) {
                result.mean += std::abs(static_cast<double>(a[4 * x + c]) - static_cast<double>(b[4 * x + c])) / 3.0;
            }
        }
    }
    result.mean /= std::max(1.0, count - result.covered);
    result.covered /= count;
    return result;
}

void testTemporalPlate() {
    check(TemporalPlate::sampleFrames(20, 10) == std::vector<std::int64_t>{12, 15, 18, 21, 24, 27, 30},
          text("Samples sit on a grid around the frame."));
    check(TemporalPlate::sampleFrames(1, 10).front() == 0, text("None before the start."));
    for (int range = 1; range <= 60; ++range) {
        check(TemporalPlate::sampleFrames(100, range).size() <= 2 * TemporalPlate::SamplesPerSide + 1,
              text("Their number is bounded."));
    }
    const PlateRequest request; // green, +- 10 frames
    constexpr std::int64_t Frame = 20;
    const auto run = [&](const Shot& shot, const char* label, int* used = nullptr) {
        TemporalPlate plate;
        const QImage result = plate.run(request, QString::fromLatin1(label), Frame,
                                        TemporalPlate::sampleFrames(Frame, request.range),
                                        [&](std::int64_t f) { return shot.picture(f); });
        require(!result.isNull(), text("A plate"));
        const PlateError error = errorOf(result, shot, Frame);
        std::printf("temporal plate, %-14s mean error %.4f, covered %4.1f %%, %d samples\n", label, error.mean,
                    error.covered * 100.0, plate.usedSamples());
        if (used) {
            *used = plate.usedSamples();
        }
        return error;
    };
    int used = 0;
    Shot shot;
    const PlateError still = run(shot, "locked off:", &used);
    check(still.mean < 0.004 && still.covered < 0.05 && used == 7, text("The walking actor uncovers the screen."));
    shot.pan = 3.0;
    const PlateError panned = run(shot, "camera pan:", &used);
    check(panned.mean < 0.01 && panned.covered < 0.1 && used >= 5, text("The camera motion is taken out."));
    shot.noise = 0.01F;
    check(run(shot, "pan, noise:").mean < 0.015, text("With sensor noise too."));
    shot = {};
    shot.walk = 0.0;
    const PlateError standing = run(shot, "standing:");
    check(standing.covered > 0.3, text("What no frame shows is not made up."));

    // Another shot behind a cut is left out.
    shot = {};
    Shot other;
    TemporalPlate cut;
    const QImage kept = cut.run(request, QStringLiteral("cut"), Frame, TemporalPlate::sampleFrames(Frame, 10),
                                [&](std::int64_t f) {
                                    if (f < 21) {
                                        return shot.picture(f);
                                    }
                                    QImage bright = other.plate(f);
                                    for (int y = 0; y < bright.height(); ++y) {
                                        auto* row = reinterpret_cast<float*>(bright.scanLine(y));
                                        for (int x = 0; x < bright.width() * 4; ++x) {
                                            row[x] *= x % 4 == 3 ? 1.0F : 1.6F;
                                        }
                                    }
                                    return bright;
                                });
    check(cut.usedSamples() == 3 && errorOf(kept, shot, Frame).mean < 0.004, text("Samples of other light are dropped."));

    // Neighbouring frames share their samples.
    TemporalPlate running;
    int reads = 0;
    QElapsedTimer timer;
    timer.start();
    for (std::int64_t f = 100; f < 112; ++f) {
        (void)running.run(request, QStringLiteral("run"), f, TemporalPlate::sampleFrames(f, 10), [&](std::int64_t g) {
            ++reads;
            Shot small;
            return small.plate(g);
        });
    }
    std::printf("temporal plate: %d pictures read for 12 frames\n", reads);
    check(reads <= 7 + 12 + 4, text("A new frame reads itself and at most one new sample."));
}

// The Clean Plate node with and without neighbouring frames.
void testPlateNode() {
    Shot shot;
    constexpr std::int64_t Frame = 20;
    EffectContext context = fxtest::contextOf({shot.width, shot.height});
    context.sourceFrame = Frame;
    const auto stackOf = [](float temporal, float grain) {
        EffectStack stack;
        const int node = add(stack, "key.plate", {{"temporal", temporal}, {"range", 10.0F}, {"grain", grain}});
        wire(stack, EffectStack::MediaIn, node);
        wire(stack, node, EffectStack::MediaOut);
        return stack;
    };
    const QImage picture = shot.picture(Frame);
    const auto meanError = [&](const QImage& plate) { return errorOf(plate, shot, Frame).mean; };
    const EffectChain plain = stackOf(0.0F, 0.0F).chain(context);
    check(plain.media().empty(), text("Without neighbouring frames the host is not asked."));
    const double spatial = meanError(plain.applyReference(picture));

    const EffectChain chain = stackOf(1.0F, 0.0F).chain(context);
    require(chain.media().size() == 1 && chain.media()[0].plate && chain.media()[0].isAnalysis(),
            text("The node asks for the temporal plate."));
    check(chain.media()[0].frame == Frame && chain.media()[0].plate->range == 10, text("With its settings."));
    check(std::abs(meanError(chain.applyReference(picture)) - spatial) < 1e-9,
          text("Until it is there the result is the spatial one."));
    TemporalPlate builder;
    const QImage found = builder.run(*chain.media()[0].plate, {}, Frame, TemporalPlate::sampleFrames(Frame, 10),
                                     [&](std::int64_t f) { return shot.picture(f); });
    const double temporal = meanError(chain.applyReference(picture, {found.convertToFormat(QImage::Format_RGBA32FPx4)}));
    std::printf("clean plate node, behind the actor: this frame alone %.4f, neighbouring frames %.4f\n", spatial, temporal);
    check(temporal < 0.005 && temporal < spatial * 0.25, text("Neighbouring frames beat the fill."));

    // Grain: the filled area gets the noise of the screen around it.
    shot.noise = 0.02F;
    const QImage noisy = shot.picture(Frame);
    const auto deviation = [&](const QImage& plate) {
        double sum = 0.0;
        int count = 0;
        for (int y = 140; y < 190; ++y) {
            const auto* row = reinterpret_cast<const float*>(plate.constScanLine(y));
            for (int x = shot.width / 2 - 20; x < shot.width / 2 + 20; ++x) {
                const double d = (static_cast<double>(row[4 * x + 1]) - static_cast<double>(row[4 * x + 5])) / std::sqrt(2.0);
                sum += d * d;
                ++count;
            }
        }
        return std::sqrt(sum / count);
    };
    const double smooth = deviation(stackOf(0.0F, 0.0F).chain(context).applyReference(noisy));
    const double grained = deviation(stackOf(0.0F, 1.0F).chain(context).applyReference(noisy));
    std::printf("clean plate node, grain of 0.020 behind the actor: %.4f without, %.4f with Grain\n", smooth, grained);
    check(smooth < 0.004 && std::abs(grained - 0.02) < 0.004, text("The grain has the strength of the camera's."));
}

// --- Both kinds from a file, as the hosts use them ----------------------------------

void testFromFile(const QString& folder) {
    Shot shot;
    shot.width = 1920;
    shot.height = 1080;
    shot.walk = 60.0;
    ExportFormat format;
    format.codec = ExportCodec::ProRes422HQ;
    format.resolution = {shot.width, shot.height};
    format = format.normalized();
    FFmpegVideoEncoder encoder;
    QString error;
    const QString path = folder + QStringLiteral("/shot.mov");
    constexpr int Frames = 24;
    require(encoder.open(path, format, FrameRate(24, 1), false, &error), error);
    {
        // Rendered small and enlarged: writing the file is not the test.
        Shot small;
        for (int i = 0; i < Frames; ++i) {
            require(encoder.encodeVideoFrame(small.picture(i + 8)
                                                 .scaled(shot.width, shot.height, Qt::IgnoreAspectRatio,
                                                         Qt::SmoothTransformation)
                                                 .convertToFormat(QImage::Format_RGBA64),
                                             i, &error),
                    error);
        }
    }
    require(encoder.finish(&error), error);
    const FrameRate rate(24, 1);
    const ColorTransformRequest color;
    const AnalysisFootage footage =
        AnalysisFootage::of(path, {}, {rate, Frames}, rate, FrameRateConversion::Nearest, color);
    const auto matteAt = [&](std::int64_t frame, const QString& model) {
        EffectChain chain;
        require(chain.appendMatte({{}, model, 512, MatteRequest::Range::Unit}, nullptr, frame, MediaFit::Fit),
                text("Matte"));
        return AnalysisRequest(chain.media().front(), footage);
    };
    const auto plateAt = [&](std::int64_t frame) {
        EffectChain chain;
        require(chain.appendPlate({}, frame, MediaFit::Fit), text("Plate"));
        return AnalysisRequest(chain.media().front(), footage);
    };
    std::atomic<int> ready{0};
    FrameAnalyses viewer([&](bool) { ++ready; });
    FrameAnalyses exporter;

    // The recurrent network counts the frames it saw in a row.
    const QString temporal = folder + QStringLiteral("/temporal.param");
    const auto levelOf = [](const std::shared_ptr<const VideoFrameDescriptor>& frame) {
        const QImage image = frame->toCpuImage().convertToFormat(QImage::Format_RGBA32FPx4);
        return std::lround(reinterpret_cast<const float*>(image.constScanLine(image.height() / 2))[4 * (image.width() / 2)] *
                           8.0F);
    };
    const AnalysisRequest first = matteAt(0, temporal);
    FrameAnalyses::Picture picture = viewer.frame(first);
    check(picture.state == AnalysisSource::State::Pending && picture.frame && levelOf(picture.frame) == 0,
          text("Until the first matte is there the picture is transparent, not unkeyed."));
    std::vector<AnalysisRequest> ahead;
    for (int i = 1; i <= 5; ++i) {
        ahead.push_back(matteAt(i, temporal));
    }
    viewer.prefetch(ahead);
    require(waitFor([&] { return viewer.isSettled(ahead.back()); }), text("The mattes ahead arrive."));
    check(levelOf(viewer.frame(ahead.back()).frame) == 6, text("Prefetch keeps the order recurrent networks need."));
    for (int i = 0; i <= 2; ++i) {
        const auto exact = exporter.compute(matteAt(i, temporal), &error);
        require(exact != nullptr, error);
        check(levelOf(exact) == i + 1, text("The export runs through the states in order."));
        check(exact->colorState == VideoFrameDescriptor::ColorState::Working, text("A matte is no colour."));
    }
    // A trimap from the masks of the node.
    EffectChain guided;
    auto guides = std::make_shared<MatteGuides>();
    EffectChain left;
    require(left.append({EffectKernel::Keyer, {1.0F, 0.08F, 0.7F, 0.12F, 0.25F, 0.1F, 0.0F, 0.0F, 0.0F}}), text("Key"));
    guides->core = std::make_shared<const EffectChain>(std::move(left));
    require(guided.appendMatte({{}, folder + QStringLiteral("/packed.param"), 512, MatteRequest::Range::Unit}, guides, 4,
                               MediaFit::Fit), text("Guided"));
    const auto trimapped = exporter.compute(AnalysisRequest(guided.media().front(), footage), &error);
    require(trimapped != nullptr, error);
    const QImage trimap = trimapped->toCpuImage().convertToFormat(QImage::Format_RGBA32FPx4);
    const auto valueAt = [&](double u, double v) {
        return reinterpret_cast<const float*>(trimap.constScanLine(static_cast<int>(v * trimap.height())))
            [4 * static_cast<int>(u * trimap.width())];
    };
    // Frame 4 of the file is frame 12 of the shot: the actor at 144 of 480.
    check(std::abs(valueAt(0.3, 0.6) - 1.0F) < 0.01F && std::abs(valueAt(0.9, 0.2) - 0.5F) < 0.01F,
          text("Core is foreground, the rest unknown."));
    // A mask that needs another picture is refused with a reason.
    EffectChain foreign;
    require(foreign.appendMedia({QStringLiteral("other.mov"), 4}, MediaFit::Fit), text("Media"));
    auto bad = std::make_shared<MatteGuides>();
    bad->trimap = std::make_shared<const EffectChain>(foreign);
    EffectChain refused;
    require(refused.appendMatte({{}, folder + QStringLiteral("/packed.param"), 512}, bad, 4, MediaFit::Fit), text("R"));
    error.clear();
    check(!exporter.compute(AnalysisRequest(refused.media().front(), footage), &error) && !error.isEmpty(),
          text("Masks from other footage are refused."));

    // Clean plates: the same picture in the viewer and in the export.
    require(!!exporter.compute(plateAt(11), &error), error);
    QElapsedTimer timer;
    timer.start();
    std::shared_ptr<const VideoFrameDescriptor> plate;
    for (int i = 12; i < 18; ++i) {
        plate = exporter.compute(plateAt(i), &error);
        require(plate != nullptr, error);
    }
    std::printf("temporal plate from 1080p ProRes: %.1f ms per frame\n", milliseconds(timer) / 6.0);
    check(plate->size == QSize(960, 540), text("Plates are computed at a bounded size."));
    const QImage exported = plate->toCpuImage();
    (void)viewer.frame(plateAt(17));
    require(waitFor([&] { return viewer.isSettled(plateAt(17)); }), text("The plate arrives."));
    const FrameAnalyses::Picture shown = viewer.frame(plateAt(17));
    require(shown.state == AnalysisSource::State::Exact && shown.frame, text("Exact"));
    check(shown.frame->toCpuImage() == exported, text("Viewer and export compute the same plate."));
    check(viewer.frame(plateAt(16)).state == AnalysisSource::State::Held, text("A neighbour stands in while it plays."));
}

} // namespace

int main(int argc, char* argv[]) {
    QGuiApplication application(argc, argv);
    QTemporaryDir folder;
    require(folder.isValid(), text("Temporary folder"));
    (void)fxtest::writeTemporalModel(folder.path());
    (void)fxtest::writePackedTrimapModel(folder.path());
    testRequests();
    testSource();
    {
        const QTemporaryDir scratch;
        testSpilledResults(scratch.path());
    }
    testFootageColors(folder.path());
    testTemporalPlate();
    testPlateNode();
    testFromFile(folder.path());
    return fxtest::finish("frame_analysis_tests");
}
