#include "Suites.h"

#include "App/Captions/CaptionPanel.h"
#include "App/Project/TimelineComposer.h"
#include "App/Timeline/CaptionLane.h"
#include "App/Timeline/TimelineHistory.h"
#include "App/Timeline/TimelineWidget.h"
#include "Support/GpuComposition.h"
#include "Support/TestCheck.h"
#include "backend/Captions/CaptionPicture.h"
#include "backend/Captions/CaptionReader.h"
#include "backend/Captions/CaptionText.h"
#include "backend/Captions/Cea708Decoder.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
}

#include <QApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTableView>
#include <QTemporaryDir>
#include <QTest>

#include <algorithm>
#include <cmath>

using namespace fxtest;

namespace {

bool near(double a, double b, double tolerance = 0.05) { return std::abs(a - b) <= tolerance; }

// --- Files ------------------------------------------------------------------------

void testText() {
    const QByteArray srt = "\xEF\xBB\xBF" "1\r\n00:00:01,000 --> 00:00:02,500\r\n<i>First</i> line\r\nsecond line\r\n\r\n"
                           "3\r\n00:00:05,000 --> 00:00:04,000\r\nbackwards\r\n\r\n"
                           "2\r\n00:00:03,250 --> 00:00:04,000\r\n{\\an8}T\xC3\xBCr & <b>Tor</b>\r\n";
    const std::optional<TimedTexts> read = CaptionText::parse(srt);
    check(read && read->size() == 2, "SubRip: two whole blocks are read, the broken one is not");
    if (read && read->size() == 2) {
        check((*read)[0].text == QStringLiteral("First line\nsecond line") && near((*read)[0].end, 2.5, 1e-9), "SubRip: lines and times without tags");
        check((*read)[1].text == QString::fromUtf8("T\xC3\xBCr & Tor"), "SubRip: UTF-8 letters");
    }
    const std::optional<TimedTexts> vtt = CaptionText::parse("WEBVTT - x\n\nNOTE nothing\n\nintro\n00:01.500 --> 00:02.000 line:10% align:start\n<v Ann>A &lt;b&gt; &amp;amp;\n");
    check(vtt && vtt->size() == 1 && near(vtt->front().start, 1.5, 1e-9) && vtt->front().text == QStringLiteral("A <b> &amp;"), "WebVTT: settings, voices, entities");
    check(CaptionText::parse(QByteArray("WEBVTT\n")) && !CaptionText::parse(QByteArray("just text")) && !CaptionText::parse(QByteArray()), "an empty WebVTT is one, other text is not");
    const std::optional<TimedTexts> latin = CaptionText::parse("1\n00:00:00,000 --> 00:00:01,000\nT\xFCr\n");
    check(latin && latin->front().text == QString::fromUtf8("T\xC3\xBCr"), "Latin-1 files");
    const TimedTexts texts{{0.0, 1.25, QStringLiteral("a < b & c\n\nd")}, {3600.5, 3601.0, QStringLiteral("late")}};
    for (const CaptionText::Form form : {CaptionText::Form::SubRip, CaptionText::Form::WebVtt}) {
        const std::optional<TimedTexts> back = CaptionText::parse(CaptionText::write(texts, form));
        check(back && back->size() == 2 && (*back)[1] == texts[1] && back->front().text == QStringLiteral("a < b & c\nd"), "written and read back");
    }
}

// The triplets of one DTVCC packet with a service block of service 1.
QByteArray packet708(const QByteArray& service, int sequence) {
    QByteArray body;
    body.append(static_cast<char>(1 << 5 | service.size())).append(service);
    if (body.size() % 2 == 0) {
        body.append('\0');
    }
    const auto pairs = static_cast<int>(body.size() + 1) / 2;
    body.prepend(static_cast<char>(sequence << 6 | pairs));
    QByteArray triplets;
    for (int i = 0; i < body.size(); i += 2) {
        triplets.append(static_cast<char>(0xF8 | 4 | (i == 0 ? 3 : 2))).append(body[i]).append(body[i + 1]);
    }
    return triplets;
}

const QByteArray Define("\x98\x20\x46\x00\x11\x1F\x11", 7); // window 0, shown, 2 rows
const QByteArray Hide("\x8A\x01", 2);

void feed(Cea708Decoder* decoder, const QByteArray& triplets, double seconds) {
    decoder->add(reinterpret_cast<const std::uint8_t*>(triplets.constData()), static_cast<std::size_t>(triplets.size()), seconds);
}

void test708() {
    Cea708Decoder decoder;
    feed(&decoder, packet708(Define + "Hello", 0), 1.0);
    feed(&decoder, packet708(" world", 1), 1.2);
    feed(&decoder, packet708(QByteArray("\x0D", 1) + "caf\xE9 \x10\x25", 2), 1.4);
    feed(&decoder, packet708(Hide, 3), 3.0);
    feed(&decoder, packet708(QByteArray("\x88\x01\x89\x01", 4) + "Next", 0), 4.0);
    const TimedTexts texts = decoder.finish(5.0);
    check(texts.size() == 2, "CEA-708: two captions");
    if (texts.size() == 2) {
        check(texts[0].text == QStringLiteral("Hello world\ncaf") + QChar(0xE9) + QLatin1Char(' ') + QChar(0x2026) && near(texts[0].start, 1.0) && near(texts[0].end, 3.0),
              "CEA-708: letters as they come, rows, G1 and G2");
        check(texts[1].text == QStringLiteral("Next") && near(texts[1].start, 4.0) && near(texts[1].end, 5.0), "CEA-708: cleared and shown again");
    }
    // Damaged data: nothing may be read outside of it.
    Cea708Decoder broken;
    quint32 noise = 1;
    QByteArray bytes(3 * 20000, '\0');
    for (char& byte : bytes) {
        noise = noise * 1664525U + 1013904223U;
        byte = static_cast<char>(noise >> 24);
    }
    feed(&broken, bytes, 0.0);
    broken.finish(1.0);
}

// A short MPEG-2 file whose pictures carry the triplets (ATSC A/53).
bool writeCaptionedVideo(const QString& path) {
    AVFormatContext* file = nullptr;
    const QByteArray name = path.toUtf8();
    avformat_alloc_output_context2(&file, nullptr, "mpegts", name.constData());
    const AVCodec* codec = avcodec_find_encoder(AV_CODEC_ID_MPEG2VIDEO);
    AVCodecContext* encoder = codec ? avcodec_alloc_context3(codec) : nullptr;
    if (!file || !encoder) {
        return false;
    }
    encoder->width = 64;
    encoder->height = 64;
    encoder->pix_fmt = AV_PIX_FMT_YUV420P;
    encoder->time_base = {1, 25};
    encoder->framerate = {25, 1};
    encoder->gop_size = 12;
    AVStream* stream = avformat_new_stream(file, nullptr);
    bool ok = avcodec_open2(encoder, codec, nullptr) >= 0 && avcodec_parameters_from_context(stream->codecpar, encoder) >= 0 &&
              avio_open(&file->pb, name.constData(), AVIO_FLAG_WRITE) >= 0 && avformat_write_header(file, nullptr) >= 0;
    AVFrame* frame = av_frame_alloc();
    AVPacket* packet = av_packet_alloc();
    for (int number = 0; ok && number <= 75; ++number) {
        AVFrame* given = nullptr;
        if (number < 75) {
            av_frame_unref(frame);
            frame->format = encoder->pix_fmt;
            frame->width = frame->height = 64;
            av_frame_get_buffer(frame, 0);
            for (int plane = 0; plane < 3; ++plane) {
                std::fill_n(frame->data[plane], frame->linesize[plane] * (plane == 0 ? 64 : 32), static_cast<std::uint8_t>(128));
            }
            frame->pts = number;
            const QByteArray data = number == 25 ? packet708(Define + "In the picture", 0) : number == 50 ? packet708(Hide, 1) : QByteArray();
            if (!data.isEmpty()) {
                AVFrameSideData* side = av_frame_new_side_data(frame, AV_FRAME_DATA_A53_CC, static_cast<std::size_t>(data.size()));
                std::copy(data.begin(), data.end(), side->data);
            }
            given = frame;
        }
        ok = avcodec_send_frame(encoder, given) >= 0;
        while (ok && avcodec_receive_packet(encoder, packet) >= 0) {
            av_packet_rescale_ts(packet, encoder->time_base, stream->time_base);
            ok = av_interleaved_write_frame(file, packet) >= 0;
        }
    }
    ok = ok && av_write_trailer(file) >= 0;
    av_packet_free(&packet);
    av_frame_free(&frame);
    avcodec_free_context(&encoder);
    avio_closep(&file->pb);
    avformat_free_context(file);
    return ok;
}

void testReader() {
    QTemporaryDir directory;
    const std::atomic<bool> go{false};
    const QString scc = directory.filePath(QStringLiteral("a.scc"));
    if (QFile file(scc); file.open(QIODevice::WriteOnly)) {
        // Pop-on: resume loading, row 15, "Hi there", show; later erase.
        file.write("Scenarist_SCC V1.0\n\n00:00:01:00\t9420 9420 9470 9470 c8e9 20f4 68e5 f2e5 942f 942f\n\n00:00:03:00\t942c 942c\n\n");
    }
    const CaptionReader::Result old = CaptionReader::read(scc, go);
    check(old.texts.size() == 1 && old.texts.front().text == QStringLiteral("Hi there"), QStringLiteral("CEA-608 of a .scc: %1 %2 ").arg(old.texts.size()).arg(old.texts.empty() ? QString() : old.texts.front().text) + old.error);
    if (!old.texts.empty()) {
        check(near(old.texts.front().start, 1.0, 0.5) && near(old.texts.front().end, 3.0, 0.5), "CEA-608: its times");
    }
    const QString video = directory.filePath(QStringLiteral("b.ts"));
    if (check(writeCaptionedVideo(video), "a video with closed captions is written")) {
        const CaptionReader::Result inside = CaptionReader::read(video, go);
        check(inside.texts.size() == 1 && inside.texts.front().text == QStringLiteral("In the picture") && near(inside.texts.front().start, 1.0, 0.09) &&
                  near(inside.texts.front().end, 2.0, 0.09),
              "CEA-708 out of the pictures of a video: " + inside.error);
    }
    const std::atomic<bool> stop{true};
    check(!CaptionReader::read(video, stop).error.isEmpty() && !CaptionReader::read(directory.filePath(QStringLiteral("none.srt")), go).error.isEmpty() &&
              !CaptionReader::read(directory.filePath(QStringLiteral("none.mov")), go).error.isEmpty(),
          "a cancelled import and missing files say so");
}

// --- The track --------------------------------------------------------------------

CaptionTrack threeCaptions() {
    CaptionTrack track;
    track.captions = {{10, 20, QStringLiteral("one")}, {20, 40, QStringLiteral("two")}, {100, 150, QStringLiteral("three")}};
    return track;
}

void testTrack() {
    CaptionTrack track = threeCaptions();
    check(track.at(9) == -1 && track.at(10) == 0 && track.at(20) == 1 && track.at(40) == -1 && track.at(149) == 2 && track.at(150) == -1, "the caption at a frame");
    CaptionTrack messy;
    messy.captions = {{50, 90, QStringLiteral("b")}, {10, 70, QStringLiteral("a")}, {60, 60, QStringLiteral("empty")}, {-5, 5, QStringLiteral("early")}};
    messy.settle();
    check(messy.captions.size() == 3 && messy.captions[0].start == 0 && messy.captions[1].end == 50, "sorted, cut at the next one, empty ones dropped");
    check(CaptionTrack::fromJson(track.toJson()) == track && CaptionTrack::fromJson({}) == CaptionTrack(), "the project form comes back");

    const FrameRate ntsc(30000, 1001);
    track.take({{1.0, 2.0, QStringLiteral("x")}, {3600.0, 3601.0, QStringLiteral("y")}}, ntsc);
    check(track.captions[0].start == 30 && track.captions[1].start == 107892, "seconds to frames at 29.97 without drift");
    const TimedTexts back = track.texts(ntsc, 1000000);
    check(near(back[1].start, 3600.0, 0.5 * 1001.0 / 30000.0), "and back");
    track.take({{3601.0, 3602.0, QStringLiteral("x")}}, FrameRate(25, 1), 3600.0);
    check(track.captions[0].start == 25, "counted from the start of the programme");

    using CaptionLane::Part;
    track = threeCaptions();
    check(CaptionLane::dragged(track, {1, Part::Body}, -30) == track, "a caption stops at the one before it");
    check(CaptionLane::dragged(track, {1, Part::Body}, 500).captions[1] == Caption{80, 100, QStringLiteral("two")}, "and at the one behind it");
    check(CaptionLane::dragged(track, {1, Part::End}, -500).captions[1].end == 21 && CaptionLane::dragged(track, {0, Part::Start}, -500).captions[0].start == 0, "ends keep a frame and the start of the timeline");
    const auto toX = [](std::int64_t frame) { return static_cast<int>(frame) * 4; };
    check(CaptionLane::hit(track, 41, 10, toX).part == Part::Start && CaptionLane::hit(track, 60, 15, toX).part == Part::Body &&
              CaptionLane::hit(track, 163, 40, toX).part == Part::End && CaptionLane::hit(track, 240, 60, toX).index == -1,
          "what is under the pointer");
}

void testTimeline() {
    TimelineClip clip;
    clip.id = 1;
    clip.sourcePath = "a.png";
    clip.trackId = TimelineModel::startingTracks().front().id;
    clip.durationFrames = 200;
    TimelineModel model = TimelineModel::of({clip});
    TimelineHistory history;
    const auto mix = std::make_shared<const AudioMix>();
    history.reset(model, mix);
    model.setCaptions(threeCaptions());
    check(history.record(model, mix, {QStringLiteral("Captions"), false, 0, -1}), "captions are a step of the history");
    check(model.layersAt(12).caption == 0 && model.layersAt(60).caption == -1 && model.layersAt(60).captions, "a frame knows its caption");
    CaptionTrack hidden = *model.captions();
    hidden.shown = false;
    TimelineModel off = model;
    off.setCaptions(hidden);
    check(!off.layersAt(12).captions && model.layersAt(12).captions, "hidden ones do not show; copies are independent");
    const TimelineHistory::Command* undo = history.undo();
    check(undo != nullptr, "there is something to undo");
    if (undo) {
        model.apply(undo->timeline, false);
        check(model.captions()->captions.empty(), "undone");
        if (const TimelineHistory::Command* redo = history.redo()) {
            model.apply(redo->timeline, true);
        }
        check(*model.captions() == threeCaptions(), "redone");
    }
    model.setFrameRate(FrameRate(48, 1));
    check(model.captions()->captions[2] == Caption{200, 300, QStringLiteral("three")}, "another frame rate keeps the time");
}

// --- The picture ------------------------------------------------------------------

float brightest(const QImage& image, int fromRow, int toRow) {
    float most = 0.0F;
    for (int y = fromRow; y < toRow; ++y) {
        const auto* row = reinterpret_cast<const float*>(image.constScanLine(y));
        for (int x = 0; x < image.width(); ++x) {
            most = std::max(most, row[4 * x]);
        }
    }
    return most;
}

void testPicture() {
    check(CaptionPicture::broken(QStringLiteral("one two three\nfour"), 7) == QStringLiteral("one two\nthree\nfour") &&
              CaptionPicture::broken(QStringLiteral("unbreakable word"), 5) == QStringLiteral("unbreakable\nword"),
          "long lines are broken between words");
    TimelineClip clip;
    clip.id = 1;
    clip.sourcePath = "a.png";
    clip.trackId = TimelineModel::startingTracks().front().id;
    clip.durationFrames = 60;
    TimelineModel model = TimelineModel::of({clip});
    CaptionTrack track = threeCaptions();
    track.captions[0].text = QStringLiteral("HHHH");
    model.setCaptions(track);
    const QSize size(640, 360);
    QImage picture(size, QImage::Format_RGBA32FPx4);
    picture.fill(QColor(0, 0, 0));
    TimelineComposer::Format format;
    format.rate = FrameRate(24, 1);
    format.timelineSize = QSize(1920, 1080);
    format.primarySize = size;
    const auto shown = [&](int frame) {
        const TimelineFrameLayers layers = model.layersAt(frame);
        const FrameComposition composition = TimelineComposer::compose(layers, frame, 60, {}, size, format);
        std::vector<QImage> media;
        for (const EffectMediaRequest& request : composition.primaryMedia()) {
            media.push_back(request.isTable() ? *request.table : QImage());
        }
        return composition.composeReference(picture, {}, media);
    };
    const QImage bottom = shown(12);
    check(bottom.size() == size && brightest(bottom, 290, 350) > 0.9F && brightest(bottom, 0, 280) < 0.02F, "a caption lies at the bottom");
    check(brightest(shown(50), 0, 360) < 0.02F, "and only as long as it lasts");
    track.style.place = CaptionStyle::Place::Top;
    model.setCaptions(track);
    const QImage top = shown(12);
    check(brightest(top, 10, 70) > 0.9F && brightest(top, 80, 360) < 0.02F, "or at the top");
    check(TimelineComposer::isTimeDependent(model.layersAt(50), {}), "a still under captions is composed again");

    QElapsedTimer timer;
    timer.start();
    constexpr int Runs = 200;
    for (int run = 0; run < Runs; ++run) {
        TimelineComposer::compose(model.layersAt(12), 12, 60, {}, QSize(3840, 2160), format);
    }
    const double each = static_cast<double>(timer.nsecsElapsed()) / 1e6 / Runs;
    std::printf("composing a frame with a caption: %.3f ms\n", each);
    check(each < 2.0, "composing a caption does not hold up the interface");
}

// --- On the timeline --------------------------------------------------------------

void testLane() {
    TimelineWidget timeline;
    timeline.resize(1200, 500);
    timeline.show();
    QCoreApplication::processEvents();
    auto* canvas = timeline.findChild<QWidget*>(QStringLiteral("timelineCanvas"));
    require(canvas != nullptr, "the canvas of the timeline");
    CaptionTrack track;
    track.captions = {{10, 60, QStringLiteral("one")}, {100, 160, QStringLiteral("two")}};
    timeline.setCaptions(track, QStringLiteral("Captions"));
    check(TimelineJson::editing(timeline.timeline(), timeline.targets()).contains(QStringLiteral("captions")), "the project holds them");
    constexpr int LaneY = 36 + 12;
    // Where a frame is: the scale of the canvas, found by selecting.
    int left = -1;
    int right = -1;
    for (int x = 143; x < canvas->width(); x += 2) {
        QTest::mouseClick(canvas, Qt::LeftButton, Qt::NoModifier, {x, LaneY});
        const int selected = timeline.selectedCaption();
        left = left < 0 && selected == 0 ? x : left;
        right = selected == 0 ? x : right;
    }
    if (!check(left > 0 && right > left + 20, QStringLiteral("a caption can be clicked (%1 to %2)").arg(left).arg(right))) {
        return;
    }
    int changes = 0;
    int opened = 0;
    timeline.setCaptionHandlers({[&] { ++changes; }, [&] { ++opened; }});
    const auto drag = [&](int from, int to, bool finish) {
        QTest::mousePress(canvas, Qt::LeftButton, Qt::AltModifier, {from, LaneY});
        QMouseEvent move(QEvent::MouseMove, QPointF(to, LaneY), canvas->mapToGlobal(QPointF(to, LaneY)), Qt::NoButton, Qt::LeftButton, Qt::AltModifier);
        QApplication::sendEvent(canvas, &move);
        if (finish) {
            QTest::mouseRelease(canvas, Qt::LeftButton, Qt::AltModifier, {to, LaneY});
        }
    };
    const int middle = (left + right) / 2;
    drag(middle, middle + 30, true);
    const Caption moved = timeline.captions().captions[0];
    check(moved.start > 10 && moved.end - moved.start == 50 && changes > 0, "dragged as a whole");
    timeline.undo();
    check(timeline.captions() == track, "one step back");
    drag(right, right + 20, true);
    check(timeline.captions().captions[0].end > 60 && timeline.captions().captions[0].start == 10, "its end is dragged");
    timeline.undo();
    drag(middle, middle + 30, false);
    QTest::keyClick(canvas, Qt::Key_Escape);
    check(timeline.captions() == track, "Escape gives a drag up");
    QTest::mouseRelease(canvas, Qt::LeftButton, Qt::NoModifier, {middle, LaneY});
    QTest::mouseDClick(canvas, Qt::LeftButton, Qt::NoModifier, {middle, LaneY});
    check(opened == 1, "a double click opens the panel");
}

// --- The panel --------------------------------------------------------------------

void testPanel() {
    CaptionTrack stored;
    int selected = -1;
    int playhead = 30;
    int edits = 0;
    CaptionPanel* shown = nullptr;
    CaptionPanel::Host host;
    host.track = [&]() -> const CaptionTrack& { return stored; };
    host.set = [&](CaptionTrack track, const QString&, bool) {
        track.settle();
        stored = std::move(track);
        ++edits;
        if (selected >= static_cast<int>(stored.captions.size())) {
            selected = -1;
        }
        shown->refresh();
    };
    host.selected = [&] { return selected; };
    host.select = [&](int index) {
        selected = index;
        shown->refresh();
    };
    host.playhead = [&] { return playhead; };
    host.seek = [&](int frame) { playhead = frame; };
    host.timecode = [] { return TimecodeCount::of(FrameRate(25, 1), false, QStringLiteral("01:00:00:00")); };
    CaptionPanel panel(host);
    shown = &panel;
    panel.resize(500, 800);
    panel.show();
    panel.add();
    check(stored.captions.size() == 1 && stored.captions[0].start == 30 && stored.captions[0].end == 80 && selected == 0, "a caption is added at the playhead");
    auto* text = panel.findChild<QPlainTextEdit*>(QStringLiteral("captionText"));
    text->setPlainText(QStringLiteral("Good evening ladies and gentlemen"));
    check(stored.captions[0].text == text->toPlainText(), "its text is typed");
    playhead = 55;
    panel.split();
    check(stored.captions.size() == 2 && stored.captions[0].end == 55 && stored.captions[0].text == QStringLiteral("Good evening ladies") &&
              stored.captions[1].text == QStringLiteral("and gentlemen"),
          "split with its words: " + stored.captions[0].text);
    auto* end = panel.findChild<QLineEdit*>(QStringLiteral("captionEnd"));
    end->setText(QStringLiteral("01:00:04:00"));
    emit end->editingFinished();
    check(stored.captions[1].end == 100 && end->text() == QStringLiteral("01:00:04:00"), "times are typed as timecode");
    auto* list = panel.findChild<QTableView*>(QStringLiteral("captionList"));
    list->selectRow(0);
    check(selected == 0 && playhead == 30, "the list selects and goes there");
    panel.findChild<QPushButton*>(QStringLiteral("captionBold"))->click();
    check(stored.style.bold, "the look of all is changed");
    const int before = edits;
    panel.refresh();
    check(edits == before, "showing is no edit");

    QTemporaryDir directory;
    const QString path = directory.filePath(QStringLiteral("x.vtt"));
    QString error;
    check(panel.exportTo(path, &error), "exported: " + error);
    const CaptionTrack exported = stored;
    panel.remove();
    check(stored.captions.size() == 1, "removed");
    panel.importFrom(path);
    check(QTest::qWaitFor([&] { return !panel.isImporting(); }, 10000) && stored.captions == exported.captions, "imported again from the file");
    stored.captions.clear();
    panel.importFrom(path);
    panel.projectChanged();
    check(QTest::qWaitFor([&] { return !panel.isImporting(); }, 10000) && stored.captions.empty(), "an import for another project ends without a result");
    stored = exported;
    panel.importFrom(directory.filePath(QStringLiteral("none.vtt")));
    check(QTest::qWaitFor([&] { return !panel.isImporting(); }, 10000) && stored.captions == exported.captions, "a failed import changes nothing");

    stored.captions.clear();
    for (int i = 0; i < 20000; ++i) {
        stored.captions.push_back({i * 50, i * 50 + 40, QStringLiteral("Caption %1").arg(i)});
    }
    QElapsedTimer timer;
    timer.start();
    panel.refresh();
    QCoreApplication::processEvents();
    std::printf("the panel over 20000 captions: %.2f ms\n", static_cast<double>(timer.nsecsElapsed()) / 1e6);
    check(timer.elapsed() < 100, "a long list does not hold up the interface");
}

} // namespace

void colortests::testCaptions() {
    testText();
    test708();
    testReader();
    testTrack();
    testTimeline();
    testPicture();
    testLane();
    testPanel();
}
