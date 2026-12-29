#include "Film.h"

#include "App/Export/TimelineFrameProducer.h"
#include "App/Export/VideoExportDialog.h"
#include "backend/Export/Encode/FFmpegVideoEncoder.h"
#include "backend/Export/Render/ExportPictureRenderer.h"
#include "backend/ImageRendering/CpuVideoFrameRenderer.h"
#include "backend/RenderCore/Scene3D/SceneFrameSource.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QPushButton>
#include <QThread>

#include <algorithm>
#include <cmath>
#include <cstdio>

#ifdef Q_OS_WIN
#include <windows.h>

#include <psapi.h>
#endif

namespace production {

Film::Film(const char* name, const QSize& size, const FrameRate& rate) : name_(QLatin1String(name)), size_(size), rate_(rate) {
    std::printf("== %s\n", name);
    require(directory_.isValid(), "a directory for the job");
    request_.frameRate = rate;
    request_.timelineSize = size;
    request_.format.codec = ExportCodec::ProRes4444;
    request_.format.container = QStringLiteral("mov");
    request_.format.resolution = size;
}

QString Film::shoot(const char* file, int frames, const std::function<QImage(int)>& picture) {
    const QString path = directory_.filePath(QLatin1String(file));
    FFmpegVideoEncoder encoder;
    ExportFormat format;
    format.codec = ExportCodec::ProRes4444;
    format.container = QStringLiteral("mov");
    format.resolution = size_;
    format = format.normalized();
    QString error;
    require(encoder.open(path, format, rate_, false, &error), error);
    for (int frame = 0; frame < frames; ++frame) {
        require(encoder.encodeVideoFrame(picture(frame).convertToFormat(QImage::Format_RGB32), frame, &error), error);
    }
    require(encoder.finish(&error), error);
    request_.mediaTypes.insert(path, QStringLiteral("video"));
    request_.mediaTimebases.insert(path, {rate_, frames});
    request_.pictures.insert(path, PictureShape{size_, 1.0, {}});
    return path;
}

QString Film::still(const char* file, const QImage& picture) {
    const QString path = directory_.filePath(QLatin1String(file));
    require(picture.save(path), path);
    request_.stillMedia.insert(path, picture);
    request_.mediaTypes.insert(path, QStringLiteral("image"));
    request_.pictures.insert(path, PictureShape{picture.size(), 1.0, {}});
    return path;
}

TimelineClip& Film::add(const QString& source, int start, int length, EffectStack effects, int track) {
    // As a project keeps it: written and read again.
    const EffectStack read = EffectStack::fromJson(QJsonDocument::fromJson(QJsonDocument(effects.toJson()).toJson()).array());
    check(read == effects, name_ + QStringLiteral(": the graph survives the project file"));
    TimelineClip clip;
    clip.id = static_cast<int>(clips_.size()) + 1;
    clip.trackId = track;
    clip.sourcePath = source.toStdString();
    clip.startFrame = start;
    clip.durationFrames = length;
    if (const auto media = request_.mediaTimebases.constFind(source); media != request_.mediaTimebases.cend()) {
        clip.sourceRate = media->rate;
        clip.sourceFrameCount = media->frameCount;
    }
    if (!read.isEmpty()) {
        clip.effects = std::make_shared<const EffectStack>(read);
    }
    clips_.push_back(std::move(clip));
    request_.totalFrames = std::max(request_.totalFrames, start + length);
    return clips_.back();
}

TimelineClip& Film::sound(const QString& source, int start, int length, int track) {
    TimelineClip clip;
    clip.id = static_cast<int>(clips_.size()) + 1;
    clip.trackId = track;
    clip.sourcePath = source.toStdString();
    clip.startFrame = start;
    clip.durationFrames = length;
    clip.sourceRate = FrameRate(48000, 1);
    clips_.push_back(std::move(clip));
    request_.totalFrames = std::max(request_.totalFrames, start + length);
    return clips_.back();
}

TimelineModel Film::timeline() const { return TimelineModel::of(clips_); }

double Film::exportOnce() {
    VideoExportRequest request = request_;
    request.timeline = timeline();
    QElapsedTimer timer;
    timer.start();
    // The dialog of the program: its label, bar and button live on this thread.
    VideoExportDialog dialog(std::move(request), file_);
    dialog.show();
    auto* button = dialog.findChild<QPushButton*>();
    require(button != nullptr, "the dialog has its button");
    const QString cancel = button->text();
    QElapsedTimer turn;
    double longest = 0.0;
    while (button->text() == cancel) {
        turn.start();
        QCoreApplication::processEvents(QEventLoop::AllEvents, 1);
        longest = std::max(longest, static_cast<double>(turn.nsecsElapsed()) / 1e6);
        QThread::msleep(1);
        require(timer.elapsed() < 180000, name_ + QStringLiteral(": the export does not end"));
    }
    const double took = static_cast<double>(timer.elapsed());
    QStringList said;
    for (const QLabel* label : dialog.findChildren<QLabel*>()) {
        said << label->text();
    }
    require(dialog.succeeded(), name_ + QStringLiteral(": ") + said.join(QStringLiteral(" / ")));
    check(said.join(QString()).contains(QStringLiteral("Export complete (GPU")), name_ + QStringLiteral(": every frame comes from the GPU: ") + said.join(QStringLiteral(" / ")));
    longestTurnMs_ = longest;
    return took / request_.totalFrames;
}

void Film::finish(const Budget& budget, bool twice) {
    decoder_.reset();
    file_ = directory_.filePath(QStringLiteral("finished.mov"));
    frameMs_ = exportOnce();
    double turn = longestTurnMs_;
    QString memory;
    if (twice) {
        // What the first one leaves are caches; from then on nothing may pile up.
        // One comparison can catch a cache or the heap at a bad moment; a leak grows every time.
        exportOnce();
        double grown = budget.growthMb;
        for (int again = 0; again < 3 && grown >= budget.growthMb; ++again) {
            const double before = privateMb();
            exportOnce();
            grown = privateMb() - before;
            turn = std::max(turn, longestTurnMs_);
        }
        memory = QStringLiteral(", %1 MB more after another export").arg(grown, 0, 'f', 1);
        check(grown < budget.growthMb, name_ + QStringLiteral(": memory grows by %1 MB with every export").arg(grown));
    }
    std::printf("   %d frames, %.1f ms a frame, longest turn of the GUI thread %.2f ms%s\n", request_.totalFrames, frameMs_, turn, qPrintable(memory));
    check(frameMs_ < budget.frameMs, name_ + QStringLiteral(": %1 ms a frame").arg(frameMs_));
    check(turn < 50.0, name_ + QStringLiteral(": the GUI thread stands still for %1 ms").arg(turn));
    if (const QString shots = qEnvironmentVariable("FX_UI_GRAB"); !shots.isEmpty()) {
        for (const double share : {0.15, 0.45, 0.85}) {
            const int index = static_cast<int>(share * request_.totalFrames);
            frame(index).save(QDir(shots).filePath(QStringLiteral("job-%1-%2.png").arg(name_.section(QLatin1Char(' '), 0, 0)).arg(index)));
        }
    }
}

QImage Film::numbers(const QString& source, const EffectStack& graph, int frame) const {
    TimelineClip clip;
    clip.id = 1;
    clip.trackId = 1;
    clip.sourcePath = source.toStdString();
    clip.durationFrames = frame + 1;
    clip.effects = std::make_shared<const EffectStack>(graph);
    VideoExportRequest request = request_;
    request.timeline = TimelineModel::of({clip});
    request.totalFrames = frame + 1;
    TimelineFrameProducer producer(std::move(request), [](const QString&) {});
    std::vector<ExportLayer> layers(1);
    ExportJob job;
    QString error;
    require(producer.prepare(&layers, std::atomic<bool>(false), &error) && producer.produce(frame, 0, nullptr, &job, &error), error);
    SceneFrameSource scenes(std::make_unique<ExportPictureRenderer>(VulkanContext::Queue::Graphics, nullptr), VulkanContext::Queue::Graphics);
    SceneFrameSource::Settings seen;
    seen.renderSize = size_;
    scenes.setSettings(seen);
    for (const ExportJob::Scene& scene : job.scenes) {
        job.picture.primaryMedia[scene.slot].video = scenes.frame(scene.request, *scene.footage);
        require(job.picture.primaryMedia[scene.slot].video != nullptr, scenes.lastError());
    }
    job.picture.data = true;
    ExportRenderSettings settings;
    settings.outputSize = size_;
    settings.outputBits = 32;
    VulkanExportRenderer renderer;
    QImage result;
    require(renderer.configure(settings, &error) && renderer.render(job.picture, &result, &error), error);
    return result;
}

QImage Film::frame(int index, bool deep) {
    QString error;
    if (!decoder_) {
        decoder_ = std::make_unique<VideoStreamDecoder>(VideoStreamDecoder::Options{});
        require(decoder_->open(file_, &error), error);
    }
    DecodedFrame decoded;
    require(decoder_->frameAt(rate_.timeOfFrame(index).toMicroseconds(), &decoded, &error), error);
    return deep ? CpuVideoFrameRenderer::renderVideoFrame(decoded.picture, true) : CpuVideoFrameRenderer::renderVideoFrame(decoded.picture).convertToFormat(QImage::Format_RGB32);
}

QImage painted(const QSize& size, const std::function<QColor(int, int)>& colour) {
    QImage image(size, QImage::Format_RGB32);
    for (int y = 0; y < size.height(); ++y) {
        auto* row = reinterpret_cast<QRgb*>(image.scanLine(y));
        for (int x = 0; x < size.width(); ++x) {
            row[x] = colour(x, y).rgb();
        }
    }
    return image;
}

QImage gradient(const QSize& size, const QColor& above, const QColor& below) {
    return painted(size, [&](int, int y) {
        const double t = static_cast<double>(y) / size.height();
        const auto mix = [t](int a, int b) { return static_cast<int>(std::lround(a + (b - a) * t)); };
        return QColor(mix(above.red(), below.red()), mix(above.green(), below.green()), mix(above.blue(), below.blue()));
    });
}

Rgb mean(const QImage& image, const QRect& area) {
    const QRect inside = area.intersected(image.rect());
    Rgb sum{};
    for (int y = inside.top(); y <= inside.bottom(); ++y) {
        const auto* row = reinterpret_cast<const QRgb*>(image.constScanLine(y));
        for (int x = inside.left(); x <= inside.right(); ++x) {
            sum[0] += qRed(row[x]);
            sum[1] += qGreen(row[x]);
            sum[2] += qBlue(row[x]);
        }
    }
    const double count = std::max(1, inside.width() * inside.height());
    return {sum[0] / count, sum[1] / count, sum[2] / count};
}

double luma(const Rgb& colour) { return 0.2126 * colour[0] + 0.7152 * colour[1] + 0.0722 * colour[2]; }

double apart(const QImage& a, const QImage& b, const QRect& area) {
    require(a.size() == b.size(), "pictures of one size");
    const QRect inside = area.intersected(a.rect());
    double sum = 0.0;
    for (int y = inside.top(); y <= inside.bottom(); ++y) {
        const auto* p = reinterpret_cast<const QRgb*>(a.constScanLine(y));
        const auto* q = reinterpret_cast<const QRgb*>(b.constScanLine(y));
        for (int x = inside.left(); x <= inside.right(); ++x) {
            sum += std::abs(qRed(p[x]) - qRed(q[x])) + std::abs(qGreen(p[x]) - qGreen(q[x])) + std::abs(qBlue(p[x]) - qBlue(q[x]));
        }
    }
    return sum / 3.0 / std::max(1, inside.width() * inside.height());
}

Change changed(const QImage& a, const QImage& b, int step) {
    require(a.size() == b.size(), "pictures of one size");
    Change result;
    int count = 0;
    for (int y = 0; y < a.height(); ++y) {
        const auto* p = reinterpret_cast<const QRgb*>(a.constScanLine(y));
        const auto* q = reinterpret_cast<const QRgb*>(b.constScanLine(y));
        for (int x = 0; x < a.width(); ++x) {
            if (std::abs(qRed(p[x]) - qRed(q[x])) + std::abs(qGreen(p[x]) - qGreen(q[x])) + std::abs(qBlue(p[x]) - qBlue(q[x])) > step) {
                ++count;
                result.box = result.box.united(QRect(x, y, 1, 1));
            }
        }
    }
    result.share = static_cast<double>(count) / (a.width() * a.height());
    return result;
}

int both(GraphWriter& w, int first, int second) {
    const int merge = w.node("scene3d.merge");
    w.wire(first, merge);
    w.wire(second, merge, EffectPorts::Second);
    return merge;
}

int nodeOf(const EffectStack& stack, const char* effect, int occurrence) {
    for (const EffectInstance& node : stack.instances()) {
        if (node.effectId == QLatin1String(effect) && occurrence-- == 0) {
            return node.nodeId;
        }
    }
    require(false, QStringLiteral("the graph has no %1").arg(QLatin1String(effect)));
    return 0;
}

double privateMb() {
#ifdef Q_OS_WIN
    PROCESS_MEMORY_COUNTERS_EX counters{};
    GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof(counters));
    return static_cast<double>(counters.PrivateUsage) / (1024.0 * 1024.0);
#else
    return 0.0;
#endif
}

} // namespace production
