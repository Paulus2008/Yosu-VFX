#include "Suites.h"

#include "App/Export/ExportCheck.h"
#include "App/Export/ExportCheckDialog.h"
#include "App/Export/VideoExportDialog.h"
#include "Support/MediaFixtures.h"
#include "Support/StartingTracks.h"
#include "Support/TestCheck.h"
#include "backend/Captions/CaptionReader.h"
#include "backend/Export/Encode/FFmpegVideoEncoder.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/pixdesc.h>
}

#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTest>

#include <algorithm>
#include <cmath>
#include <vector>

using namespace fxtest;

namespace {

struct Delivered {
    QString codec;
    QString pixelFormat;
    int profile = -1;
    int frames = 0; // decoded
    AVColorPrimaries primaries = AVCOL_PRI_UNSPECIFIED;
    AVColorTransferCharacteristic transfer = AVCOL_TRC_UNSPECIFIED;
    AVColorSpace matrix = AVCOL_SPC_UNSPECIFIED;
    QString timecode;
    bool timecodeTrack = false;
    QString subtitles; // codec
    QString language;
    double grey = 0.0; // of the luma in the middle, share of its largest code
};

QString tag(const AVDictionary* metadata, const char* name) {
    const AVDictionaryEntry* entry = av_dict_get(metadata, name, nullptr, 0);
    return entry ? QString::fromUtf8(entry->value) : QString();
}

Delivered look(const QString& path) {
    Delivered result;
    AVFormatContext* file = nullptr;
    if (avformat_open_input(&file, path.toUtf8().constData(), nullptr, nullptr) < 0 || avformat_find_stream_info(file, nullptr) < 0) {
        avformat_close_input(&file);
        return result;
    }
    result.timecode = tag(file->metadata, "timecode");
    for (unsigned int i = 0; i < file->nb_streams; ++i) {
        const AVStream& stream = *file->streams[i];
        if (stream.codecpar->codec_type == AVMEDIA_TYPE_DATA && stream.codecpar->codec_tag == MKTAG('t', 'm', 'c', 'd')) {
            result.timecodeTrack = true;
        }
        if (stream.codecpar->codec_type == AVMEDIA_TYPE_SUBTITLE) {
            result.subtitles = QString::fromLatin1(avcodec_get_name(stream.codecpar->codec_id));
            result.language = tag(stream.metadata, "language");
        }
        if (const QString own = tag(stream.metadata, "timecode"); !own.isEmpty() && result.timecode.isEmpty()) {
            result.timecode = own;
        }
    }
    const AVCodec* codec = nullptr;
    const int video = av_find_best_stream(file, AVMEDIA_TYPE_VIDEO, -1, -1, &codec, 0);
    if (video >= 0) {
        AVCodecContext* decoder = avcodec_alloc_context3(codec);
        avcodec_parameters_to_context(decoder, file->streams[video]->codecpar);
        avcodec_open2(decoder, codec, nullptr);
        AVPacket* packet = av_packet_alloc();
        AVFrame* frame = av_frame_alloc();
        const auto drain = [&](const AVPacket* next) {
            avcodec_send_packet(decoder, next);
            while (avcodec_receive_frame(decoder, frame) >= 0) {
                ++result.frames;
                result.pixelFormat = QString::fromLatin1(av_get_pix_fmt_name(static_cast<AVPixelFormat>(frame->format)));
                result.primaries = frame->color_primaries;
                result.transfer = frame->color_trc;
                result.matrix = frame->colorspace;
                const int bits = av_pix_fmt_desc_get(static_cast<AVPixelFormat>(frame->format))->comp[0].depth;
                const std::uint8_t* row = frame->data[0] + static_cast<std::ptrdiff_t>(frame->height / 2) * frame->linesize[0];
                const int code = bits > 8 ? reinterpret_cast<const std::uint16_t*>(row)[frame->width / 2] : row[frame->width / 2];
                result.grey = static_cast<double>(code) / ((1 << bits) - 1);
            }
        };
        while (av_read_frame(file, packet) >= 0) {
            if (packet->stream_index == video) {
                drain(packet);
            }
            av_packet_unref(packet);
        }
        drain(nullptr);
        const AVCodecParameters& parameters = *file->streams[video]->codecpar;
        result.codec = QString::fromLatin1(avcodec_get_name(parameters.codec_id));
        result.profile = parameters.profile;
        // What the container says, where the stream does not.
        result.primaries = result.primaries == AVCOL_PRI_UNSPECIFIED ? parameters.color_primaries : result.primaries;
        result.transfer = result.transfer == AVCOL_TRC_UNSPECIFIED ? parameters.color_trc : result.transfer;
        result.matrix = result.matrix == AVCOL_SPC_UNSPECIFIED ? parameters.color_space : result.matrix;
        av_frame_free(&frame);
        av_packet_free(&packet);
        avcodec_free_context(&decoder);
    }
    avformat_close_input(&file);
    return result;
}

bool encode(const QString& path, const ExportFormat& format, const ExportDelivery& delivery, const FrameRate& rate, int frames) {
    FFmpegVideoEncoder encoder;
    encoder.setDelivery(delivery);
    QString error;
    bool ok = encoder.open(path, format, rate, false, &error);
    QImage picture(format.resolution, QImage::Format_RGBA64);
    picture.fill(QColor::fromRgbF(0.5F, 0.5F, 0.5F));
    for (int frame = 0; ok && frame < frames; ++frame) {
        ok = encoder.encodeVideoFrame(picture, frame, &error);
    }
    ok = ok && encoder.finish(&error);
    return check(ok, QFileInfo(path).fileName() + ": " + error);
}

ExportFormat formatOf(ExportCodec codec, const char* container = "") {
    ExportFormat format;
    format.codec = codec;
    format.container = QLatin1String(container);
    format.resolution = QSize(512, 288);
    return format.normalized();
}

void testCodecs(const QTemporaryDir& directory) {
    struct Case {
        ExportCodec codec;
        int profile;
        const char* pixelFormat;
    };
    const Case cases[] = {
        {ExportCodec::ProRes422Proxy, AV_PROFILE_PRORES_PROXY, "yuv422p10le"}, {ExportCodec::ProRes422LT, AV_PROFILE_PRORES_LT, "yuv422p10le"},
        {ExportCodec::ProRes422, AV_PROFILE_PRORES_STANDARD, "yuv422p10le"},   {ExportCodec::ProRes422HQ, AV_PROFILE_PRORES_HQ, "yuv422p10le"},
        {ExportCodec::ProRes4444, AV_PROFILE_PRORES_4444, "yuv444p12le"},      {ExportCodec::ProRes4444XQ, AV_PROFILE_PRORES_XQ, "yuv444p12le"},
        {ExportCodec::DNxHRLB, AV_PROFILE_DNXHR_LB, "yuv422p"},                {ExportCodec::DNxHRSQ, AV_PROFILE_DNXHR_SQ, "yuv422p"},
        {ExportCodec::DNxHRHQ, AV_PROFILE_DNXHR_HQ, "yuv422p"},                {ExportCodec::DNxHRHQX, AV_PROFILE_DNXHR_HQX, "yuv422p10le"},
        {ExportCodec::DNxHR444, AV_PROFILE_DNXHR_444, "yuv444p10le"}};
    for (const Case& each : cases) {
        const ExportCodecSpec& spec = exportCodecSpec(each.codec);
        for (const QString& container : spec.containers) {
            const QString path = directory.filePath(spec.id + QLatin1Char('.') + container);
            if (!encode(path, formatOf(each.codec, container.toLatin1().constData()), {}, FrameRate(24, 1), 3)) {
                continue;
            }
            const Delivered file = look(path);
            const QString label = spec.label + QStringLiteral(" .") + container;
            check(file.frames == 3 && file.profile == each.profile, label + QStringLiteral(": profile %1, %2 frames").arg(file.profile).arg(file.frames));
            check(file.pixelFormat == QLatin1String(each.pixelFormat), label + QStringLiteral(": ") + file.pixelFormat);
            check(std::abs(file.grey - (16.0 + 219.0 * 0.5) / 255.0) < 0.01, label + QStringLiteral(": grey at %1").arg(file.grey));
            check(exportCodecFromId(spec.id) == each.codec, label + QStringLiteral(": its id"));
        }
    }
}

void testTags(const QTemporaryDir& directory) {
    struct Case {
        SignalTransfer transfer;
        SignalPrimaries primaries;
        AVColorTransferCharacteristic trc;
        AVColorPrimaries pri;
        AVColorSpace matrix;
    };
    const Case cases[] = {{SignalTransfer::Gamma24, SignalPrimaries::Rec709, AVCOL_TRC_BT709, AVCOL_PRI_BT709, AVCOL_SPC_BT709},
                          {SignalTransfer::Pq, SignalPrimaries::Rec2020, AVCOL_TRC_SMPTE2084, AVCOL_PRI_BT2020, AVCOL_SPC_BT2020_NCL},
                          {SignalTransfer::Hlg, SignalPrimaries::Rec2020, AVCOL_TRC_ARIB_STD_B67, AVCOL_PRI_BT2020, AVCOL_SPC_BT2020_NCL}};
    int number = 0;
    for (const Case& each : cases) {
        ExportDelivery delivery;
        delivery.signal.transfer = each.transfer;
        delivery.signal.primaries = each.primaries;
        const QString path = directory.filePath(QStringLiteral("tags%1.mov").arg(number++));
        if (encode(path, formatOf(ExportCodec::ProRes422HQ), delivery, FrameRate(24, 1), 2)) {
            const Delivered file = look(path);
            check(file.transfer == each.trc && file.primaries == each.pri && file.matrix == each.matrix,
                  QStringLiteral("colour tags %1: transfer %2, primaries %3, matrix %4").arg(number).arg(file.transfer).arg(file.primaries).arg(file.matrix));
        }
    }
}

void testTimecode(const QTemporaryDir& directory) {
    struct Case {
        const char* container;
        ExportCodec codec;
        FrameRate rate;
        bool drop;
        const char* start;
        const char* expected;
    };
    const FrameRate ntsc(30000, 1001);
    const Case cases[] = {{"mov", ExportCodec::ProRes422HQ, ntsc, true, "01:00:00;00", "01:00:00;00"},
                          {"mov", ExportCodec::ProRes422HQ, ntsc, false, "00:59:58:12", "00:59:58:12"},
                          {"mxf", ExportCodec::ProRes422HQ, FrameRate(25, 1), false, "10:00:00:00", "10:00:00:00"},
                          {"mxf", ExportCodec::DNxHRHQX, ntsc, true, "01:00:00;00", "01:00:00;00"},
                          {"mp4", ExportCodec::H264, FrameRate(24, 1), false, "01:00:00:00", "01:00:00:00"},
                          {"mkv", ExportCodec::FFV1, FrameRate(24, 1), false, "01:00:00:00", "01:00:00:00"}};
    int number = 0;
    for (const Case& each : cases) {
        const TimecodeCount count = TimecodeCount::of(each.rate, each.drop, QLatin1String(each.start));
        const QString path = directory.filePath(QStringLiteral("tc%1.%2").arg(number++).arg(QLatin1String(each.container)));
        ExportDelivery delivery;
        delivery.timecode = count.at(0);
        if (!encode(path, formatOf(each.codec, each.container), delivery, each.rate, 3)) {
            continue;
        }
        const Delivered file = look(path);
        check(file.timecode == QLatin1String(each.expected), QStringLiteral(".%1: timecode %2 instead of %3").arg(QLatin1String(each.container), file.timecode, QLatin1String(each.expected)));
        check(file.frames == 3 && file.timecodeTrack == (each.container[2] == 'v' && each.container[1] != 'k' || each.container[2] == '4'),
              QStringLiteral(".%1: timecode track").arg(QLatin1String(each.container)));
    }
    const TimecodeCount drop = TimecodeCount::of(ntsc, true, QStringLiteral("00:00:59;28"));
    check(drop.at(1) == QStringLiteral("00:00:59;29") && drop.at(2) == QStringLiteral("00:01:00;02"), "drop-frame leaves two numbers out at the minute");
}

// --- Whole exports ----------------------------------------------------------------

VideoExportRequest blackTimeline(int frames, const QString& still) {
    TimelineClip clip;
    clip.id = 1;
    clip.sourcePath = still.toStdString();
    clip.trackId = FirstVideoTrack;
    clip.durationFrames = frames;
    VideoExportRequest request;
    request.timeline = TimelineModel::of({clip});
    QImage black(320, 180, QImage::Format_RGBA8888);
    black.fill(Qt::black);
    request.stillMedia.insert(still, black);
    request.mediaTypes.insert(still, QStringLiteral("image"));
    request.totalFrames = frames;
    request.frameRate = FrameRate(24, 1);
    request.timelineSize = QSize(1920, 1080);
    return request;
}

bool runExport(const VideoExportRequest& request, const QString& path) {
    VideoExportDialog dialog(request, path);
    dialog.show();
    auto* button = dialog.findChild<QPushButton*>(QStringLiteral("exportClose"));
    const bool finished = QTest::qWaitFor([&] { return button->text() == QStringLiteral("Close"); }, 60000);
    const QString status = dialog.findChild<QLabel*>(QStringLiteral("exportStatus"))->text();
    const bool ok = finished && dialog.succeeded();
    dialog.close();
    return check(ok, QFileInfo(path).fileName() + ": " + status);
}

// The brightest luma of the lower third in frame `wanted`.
double brightest(const QString& path, int wanted) {
    AVFormatContext* file = nullptr;
    if (avformat_open_input(&file, path.toUtf8().constData(), nullptr, nullptr) < 0 || avformat_find_stream_info(file, nullptr) < 0) {
        return -1.0;
    }
    const AVCodec* codec = nullptr;
    const int video = av_find_best_stream(file, AVMEDIA_TYPE_VIDEO, -1, -1, &codec, 0);
    AVCodecContext* decoder = avcodec_alloc_context3(codec);
    avcodec_parameters_to_context(decoder, file->streams[video]->codecpar);
    avcodec_open2(decoder, codec, nullptr);
    AVPacket* packet = av_packet_alloc();
    AVFrame* frame = av_frame_alloc();
    int number = 0;
    double most = -1.0;
    while (most < 0.0 && av_read_frame(file, packet) >= 0) {
        if (packet->stream_index == video && avcodec_send_packet(decoder, packet) >= 0) {
            while (avcodec_receive_frame(decoder, frame) >= 0) {
                if (number++ != wanted) {
                    continue;
                }
                for (int y = frame->height * 2 / 3; y < frame->height; ++y) { // ProRes: 10 bit
                    const auto* row = reinterpret_cast<const std::uint16_t*>(frame->data[0] + static_cast<std::ptrdiff_t>(y) * frame->linesize[0]);
                    most = std::max(most, *std::max_element(row, row + frame->width) / 1023.0);
                }
            }
        }
        av_packet_unref(packet);
    }
    av_frame_free(&frame);
    av_packet_free(&packet);
    avcodec_free_context(&decoder);
    avformat_close_input(&file);
    return most;
}

void testCaptionExport(const QTemporaryDir& directory) {
    VideoExportRequest request = blackTimeline(48, QStringLiteral("black.png"));
    CaptionTrack track;
    track.captions = {{6, 18, QString::fromUtf8("HHHH\nGr\xC3\xBC\xC3\x9F" "e")}, {18, 24, QStringLiteral("second")}, {60, 72, QStringLiteral("in the dark")}};
    track.language = QStringLiteral("deu");
    request.timeline.setCaptions(track);
    request.totalFrames = 80; // the last ones have no clip
    const std::atomic<bool> go{false};
    struct Case {
        ExportCaptions captions;
        ExportCodec codec;
        const char* container;
        const char* stream;
    };
    for (const Case& each : {Case{ExportCaptions::Stream, ExportCodec::H264, "mp4", "mov_text"}, Case{ExportCaptions::Stream, ExportCodec::ProRes422LT, "mov", "mov_text"},
                             Case{ExportCaptions::Stream, ExportCodec::FFV1, "mkv", "subrip"}, Case{ExportCaptions::Stream, ExportCodec::DNxHRHQX, "mxf", ""},
                             Case{ExportCaptions::WebVtt, ExportCodec::ProRes422, "mov", ""}}) {
        VideoExportRequest one = request;
        one.format = formatOf(each.codec, each.container);
        one.format.captions = each.captions;
        const bool beside = *each.stream == '\0';
        const QString base = directory.filePath(QStringLiteral("captions-%1-%2").arg(QLatin1String(each.container)).arg(static_cast<int>(each.captions)));
        const QString path = base + QLatin1Char('.') + QLatin1String(each.container);
        if (!runExport(one, path)) {
            continue;
        }
        const QString label = QFileInfo(path).fileName() + QStringLiteral(": ");
        const Delivered file = look(path);
        check(file.frames == 80, label + QStringLiteral("%1 frames").arg(file.frames));
        check(file.subtitles == QLatin1String(each.stream) && (beside || file.language == QLatin1String(each.container == QByteArrayView("mov") ? "ger" : "deu")), label + file.subtitles + QLatin1Char(' ') + file.language);
        const CaptionReader::Result read = CaptionReader::read(beside ? base + (each.captions == ExportCaptions::WebVtt ? ".vtt" : ".srt") : path, go);
        if (check(read.texts.size() == 3, label + QStringLiteral("%1 captions. ").arg(read.texts.size()) + read.error)) {
            check(read.texts[0].text == track.captions[0].text && std::abs(read.texts[0].start - 0.25) < 0.002 && std::abs(read.texts[0].end - 0.75) < 0.002 &&
                      std::abs(read.texts[2].start - 2.5) < 0.002,
                  label + QStringLiteral("text and times: %1 %2 %3").arg(read.texts[0].text).arg(read.texts[0].start).arg(read.texts[0].end));
        }
    }
    for (const VideoExportRequest::Renderer renderer : {VideoExportRequest::Renderer::Auto, VideoExportRequest::Renderer::Cpu}) {
        VideoExportRequest burnt = request;
        burnt.format = formatOf(ExportCodec::ProRes422HQ, "mov");
        burnt.format.captions = ExportCaptions::Picture;
        burnt.renderer = renderer;
        const QString path = directory.filePath(QStringLiteral("burnt%1.mov").arg(static_cast<int>(renderer)));
        if (runExport(burnt, path)) {
            check(brightest(path, 2) < 0.1 && brightest(path, 30) < 0.1, "no letters beside the captions");
            check(brightest(path, 10) > 0.8, QStringLiteral("letters in the picture (%1)").arg(brightest(path, 10)));
            check(brightest(path, 65) > 0.8, QStringLiteral("and where there is no clip (%1)").arg(brightest(path, 65)));
        }
    }
}

// --- The check before --------------------------------------------------------------

int count(const std::vector<ExportIssue>& issues, ExportIssue::Kind kind) {
    return static_cast<int>(std::count_if(issues.begin(), issues.end(), [kind](const ExportIssue& issue) { return issue.kind == kind; }));
}

void testCheckBefore(const QTemporaryDir& directory) {
    using Kind = ExportIssue::Kind;
    const std::atomic<bool> go{false};
    const auto nothing = [](double) {};
    VideoExportRequest clean = blackTimeline(48, QStringLiteral("black.png"));
    clean.format = formatOf(ExportCodec::ProRes422HQ);
    check(ExportCheck::run(clean, 0, go, nothing).empty(), "a clean timeline has nothing to say");

    std::vector<TimelineClip> clips(2, clean.timeline.clips().front());
    clips[0].id = 1;
    clips[0].startFrame = 10;
    clips[0].durationFrames = 10;
    clips[1].id = 2;
    clips[1].startFrame = 30;
    clips[1].durationFrames = 10;
    clips[1].sourcePath = directory.filePath(QStringLiteral("gone.mov")).toStdString();
    VideoExportRequest bad = clean;
    bad.timeline = TimelineModel::of(clips);
    bad.totalFrames = 50;
    CaptionTrack track;
    track.captions = {{0, 2, QStringLiteral("far too many letters for two frames")}, {60, 100, QStringLiteral("late")}};
    bad.timeline.setCaptions(track);
    bad.timeline.setTimecode(false, QStringLiteral("23:59:59:00"));
    const std::vector<ExportIssue> issues = ExportCheck::run(bad, 2, go, nothing);
    check(count(issues, Kind::PictureGap) == 3 && count(issues, Kind::OfflineMedia) == 1 && count(issues, Kind::Captions) == 2 && count(issues, Kind::Timecode) == 1 &&
              count(issues, Kind::UnbakedSimulation) == 1,
          QStringLiteral("everything wrong is found: %1").arg(issues.size()));
    check(!issues.empty() && issues.front().kind == Kind::OfflineMedia && issues.front().level == ExportIssue::Level::Error && issues.front().frame == 30, "errors come first, with their place");
    const std::vector<ExportIssue> gaps = ExportCheck::gaps(bad);
    check(gaps.size() == 3 && gaps[0].frame == 0 && gaps[1].frame == 20 && gaps[2].frame == 40, "the gaps begin where a picture ends");

    // A graph that shows nothing: with the wire it lacks there is nothing to say.
    TimelineClip graph = clean.timeline.clips().front();
    EffectStack stack;
    const auto add = [&stack](const char* id) {
        const int index = stack.addUnconnected(EffectStack::instanceOf(QString::fromLatin1(id)));
        return stack.instances()[static_cast<std::size_t>(index)].nodeId;
    };
    const int tint = add("overlay.color");
    const int over = add("composite.merge");
    stack.connect(EffectStack::MediaIn, over);
    stack.connect(tint, over, EffectPorts::Second); // over what?
    stack.connect(over, EffectStack::MediaOut);
    const auto found = [&] {
        graph.effects = std::make_shared<const EffectStack>(stack);
        VideoExportRequest request = clean;
        request.timeline = TimelineModel::of({graph});
        return ExportCheck::run(request, 0, go, nothing);
    };
    const std::vector<ExportIssue> open = found();
    check(count(open, Kind::OpenGraph) == 1 && open.front().text.contains(QStringLiteral("(%1)").arg(tint)), "a clip that would stay black is found, with its node");
    stack.connect(EffectStack::MediaIn, tint);
    check(found().empty(), "a graph that is whole has nothing to say");

    // The sound: two loud tones on top of each other.
    const QString tone = directory.filePath(QStringLiteral("tone.wav"));
    ToneFileSpec spec;
    spec.container = QStringLiteral("wav");
    spec.audioCodec = QStringLiteral("pcm_s16le");
    spec.seconds = 2.0;
    spec.amplitude = 0.98;
    QString error;
    require(writeToneFile(tone, spec, &error), error);
    VideoExportRequest loud = clean;
    TimelineClip sound;
    sound.id = 5;
    sound.sourcePath = tone.toStdString();
    sound.trackId = FirstAudioTrack;
    sound.durationFrames = 48;
    loud.timeline = TimelineModel::of({clean.timeline.clips().front(), sound});
    loud.mediaTypes.insert(tone, QStringLiteral("audio"));
    check(ExportCheck::run(loud, 0, go, nothing).empty(), "the master limiter keeps the sound below");
    loud.audioMix.setLimiterCeiling(std::nullopt);
    check(count(ExportCheck::run(loud, 0, go, nothing), Kind::TruePeak) == 1, "without it a true peak over -1 dBTP is found");
    AudioTrackMix quiet;
    quiet.gain.edit(0, -6.0F);
    VideoExportRequest soft = loud;
    soft.audioMix.setTrack(FirstAudioTrack, quiet);
    check(ExportCheck::run(soft, 0, go, nothing).empty(), "one below is not");
    loud.format.audio.targetLufs = -14.0F;
    check(ExportCheck::truePeak(loud, go, nothing).empty(), "an export with a loudness target limits itself");

    // The window: closes itself when there is nothing, stops an export that would fail.
    ExportCheckDialog fine(std::make_shared<VideoExportRequest>(clean), 0);
    fine.show();
    check(QTest::qWaitFor([&] { return fine.result() == QDialog::Accepted; }, 10000), "nothing found: on with the export");
    ExportCheckDialog stopped(std::make_shared<VideoExportRequest>(bad), 2);
    stopped.show();
    auto* list = stopped.findChild<QListWidget*>(QStringLiteral("exportCheckList"));
    check(QTest::qWaitFor([&] { return list->count() == static_cast<int>(issues.size()); }, 10000), "the findings are listed");
    check(!stopped.findChild<QPushButton*>(QStringLiteral("exportCheckGo"))->isEnabled() && stopped.bakesFirst(), "offline media stops the export");
    emit list->itemDoubleClicked(list->item(0));
    check(stopped.chosenFrame() == 30 && stopped.result() == QDialog::Rejected, "a double click goes to the place");

    // A feature film: an hour of cuts and captions.
    std::vector<TimelineClip> many;
    CaptionTrack titles;
    for (int i = 0; i < 2000; ++i) {
        TimelineClip clip = clean.timeline.clips().front();
        clip.id = i + 1;
        clip.startFrame = i * 43;
        clip.durationFrames = 43;
        many.push_back(clip);
        titles.captions.push_back({i * 43, i * 43 + 40, QStringLiteral("Caption")});
    }
    VideoExportRequest film = clean;
    film.timeline = TimelineModel::of(std::move(many));
    film.timeline.setCaptions(std::move(titles));
    film.totalFrames = 2000 * 43;
    QElapsedTimer timer;
    timer.start();
    const bool silent = ExportCheck::run(film, 0, go, nothing).empty();
    std::printf("checking an hour with 2000 cuts: %lld ms (without its sound)\n", static_cast<long long>(timer.elapsed()));
    check(silent && timer.elapsed() < 2000, "a film is checked quickly");
}

} // namespace

void colortests::testDelivery() {
    QTemporaryDir directory;
    testCodecs(directory);
    testTags(directory);
    testTimecode(directory);
    testCaptionExport(directory);
    testCheckBefore(directory);
}
