// Renders a project without its window, for long films and render farms:
//
//   render_project <project> <out.mov|.mp4|.mxf>  [--codec prores422hq] [--size 3840x2160]
//   render_project <project> <out.mov|.mp4|.mxf>  --parts 12 --memory 3   in parts; started again it goes on after the last one
//   render_project <project> <directory> --frames 0,24,100-110   PNG pictures as the viewer shows them
//   render_project --catalog <file.json>          every node with its ports and values, for scripts that write projects
//
// Simulations run at full size along with the frames before them, so pictures from the
// middle of a clip are those of the film.

#include "App/Export/ExportCheck.h"
#include "App/Export/TimelineFrameProducer.h"
#include "App/Export/VideoExport.h"
#include "App/MainWindow.h"
#include "App/Theme/AppTheme.h"
#include "backend/Effects/Catalog/EffectCatalog.h"
#include "backend/Effects/Stack/EffectStack.h"
#include "backend/ImageIO/StillImageReader.h"

#include <QApplication>
#include <QCommandLineParser>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QHash>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTimer>

#include <algorithm>
#include <atomic>
#include <cstdio>

namespace {

int fail(const QString& why) {
    std::fprintf(stderr, "render_project: %s\n", qPrintable(why));
    return 1;
}

int writeCatalog(const QString& path) {
    QJsonObject nodes;
    for (const EffectDefinition* effect : EffectCatalog::instance().all()) {
        QJsonArray parameters;
        int at = 0;
        const EffectInstance fresh = EffectStack::instanceOf(effect->id());
        for (const EffectParameter& parameter : effect->parameters()) {
            const bool number = parameter.floatCount() > 0;
            QJsonObject object{{"id", parameter.id}, {"at", number ? at : -1}, {"floats", parameter.floatCount()}, {"line", parameter.line},
                               {"min", static_cast<double>(parameter.minimum)}, {"max", static_cast<double>(parameter.maximum)}};
            if (!parameter.choices.isEmpty()) {
                object.insert("choices", QJsonArray::fromStringList(parameter.choices));
            }
            parameters.append(object);
            at += parameter.floatCount();
        }
        QJsonArray defaults;
        for (const float value : fresh.values) {
            defaults.append(static_cast<double>(value));
        }
        QJsonArray ports;
        for (const EffectPort& port : effect->inputPorts()) {
            ports.append(QJsonObject{{"index", port.index}, {"label", port.label}, {"required", port.required}});
        }
        nodes.insert(effect->id(), QJsonObject{{"name", effect->name()}, {"parameters", parameters}, {"defaults", defaults}, {"ports", ports}, {"text", fresh.text}});
    }
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        return fail(file.errorString());
    }
    file.write(QJsonDocument(nodes).toJson());
    return 0;
}

// "0,24,100-110" in rising order, each once.
std::vector<qint64> framesOf(const QString& list, qint64 total) {
    std::vector<qint64> frames;
    for (const QString& part : list.split(QLatin1Char(','), Qt::SkipEmptyParts)) {
        const qint64 first = part.section(QLatin1Char('-'), 0, 0).toLongLong();
        const qint64 last = part.contains(QLatin1Char('-')) ? part.section(QLatin1Char('-'), 1, 1).toLongLong() : first;
        for (qint64 frame = std::max<qint64>(0, first); frame <= last && frame < total; ++frame) {
            frames.push_back(frame);
        }
    }
    std::sort(frames.begin(), frames.end());
    frames.erase(std::unique(frames.begin(), frames.end()), frames.end());
    return frames;
}

// Some frames of a timeline as if they were all of it.
class Picked final : public ExportFrameProducer {
public:
    Picked(std::unique_ptr<ExportFrameProducer> all, std::vector<qint64> frames) : all_(std::move(all)), frames_(std::move(frames)) {}
    bool prepare(std::vector<ExportLayer>* layers, const std::atomic<bool>& cancelled, QString* error) override { return all_->prepare(layers, cancelled, error); }
    bool produce(qint64 frame, std::size_t layer, const std::shared_ptr<VulkanHostFramePool>& memory, ExportJob* job, QString* error) override {
        const bool made = all_->produce(frames_[static_cast<std::size_t>(frame)], layer, memory, job, error);
        job->frame = frame;
        return made;
    }

private:
    std::unique_ptr<ExportFrameProducer> all_;
    std::vector<qint64> frames_;
};

// An ExportPipeline or a VideoExport.
template <typename Pipeline>
QString run(Pipeline& pipeline, const std::atomic<bool>& done, qint64 total) {
    QElapsedTimer clock;
    clock.start();
    pipeline.start();
    QEventLoop loop;
    QTimer poll;
    qint64 told = -1;
    QObject::connect(&poll, &QTimer::timeout, [&] {
        const qint64 now = pipeline.encodedFrames();
        if (now != told && (now == total || now - told >= std::max<qint64>(1, total / 20))) {
            std::printf("%lld/%lld  %.1f s\n", static_cast<long long>(now), static_cast<long long>(total), static_cast<double>(clock.elapsed()) / 1000.0);
            told = now;
        }
        if (done.load()) {
            loop.quit();
        }
    });
    poll.start(50);
    loop.exec();
    return pipeline.result().succeeded ? QString() : pipeline.result().error + QLatin1Char(' ');
}

} // namespace

int main(int argc, char* argv[]) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    QApplication application(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("render_project"));
    QCommandLineParser parser;
    parser.addPositionalArgument(QStringLiteral("project"), QStringLiteral("a .yosuvfx file"));
    parser.addPositionalArgument(QStringLiteral("output"), QStringLiteral("a video, or a directory with --frames"));
    const QCommandLineOption catalog(QStringLiteral("catalog"), QStringLiteral("write the node catalog"), QStringLiteral("file"));
    const QCommandLineOption picked(QStringLiteral("frames"), QStringLiteral("only these, as PNG"), QStringLiteral("list"));
    const QCommandLineOption codec(QStringLiteral("codec"), QStringLiteral("codec of a video"), QStringLiteral("id"), QStringLiteral("prores422hq"));
    const QCommandLineOption size(QStringLiteral("size"), QStringLiteral("WxH, else that of the timeline"), QStringLiteral("size"));
    const QCommandLineOption depth(QStringLiteral("depth"), QStringLiteral("bits per channel"), QStringLiteral("bits"), QStringLiteral("10"));
    const QCommandLineOption parts(QStringLiteral("parts"), QStringLiteral("a video is written in so many parts (2-99), 0: a new one every few minutes; started again it goes on"),
                                   QStringLiteral("count"), QStringLiteral("0"));
    const QCommandLineOption memory(QStringLiteral("memory"), QStringLiteral("most RAM for states of simulations and cached frames; the rest goes to the drive"),
                                    QStringLiteral("GB"), QStringLiteral("3"));
    const QCommandLineOption sound(QStringLiteral("sound"), QStringLiteral("codec of the sound (pcm24, pcm32f, aac, ac3, eac3, opus), as far as the container carries it"),
                                   QStringLiteral("id"));
    const QCommandLineOption alpha(QStringLiteral("alpha"), QStringLiteral("what is empty stays see-through, with codecs that can (prores4444, prores4444xq, ffv1, exr)"));
    const QCommandLineOption channels(QStringLiteral("channels"), QStringLiteral("project: all channels of its mix, stereo: the downmix"),
                                      QStringLiteral("layout"), QStringLiteral("project"));
    parser.addOptions({catalog, picked, codec, size, depth, parts, memory, sound, channels, alpha});
    parser.addHelpOption();
    parser.process(application);
    if (parser.isSet(catalog)) {
        return writeCatalog(parser.value(catalog));
    }
    const QStringList places = parser.positionalArguments();
    if (places.size() != 2) {
        parser.showHelp(1);
    }
    // Neither the workspace nor the autosaves of the user.
    QTemporaryDir own;
    QStandardPaths::setTestModeEnabled(true);
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, own.path());
    AppTheme::apply(application);

    auto window = std::make_unique<MainWindow>();
    window->showNoPictures();
    if (!window->openProjectPath(places[0])) {
        return fail(QStringLiteral("%1 does not open").arg(places[0]));
    }
    VideoExportRequest request = window->exportRequest();
    request.identity = window->exportIdentity();
    request.parts = parser.value(parts).toInt();
    request.mostHostBytes = static_cast<std::uint64_t>(std::max(parser.value(memory).toDouble(), 0.25) * static_cast<double>(std::uint64_t(1) << 30));
    window.reset(); // its viewer has the whole scene on the GPU as well
    const QStringList edges = parser.value(size).split(QLatin1Char('x'));
    request.format.resolution = edges.size() == 2 ? QSize(edges[0].toInt(), edges[1].toInt()) : request.timelineSize;
    for (const std::vector<ExportIssue>& issues : {ExportCheck::offlineMedia(request), ExportCheck::openGraphs(request)}) {
        for (const ExportIssue& issue : issues) {
            std::fprintf(stderr, "Warning: %s\n", qPrintable(issue.text));
        }
    }
    std::atomic<bool> done{false};
    ExportPipeline::Events events{[](const QString& line) { std::printf("%s\n", qPrintable(line)); }, [&done] { done.store(true); }};

    // Pictures one after the other, whichever they are.
    const auto some = [&](const std::vector<qint64>& frames, const QString& path) {
        ExportPipelineSettings settings;
        settings.path = path;
        settings.frameRate = request.frameRate;
        settings.totalFrames = static_cast<qint64>(frames.size());
        settings.mostHostBytes = request.mostHostBytes;
        settings.scenes = request.scene3d.sourceSettings(request.format.resolution, false);
        auto producer = std::make_unique<TimelineFrameProducer>(std::move(request), events.status);
        settings.format = producer->format();
        settings.color = producer->color();
        settings.scenes.color = settings.color;
        ExportPipeline pipeline(std::move(settings), std::make_unique<Picked>(std::move(producer), frames), std::move(events));
        return run(pipeline, done, static_cast<qint64>(frames.size()));
    };

    if (!parser.isSet(picked)) {
        request.format.codec = exportCodecFromId(parser.value(codec));
        request.format.container = places[1].section(QLatin1Char('.'), -1);
        request.format.bitDepth = parser.value(depth).toInt();
        request.format.alpha = parser.isSet(alpha);
        request.format.audio = exportAudioFor(request.format.container, parser.value(sound),
                                              parser.value(channels) == QStringLiteral("stereo") ? SpeakerLayout::Stereo : request.audioMix.layout());
        const qint64 total = request.totalFrames;
        const std::unique_ptr<VideoExport> pipeline = makeVideoExport(std::move(request), places[1], std::move(events));
        const QString error = pipeline ? run(*pipeline, done, total) : QStringLiteral("nothing to render");
        return error.isEmpty() ? 0 : fail(error);
    }

    const std::vector<qint64> frames = framesOf(parser.value(picked), request.totalFrames);
    if (frames.empty()) {
        return fail(QStringLiteral("none of these frames"));
    }
    request.format.codec = ExportCodec::OpenExr;
    request.format.container = QStringLiteral("exr");
    request.format.bitDepth = 16;
    request.format = request.format.normalized();
    request.color.floatPrecision = true;
    if (const QString error = some(frames, own.filePath(QStringLiteral("p.exr"))); !error.isEmpty()) {
        return fail(error);
    }
    const QStringList made = QDir(own.path()).entryList({QStringLiteral("*.exr")}, QDir::Files, QDir::Name);
    QDir().mkpath(places[1]);
    for (qsizetype i = 0; i < made.size() && i < static_cast<qsizetype>(frames.size()); ++i) {
        const StillImageReader::Picture read = StillImageReader::read(own.filePath(made[i]));
        if (!read.ok()) {
            return fail(read.error);
        }
        QImage picture = read.image;
        picture.convertTo(QImage::Format_RGB888);
        picture.save(QDir(places[1]).filePath(QStringLiteral("%1.png").arg(frames[static_cast<std::size_t>(i)], 5, 10, QLatin1Char('0'))));
    }
    return 0;
}
