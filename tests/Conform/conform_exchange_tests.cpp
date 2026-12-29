// Cuts to and from other programs. Random timelines go through each format and
// come back; files as other programs write them; damaged ones; a whole timeline
// of the project; finding the camera originals. With a folder as argument it
// leaves its files there, for checks with other readers.

#include "../Support/TestCheck.h"

#include "../Support/MediaFixtures.h"
#include "App/Conform/ConformDialog.h"
#include "App/Conform/TimelineExchange.h"
#include "backend/Conform/CompoundFile.h"
#include "backend/Conform/ExchangeFormat.h"
#include "backend/Conform/MediaMatcher.h"
#include "backend/Conform/OriginalProbe.h"
#include "backend/Effects/Catalog/ClipLook.h"

#include <QAbstractItemModel>
#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QPainter>
#include <QTableView>
#include <QTemporaryDir>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <random>

using fxtest::check;
using fxtest::require;

namespace {

QString text(const char* value) { return QString::fromUtf8(value); }

double seconds(const RationalTime& time) { return static_cast<double>(time.num) / static_cast<double>(time.den); }
double msSince(const QElapsedTimer& clock) { return static_cast<double>(clock.nsecsElapsed()) / 1.0e6; }

const std::vector<FrameRate> Rates{{24, 1}, {24000, 1001}, {25, 1}, {30000, 1001}, {60, 1}};

struct Options {
    int clipsPerTrack = 12;
    bool mixedRates = true; // sources of another rate than the timeline
    int pictures = 3;
    int sounds = 3;
};

// A cut as an editor could have made it: on the grid of the timeline.
ExchangeTimeline randomCut(unsigned seed, const Options& options = {}) {
    std::mt19937 random(seed);
    const auto any = [&random](int from, int to) { return std::uniform_int_distribution<int>(from, to)(random); };
    ExchangeTimeline cut;
    cut.name = text("Reel %1 – Schnitt").arg(seed);
    cut.rate = Rates[seed % Rates.size()];
    cut.start = cut.rate.nominalFramesPerSecond() * 3600LL;
    cut.size = QSize(3840, 2160);
    struct Source { QString file, reel; FrameRate rate; std::int64_t start, frames; };
    std::vector<Source> sources;
    for (int index = 0; index < 6; ++index) {
        const FrameRate rate = options.mixedRates ? Rates[static_cast<std::size_t>(any(0, 4))] : cut.rate;
        sources.push_back({text("C:/Footage/Tag 1/A%1 & C%2.mov").arg(index, 3, 10, QLatin1Char('0')).arg(any(1, 99)), index % 2 == 0 ? text("A%1R4").arg(index, 3, 10, QLatin1Char('0')) : QString(), rate,
                           rate.nominalFramesPerSecond() * 3600LL * any(0, 20) + any(0, 500), any(4000, 9000)});
    }
    for (int track = 0; track < options.pictures + options.sounds; ++track) {
        cut.tracks.push_back({track % 2 == 0 ? text("Track \"%1\"").arg(track) : QString(), track >= options.pictures, false});
    }
    int link = 0;
    for (int track = 0; track < options.pictures + options.sounds; ++track) {
        const bool audio = track >= options.pictures;
        std::int64_t at = any(0, 50);
        bool gap = true;
        for (int index = 0; index < options.clipsPerTrack; ++index) {
            const Source& source = sources[static_cast<std::size_t>(any(0, 5))];
            ExchangeClip clip;
            clip.track = track;
            clip.start = at;
            clip.frames = any(40, 200);
            clip.file = source.file;
            clip.name = source.file.section(QLatin1Char('/'), -1);
            clip.reel = source.reel;
            clip.sourceRate = audio ? FrameRate(48000, 1) : source.rate;
            clip.fileStart = Conform::relabel(source.start, source.rate, clip.sourceRate);
            clip.sourceFrames = clip.sourceRate.nearestFrame(source.rate.timeOfFrame(source.frames));
            if (!audio && any(0, 3) == 0) {
                clip.speedPermille = std::vector<int>{500, 2000, 1500, 250}[static_cast<std::size_t>(any(0, 3))];
                clip.reverse = any(0, 1) == 1;
            }
            // Whole frames of the source, so that every format can hold it.
            clip.in = cut.rate.timeOfFrame(any(100, 1000));
            if (!gap && any(0, 2) == 0) {
                const int frames = 2 * any(2, 12);
                clip.transition = {!audio && any(0, 2) == 0 ? text("wipe") : text("crossDissolve"), frames / 2, frames / 2};
            } else if (gap && any(0, 2) == 0) {
                clip.fadeIn = any(5, 15);
            }
            if (audio && any(0, 1) == 0) {
                clip.gainDb = any(-20, 6);
            }
            clip.colour = any(0, 8);
            for (int marker = any(0, 4) == 0 ? 2 : 0; marker > 0; --marker) {
                clip.markers.push_back({(2 - marker) * 15 + 3, 1 + marker, text("Note <%1>").arg(marker), marker});
            }
            at = clip.end();
            gap = any(0, 2) == 0;
            if (gap && any(0, 1) == 0) {
                clip.fadeOut = any(5, 15);
            }
            at += gap ? any(1, 60) : 0;
            cut.clips.push_back(std::move(clip));
        }
    }
    // Sound that lies below its picture.
    for (ExchangeClip& clip : cut.clips) {
        if (clip.track == 0 && options.sounds > 0) {
            ExchangeClip* sound = nullptr;
            for (ExchangeClip& each : cut.clips) {
                sound = each.track == options.pictures && each.link == 0 ? &each : sound;
            }
            if (sound && any(0, 3) == 0) {
                clip.link = sound->link = ++link;
            }
        }
    }
    cut.markers = {{10, 1, text("Start"), 6}, {200, 24, text("Umlaut äöü & <x>"), 2}};
    cut.tidy();
    return cut;
}

struct Holds { // what a format is able to say
    bool names = true, tracks = true, kinds = true, colours = true, links = true, markers = true, file = true, exactIn = true, disabled = true, clipMarkers = true, gain = true;
};

void same(const ExchangeTimeline& a, const ExchangeTimeline& b, const Holds& holds, const QString& where) {
    require(a.rate == b.rate && a.start == b.start, where + text(": rate or start: %1, %2").arg(b.start).arg(a.start));
    check(a.clips.size() == b.clips.size(), where + text(": %1 clips instead of %2").arg(b.clips.size()).arg(a.clips.size()));
    if (holds.tracks) {
        check(a.name == b.name, where + text(": name ") + b.name);
        check(a.tracks.size() == b.tracks.size(), where + text(": %1 tracks instead of %2").arg(b.tracks.size()).arg(a.tracks.size()));
        for (std::size_t index = 0; index < std::min(a.tracks.size(), b.tracks.size()); ++index) {
            check(a.tracks[index].audio == b.tracks[index].audio && a.tracks[index].name == b.tracks[index].name, where + text(": track %1 is \"%2\"").arg(index).arg(b.tracks[index].name));
        }
    }
    if (holds.markers) {
        check(a.markers == b.markers, where + text(": markers (%1, %2)").arg(a.markers.size()).arg(b.markers.size()));
    }
    int wrong = 0;
    for (std::size_t index = 0; index < std::min(a.clips.size(), b.clips.size()); ++index) {
        const ExchangeClip& x = a.clips[index];
        const ExchangeClip& y = b.clips[index];
        const double frame = 1.0 / a.rate.framesPerSecond();
        QStringList bad;
        const auto expect = [&bad](bool good, const char* what, const QString& detail = {}) { if (!good) { bad.append(text(what) + QLatin1Char(' ') + detail); } };
        expect(x.track == y.track && x.start == y.start && x.frames == y.frames, "place", text("%1+%2 on %3, was %4+%5 on %6").arg(y.start).arg(y.frames).arg(y.track).arg(x.start).arg(x.frames).arg(x.track));
        expect(!holds.file || x.file == y.file, "file", y.file);
        expect(!holds.names || x.name == y.name, "name", y.name);
        expect(x.reel == y.reel || !holds.tracks, "reel", y.reel);
        double in = seconds(y.in) - seconds(x.in);
        if (!y.fileStart) { // counted from zero
            in -= seconds(a.rate.timeOfFrame(Conform::relabel(*x.fileStart, x.sourceRate, a.rate)));
        } else {
            expect(x.sourceRate == y.sourceRate && x.fileStart == y.fileStart && std::abs(x.sourceFrames - y.sourceFrames) <= (holds.exactIn ? 0 : x.sourceRate.num / 24), "source",
                   text("%1/%2 start %3 (%4) length %5 (%6)").arg(y.sourceRate.num).arg(y.sourceRate.den).arg(*y.fileStart).arg(*x.fileStart).arg(y.sourceFrames).arg(x.sourceFrames));
        }
        expect(std::abs(in) < (holds.exactIn ? 2.0e-6 : 1.01 * frame), "in", text("%1 frames off").arg(in / frame));
        expect(std::abs(x.speedPermille - y.speedPermille) <= (holds.exactIn ? 0 : 2) && x.reverse == y.reverse, "speed", QString::number(y.speedPermille));
        expect(x.transition.frames() == y.transition.frames() && x.transition.before == y.transition.before && (!holds.kinds || x.transition == y.transition), "transition",
               text("%1 %2+%3, was %4 %5+%6").arg(y.transition.kind).arg(y.transition.before).arg(y.transition.after).arg(x.transition.kind).arg(x.transition.before).arg(x.transition.after));
        expect(x.fadeIn == y.fadeIn && x.fadeOut == y.fadeOut, "fades", text("%1/%2, was %3/%4").arg(y.fadeIn).arg(y.fadeOut).arg(x.fadeIn).arg(x.fadeOut));
        expect(!holds.gain || std::abs(x.gainDb - y.gainDb) < 0.01, "gain", QString::number(y.gainDb));
        expect(!holds.colours || x.colour == y.colour, "colour", QString::number(y.colour));
        expect(!holds.links || x.link == 0 || x.link == y.link, "link", QString::number(y.link));
        expect(!holds.disabled || x.disabled == y.disabled, "disabled");
        expect(!holds.clipMarkers || x.markers == y.markers, "markers", QString::number(y.markers.size()));
        if (!bad.isEmpty() && ++wrong <= 4) {
            check(false, where + text(", clip %1: ").arg(index) + bad.join(text("; ")));
        }
    }
    check(wrong <= 4, where + text(": %1 clips differ").arg(wrong));
}

// Of an EDL: what one video track and the sound of a cut look like there.
ExchangeTimeline asEdl(const ExchangeTimeline& cut, int videoTrack) {
    ExchangeTimeline part = cut;
    part.clips.clear();
    std::vector<int> place(cut.tracks.size(), -1);
    place[static_cast<std::size_t>(videoTrack)] = 0;
    part.tracks = {ExchangeTrack{}};
    for (std::size_t track = 0; track < cut.tracks.size(); ++track) {
        if (cut.tracks[track].audio) {
            place[track] = static_cast<int>(part.tracks.size());
            part.tracks.push_back({QString(), true, false});
        }
    }
    for (ExchangeClip clip : cut.clips) {
        clip.track = place[static_cast<std::size_t>(clip.track)];
        if (clip.track >= 0) {
            part.clips.push_back(clip);
        }
    }
    part.tidy();
    return part;
}

void thereAndBack(const QString& folder) {
    QString error;
    for (unsigned seed = 1; seed <= 25; ++seed) {
        ExchangeTimeline cut = randomCut(seed);
        cut.clips[2].disabled = true;
        for (const auto& [ending, holds] : {std::pair("otio", Holds()), std::pair("fcpxml", Holds()), std::pair("aaf", Holds())}) {
            const QString path = folder + text("/cut%1.%2").arg(seed).arg(text(ending));
            Holds able = holds;
            ExchangeTimeline sent = cut;
            if (QLatin1String(ending) == QLatin1String("aaf")) {
                able.exactIn = false;
                able.clipMarkers = false;
            }
            require(ExchangeFormat::write(sent, path, &error), error);
            const auto back = ExchangeFormat::read(path, cut.rate, &error);
            require(back.has_value(), path + QLatin1Char(' ') + error);
            same(cut, *back, able, text("%1 of %2").arg(text(ending)).arg(seed));
        }
        ExchangeTimeline bare = cut; // the OTIO reader of AAF wants marker colours only Avid writes
        bare.markers.clear();
        require(ExchangeFormat::write(bare, folder + text("/plain%1.aaf").arg(seed), &error), error);
        ExchangeTimeline edl = randomCut(seed, {12, false, 1, 3});
        for (ExchangeClip& clip : edl.clips) {
            clip.reverse = clip.reverse && clip.speedPermille >= 1000;
        }
        const QString path = folder + text("/cut%1.edl").arg(seed);
        ExchangeTimeline sent = edl;
        for (ExchangeClip& clip : sent.clips) { // for other readers, that know no black
            clip.fadeIn = clip.fadeOut = 0;
        }
        require(ExchangeFormat::write(sent, folder + text("/plain%1.edl").arg(seed), &error), error);
        sent = edl;
        require(ExchangeFormat::write(sent, path, &error), error);
        const auto back = ExchangeFormat::read(path, edl.rate, &error);
        require(back.has_value(), error);
        Holds able;
        able.tracks = able.colours = able.links = able.markers = able.exactIn = able.clipMarkers = able.gain = false;
        same(asEdl(edl, 0), *back, able, text("edl of %1").arg(seed));
    }
}

void foreignFiles() {
    QString error;
    // As a cutting room writes it: an hour of start, a dissolve, a speed, black.
    const QByteArray list = "TITLE:   REEL 3\r\nFCM: NON-DROP FRAME\r\n\r\n"
                            "001  A001C003 V     C        01:00:10:00 01:00:12:00 01:00:00:00 01:00:02:00\r\n"
                            "* FROM CLIP NAME: A001C003_230101.mov\r\n"
                            "002  A001C003 V     C        01:00:12:00 01:00:12:00 01:00:02:00 01:00:02:00\r\n"
                            "002  B002C001 V     D    024 02:00:00:00 02:00:04:00 01:00:02:00 01:00:06:00\r\n"
                            "* FROM CLIP NAME: A001C003_230101.mov\r\n* TO CLIP NAME: B002C001_230102.mov\r\n"
                            "003  A001C003 V     C        01:01:00:00 01:01:04:00 01:00:06:00 01:00:08:00\r\n"
                            "M2   A001C003       048.0                01:01:00:00\r\n"
                            "* LOC: 01:00:07:00 RED     FIX THE EDGE\r\n"
                            "004  C003     AA/V  C        03:00:00:00 03:00:01:00 01:00:08:00 01:00:09:00\r\n"
                            "005  A001C003 V     C        01:01:00:00 01:01:01:00 01:00:10:00 01:00:11:00\r\n"
                            "M2   A001C003      -024.0                01:01:00:23\r\n";
    auto cut = ExchangeFormat::readEdl(list, FrameRate(24, 1), &error);
    require(cut.has_value(), error);
    cut->tidy();
    const auto on = [&cut](int track) { std::vector<const ExchangeClip*> all; for (const auto& each : cut->clips) { if (each.track == track) { all.push_back(&each); } } return all; };
    const auto v = on(0);
    require(v.size() == 5 && cut->start == 86400 && cut->tracks.size() == 3, text("Five pictures, two sounds: %1").arg(v.size()));
    check(v[0]->frames == 48 + 12 && v[1]->start == 60 && v[1]->frames == 84 && v[1]->transition.before == 12 && v[1]->transition.after == 12, text("The dissolve begins at its edit."));
    check(seconds(v[1]->in) == 7200.5 && v[0]->name == text("A001C003_230101.mov") && v[1]->name == text("B002C001_230102.mov"), text("Its source moved along: %1").arg(seconds(v[1]->in)));
    check(v[2]->speedPermille == 2000 && !v[2]->reverse && v[4]->reverse && v[4]->speedPermille == 1000, text("Speeds"));
    check(cut->markers.size() == 1 && cut->markers[0].frame == 168 && cut->markers[0].colour == 6 && cut->markers[0].label == text("FIX THE EDGE"), text("Locator"));
    check(v[3]->link > 0 && on(1).size() == 1 && on(1)[0]->link == v[3]->link && on(2).size() == 1, text("AA/V: picture with two sounds"));

    const QByteArray drop = "TITLE: X\nFCM: DROP FRAME\n001 T1 V C 00:01:00;02 00:02:00;02 01:00:00;00 01:01:00;02\n";
    cut = ExchangeFormat::readEdl(drop, FrameRate(30000, 1001), &error);
    require(cut.has_value(), error);
    check(cut->dropFrame && cut->clips[0].frames == 1800 && cut->start == 107892, text("Drop-frame: %1 frames, start %2").arg(cut->clips[0].frames).arg(cut->start));
    check(!ExchangeFormat::readEdl("TITLE: nothing\n", FrameRate(25, 1), &error) && !error.isEmpty(), text("An empty list is refused."));
    check(!ExchangeFormat::readEdl("001 T V C 01:00:00:29 01:00:01:00 01:00:00:00 01:00:01:00\n", FrameRate(25, 1), &error), text("Frame 29 at 25 fps is refused."));

    // As Final Cut writes it: a primary storyline with both, connected clips, a ramp.
    const QByteArray xml = R"(<?xml version="1.0" encoding="UTF-8"?><!DOCTYPE fcpxml><fcpxml version="1.9"><resources>
<format id="r1" name="FFVideoFormat1080p25" frameDuration="100/2500s" width="1920" height="1080"/>
<asset id="r2" name="Interview" start="36000s" duration="60s" hasVideo="1" format="r1" hasAudio="1" audioSources="1" audioChannels="2"><media-rep kind="original-media" src="file:///Volumes/Media/Interview%201.mov"/></asset>
<asset id="r3" name="Broll" src="file:///Volumes/Media/broll.mov" start="0s" duration="20s" hasVideo="1" format="r1"/>
<effect id="r4" name="Cross Dissolve" uid="x"/></resources>
<library><event name="E"><project name="Film"><sequence format="r1" duration="30s" tcStart="3600s" tcFormat="NDF"><spine>
<asset-clip ref="r2" offset="3600s" name="Interview" start="36010s" duration="10s">
 <asset-clip ref="r3" lane="1" offset="36012s" name="Broll" start="5s" duration="2s"><marker start="6s" duration="1/25s" value="Look"/></asset-clip>
 <asset-clip ref="r3" lane="1" offset="36013s" name="Overlap" start="0s" duration="2s"/>
</asset-clip>
<transition name="Cross Dissolve" offset="90240/25s" duration="1s"/>
<gap name="Gap" offset="3610s" start="3600s" duration="1s"/>
<asset-clip ref="r3" offset="3611s" name="Ramp" start="0s" duration="4s"><timeMap><timept time="0s" value="0s" interp="linear"/><timept time="2s" value="2s" interp="linear"/><timept time="4s" value="8s" interp="linear"/></timeMap></asset-clip>
</spine></sequence></project></event></library></fcpxml>)";
    cut = ExchangeFormat::readFcpXml(xml, &error);
    require(cut.has_value(), error);
    cut->tidy();
    const auto named = [&cut](const char* name, bool audio, int which = 0) -> const ExchangeClip& {
        for (const ExchangeClip& each : cut->clips) {
            if (each.name == text(name) && cut->tracks[static_cast<std::size_t>(each.track)].audio == audio && which-- == 0) {
                return each;
            }
        }
        require(false, text("No clip %1").arg(text(name)));
        return cut->clips[0];
    };
    check(cut->start == 90000 && named("Interview", false).start == 0 && named("Interview", false).frames == 250 && seconds(named("Interview", false).in) == 10.0 && *named("Interview", false).fileStart == 900000 &&
              named("Interview", false).file == text("/Volumes/Media/Interview 1.mov"),
          text("Primary clip: %1").arg(named("Interview", false).file));
    check(named("Interview", true).link == named("Interview", false).link && named("Interview", true).link > 0 && named("Interview", false).fadeOut == 10, text("Its sound, its fade: %1").arg(named("Interview", false).fadeOut));
    check(named("Broll", false).start == 50 && named("Broll", false).markers.size() == 1 && named("Broll", false).markers[0].frame == 25 && named("Broll", false).track < named("Interview", false).track,
          text("The connected clip lies above, at its place in the clip below."));
    check(named("Overlap", false).start == 75 && named("Overlap", false).track != named("Broll", false).track, text("Two on one lane get two tracks."));
    check(named("Ramp", false, 0).speedPermille == 1000 && named("Ramp", false, 1).speedPermille == 3000 && named("Ramp", false, 1).start == 325 && seconds(named("Ramp", false, 1).in) == 2.0 && !cut->notes.isEmpty(),
          text("A ramp in straight pieces"));
    check(!ExchangeFormat::readFcpXml("<xmeml version=\"5\"/>", &error) && error.contains(text("OTIO")) && !ExchangeFormat::readFcpXml("<fcpxml><resources>", &error), text("Other or cut off XML"));

    // OTIO of another program: Clip.1, no global start, nested, a freeze.
    const QByteArray otio = R"({"OTIO_SCHEMA":"Timeline.1","name":"T","global_start_time":null,"metadata":{},"tracks":{"OTIO_SCHEMA":"Stack.1","children":[
{"OTIO_SCHEMA":"Track.1","kind":"Video","name":"base","children":[
 {"OTIO_SCHEMA":"Clip.1","name":"a","source_range":{"OTIO_SCHEMA":"TimeRange.1","start_time":{"OTIO_SCHEMA":"RationalTime.1","rate":24.0,"value":86410.0},"duration":{"OTIO_SCHEMA":"RationalTime.1","rate":24.0,"value":30.0}},
  "media_reference":{"OTIO_SCHEMA":"ExternalReference.1","target_url":"/x/a.mov","available_range":{"start_time":{"rate":24.0,"value":86400.0},"duration":{"rate":24.0,"value":100.0}}},"effects":[{"OTIO_SCHEMA":"FreezeFrame.1"}],"markers":[]},
 {"OTIO_SCHEMA":"Stack.1","name":"nest","source_range":{"start_time":{"rate":24.0,"value":5.0},"duration":{"rate":24.0,"value":10.0}},"children":[
   {"OTIO_SCHEMA":"Track.1","kind":"Video","children":[{"OTIO_SCHEMA":"Clip.1","name":"b","source_range":{"start_time":{"rate":24.0,"value":0.0},"duration":{"rate":24.0,"value":8.0}},"media_reference":{"OTIO_SCHEMA":"MissingReference.1"}},
     {"OTIO_SCHEMA":"Clip.1","name":"c","source_range":{"start_time":{"rate":24.0,"value":50.0},"duration":{"rate":24.0,"value":40.0}},"media_reference":null}]}]}]}]}})";
    cut = ExchangeFormat::readOtio(otio, &error);
    require(cut.has_value(), error);
    cut->tidy();
    require(cut->clips.size() == 3 && cut->rate == FrameRate(24, 1), text("Three clips"));
    check(cut->clips[0].speedPermille == 10 && seconds(cut->clips[0].in) == 10.0 / 24.0 && cut->clips[1].start == 30 && cut->clips[1].frames == 3 && cut->clips[2].start == 33 && cut->clips[2].frames == 7 &&
              std::abs(seconds(cut->clips[1].in) - 5.0 / 24.0) < 1.0e-6,
          text("Nested, trimmed: %1+%2, %3+%4").arg(cut->clips[1].start).arg(cut->clips[1].frames).arg(cut->clips[2].start).arg(cut->clips[2].frames));
}

// Cut off anywhere, changed anywhere: a message or a timeline, never a crash.
void damaged() {
    ExchangeTimeline cut = randomCut(3, {6, true, 2, 2});
    std::mt19937 random(8);
    int refused = 0;
    int tried = 0;
    const auto attempt = [&](const auto& reader, const QByteArray& data) {
        for (int round = 0; round < 250; ++round) {
            QByteArray broken = data;
            if (round % 3 == 0) {
                broken.truncate(static_cast<qsizetype>(random() % static_cast<unsigned>(data.size())));
            }
            for (int change = round % 5; change > 0 && !broken.isEmpty(); --change) {
                broken[static_cast<qsizetype>(random() % static_cast<unsigned>(broken.size()))] = static_cast<char>(random());
            }
            QString error;
            auto result = reader(broken, &error);
            if (result) {
                result->tidy();
            } else {
                require(!error.isEmpty(), text("Refused without a word."));
            }
            refused += result ? 0 : 1;
            ++tried;
        }
    };
    attempt([](const QByteArray& data, QString* error) { return ExchangeFormat::readOtio(data, error); }, ExchangeFormat::writeOtio(cut));
    attempt([](const QByteArray& data, QString* error) { return ExchangeFormat::readFcpXml(data, error); }, ExchangeFormat::writeFcpXml(cut));
    attempt([](const QByteArray& data, QString* error) { return ExchangeFormat::readEdl(data, FrameRate(24, 1), error); }, ExchangeFormat::writeEdl(cut, 0));
    attempt([](const QByteArray& data, QString* error) { return ExchangeFormat::readAaf(data, error); }, ExchangeFormat::writeAaf(cut));
    std::printf("damaged files: %d of %d refused, the others read\n", refused, tried);
}

void container() {
    std::mt19937 random(2);
    CompoundFile::Entry root;
    root.name = text("Root Entry");
    root.folder = true;
    root.classId = QByteArray(16, 'r');
    for (int index = 0; index < 700; ++index) {
        CompoundFile::Entry entry{text("item %1").arg(index), index % 7 == 0, index % 7 == 0 ? QByteArray(16, 'c') : QByteArray(), {}, {}};
        const int size = index == 3 ? 5000000 : index % 11 == 0 ? 0 : static_cast<int>(random() % 9000);
        if (entry.folder) {
            entry.children.push_back({text("inside"), false, {}, QByteArray(size, 'x'), {}});
        } else {
            entry.data = QByteArray(size, static_cast<char>(index));
        }
        root.children.push_back(std::move(entry));
    }
    const QByteArray bytes = CompoundFile::serialize(root, QByteArray(16, 'h'));
    const auto back = CompoundFile::parse(bytes);
    require(back && back->children.size() == root.children.size(), text("The container is not read."));
    for (const CompoundFile::Entry& each : root.children) {
        const CompoundFile::Entry* found = back->find(each.name);
        require(found && found->folder == each.folder && found->data == each.data && (!each.folder || (found->classId == each.classId && found->children[0].data == each.children[0].data)), each.name);
    }
}

// A timeline of the project, whole and as other programs get it.
void records(const QString& folder) {
    const MediaMatcher::Original film{text("C:/m/film.mov"), FrameRate(25, 1), 5000, 90000, text("A001"), true, true};
    const FrameRate rate(24, 1);
    TimelineClip clip;
    clip.id = 1;
    clip.trackId = 2;
    clip.startFrame = 12;
    clip.durationFrames = 100;
    clip.sourcePath = "C:/m/film.mov";
    clip.sourceRate = film.rate;
    clip.sourceFrameCount = film.frames;
    clip.sourceStartFrame = 77;
    clip.linkGroupId = 4;
    clip.colour = 5;
    clip.markers.push_back({90, 3, ClipMarkerKind::Note, "here", 0, 2});
    auto look = std::make_shared<EffectInstance>(ClipLook::blank(true));
    look->values[ClipLook::Rotation] = 12.0F;
    clip.look = look;
    TimelineClip back = clip;
    back.id = 2;
    back.startFrame = 112;
    back.linkGroupId = 0;
    back.markers.clear();
    back.retime.speedPermille = 1500;
    back.retime.reverse = true;
    back.transition = TransitionStyle(TransitionKind::Push);
    back.transitionFrames = 20;
    TimelineClip sound = clip;
    sound.id = 3;
    sound.trackId = 4;
    sound.sourceRate = FrameRate(48000, 1);
    sound.sourceFrameCount = 9600000;
    sound.look = nullptr;
    sound.markers.clear();
    TimelineRecord record;
    TimelineTracks tracks;
    for (const auto& [id, name] : {std::pair(9, "Titles"), std::pair(2, "")}) {
        TimelineTrack track;
        track.id = id;
        track.customName = name;
        tracks.push_back(track);
    }
    TimelineTrack audio;
    audio.id = 4;
    audio.type = TimelineTrackType::Audio;
    tracks.push_back(audio);
    record.model = TimelineModel::of({clip, back, sound}, tracks, rate);
    record.settings.resolution = QSize(2048, 858);
    record.settings.startTimecode = text("01:00:00:00");
    const TimelineExchange::Originals media{{film.path, film}};
    const std::vector<MediaMatcher::Original> chosen{film, film, {film.path, FrameRate(48000, 1), 9600000, Conform::relabel(90000, FrameRate(25, 1), FrameRate(48000, 1)), film.reel}};
    QString error;
    for (const char* ending : {"otio", "fcpxml", "aaf"}) {
        const bool whole = QLatin1String(ending) == QLatin1String("otio");
        ExchangeTimeline cut = TimelineExchange::fromRecord(record, text("Show"), media, whole);
        const QString path = folder + text("/record.") + text(ending);
        require(ExchangeFormat::write(cut, path, &error), error);
        const auto read = ExchangeFormat::read(path, rate, &error);
        require(read.has_value(), error);
        const auto matches = MediaMatcher::match(*read, {film});
        require(matches.size() == 3 && matches[0].certain() && matches[1].certain(), text("%1: the film is found").arg(text(ending)));
        const TimelineRecord again = TimelineExchange::toRecord(*read, chosen, TimelineSettings());
        require(again.model.clips().size() == 3, text("Three clips"));
        for (std::size_t index = 0; index < 3; ++index) {
            const TimelineClip& x = record.model.clips()[index];
            const auto found = std::find_if(again.model.clips().begin(), again.model.clips().end(), [&](const TimelineClip& each) {
                return each.startFrame == x.startFrame && again.model.isVideoClip(each) == record.model.isVideoClip(x);
            });
            require(found != again.model.clips().end(), text("%1: clip %2 is gone").arg(text(ending)).arg(index));
            check(found->durationFrames == x.durationFrames && std::abs(found->sourceStartFrame - x.sourceStartFrame) <= (whole ? 0 : 1) && found->retime == x.retime && found->sourcePath == x.sourcePath &&
                      found->transitionFrames == x.transitionFrames && found->transition.kind == x.transition.kind && found->colour == x.colour,
                  text("%1: clip %2: in %3 (%4), length %5 (%6), speed %7").arg(text(ending)).arg(index).arg(found->sourceStartFrame).arg(x.sourceStartFrame).arg(found->durationFrames).arg(x.durationFrames).arg(found->retime.speedPermille));
            check(!whole || (found->look == nullptr) == (x.look == nullptr), text("The look goes along."));
        }
        check(again.settings.startTimecode == text("01:00:00:00") && (again.settings.resolution == QSize(2048, 858) || QLatin1String(ending) == QLatin1String("aaf")) && again.model.frameRate() == rate, text("%1: format").arg(text(ending)));
        check(!whole || (again.model.trackById(9) && again.model.trackById(9)->customName == "Titles"), text("Tracks keep their number."));
    }
}

void originals() {
    using MediaMatcher::Original;
    ExchangeTimeline cut;
    cut.rate = FrameRate(24, 1);
    cut.tracks = {{QString(), false, false}, {QString(), true, false}};
    const auto add = [&cut](const char* name, const char* file, const char* reel, std::int64_t in, int track = 0) {
        ExchangeClip clip;
        clip.track = track;
        clip.start = static_cast<std::int64_t>(cut.clips.size()) * 100;
        clip.frames = 48;
        clip.name = text(name);
        clip.file = text(file);
        clip.reel = text(reel);
        clip.sourceRate = cut.rate;
        clip.in = cut.rate.timeOfFrame(in);
        cut.clips.push_back(clip);
    };
    const std::int64_t hour = 86400;
    const std::vector<Original> bin{{text("D:/Day1/A001C001.mxf"), FrameRate(24, 1), 1000, hour, text("A001"), true, true},
                                    {text("D:/Day1/A001C002.mxf"), FrameRate(24, 1), 1000, hour + 2000, text("A001"), true, true},
                                    {text("D:/Day2/A001C001.mxf"), FrameRate(24, 1), 1000, 5 * hour, text("B007"), true, true},
                                    {text("D:/Copy/A001C002.mov"), FrameRate(24, 1), 1000, hour + 2000, text("A001"), true, true},
                                    {text("D:/sound.wav"), FrameRate(48000, 1), 4800000, 0, QString(), false, true}};
    add("", "", "A001", hour + 100);                       // reel and time: one
    add("A001C001.mov", "", "", 5 * hour + 10);            // a proxy's name, two of it: the time says which
    add("A001C002.mov", "", "A001", hour + 2100);          // the same take twice: ask
    add("A001C001.mov", "D:/Day2/A001C001.mxf", "", 0);    // the path wins
    add("nobody", "", "Z999", 3 * hour);                   // offline
    add("", "", "", hour + 2010);                          // the time alone: two copies
    add("sound", "", "", 10, 1);
    add("sound", "", "", 10, 0);                           // no picture in it
    const auto matches = MediaMatcher::match(cut, bin);
    const auto best = [&matches](std::size_t index) { return matches[index].candidates.empty() ? -1 : matches[index].candidates[0].original; };
    check(best(0) == 0 && matches[0].certain() && matches[0].candidates[0].reasons == (MediaMatcher::SameReel | MediaMatcher::SameTimecode), text("Reel and timecode"));
    check(best(1) == 2 && matches[1].certain() && matches[1].candidates.size() == 1, text("Name and timecode: %1").arg(best(1)));
    check(matches[2].candidates.size() == 2 && !matches[2].certain(), text("Two copies are a question."));
    check(best(3) == 2 && matches[3].certain(), text("The whole path"));
    check(matches[4].candidates.empty(), text("Nothing for a stranger"));
    check(matches[5].candidates.size() == 2 && !matches[5].certain(), text("Time alone: %1").arg(matches[5].candidates.size()));
    check(best(6) == 4 && matches[7].candidates.empty(), text("Sound for sound only"));
    check(seconds(MediaMatcher::startIn(cut.clips[0], bin[0])) == 100.0 / 24.0, text("Where in the file"));
}

// Real files: found, asked about, compared with a finished film.
void dialog(const QString& folder) {
    const QString originals = folder + text("/originals");
    require(QDir().mkpath(originals + text("/copy")), text("No folder."));
    QString error;
    const auto film = [&](const QString& name, const char* timecode) {
        fxtest::ToneFileSpec spec;
        spec.container = text("mov");
        spec.seconds = 4.0;
        spec.timecode = text(timecode);
        require(fxtest::writeToneFile(originals + name, spec, &error), error);
    };
    film(text("/A001C001.mov"), "01:00:00:00");
    film(text("/A001C002.mov"), "02:00:00:00");
    QFile::remove(originals + text("/copy/A001C002.mov"));
    require(QFile::copy(originals + text("/A001C002.mov"), originals + text("/copy/A001C002.mov")), text("No copy."));
    const auto probed = OriginalProbe::read(originals + text("/A001C002.mov"));
    require(probed && probed->start == 2 * 86400 && probed->frames == 96 && probed->picture && probed->sound, text("What the file says"));

    const QString list = folder + text("/cut.edl");
    QFile file(list);
    require(file.open(QIODevice::WriteOnly), text("No list."));
    file.write("TITLE: Dialog\nFCM: NON-DROP FRAME\n"
               "001 A001C001 V C 01:00:01:00 01:00:02:00 01:00:00:00 01:00:01:00\n"
               "002 A001C002 V C 02:00:01:00 02:00:02:00 01:00:01:00 01:00:02:00\n"
               "003 A001C002 V C 02:00:02:00 02:00:03:00 01:00:02:00 01:00:03:00\n"
               "004 GONE V C 05:00:02:00 05:00:03:00 01:00:03:00 01:00:04:00\n");
    file.close();
    TimelineSettings settings;
    settings.frameRate = FrameRate(24, 1);
    ConformDialog window({list, {originals + text("/A001C001.mov")}, settings, false});
    window.show();
    const auto settle = [&window] {
        QElapsedTimer clock;
        clock.start();
        while (window.isBusy() && clock.elapsed() < 20000) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        }
        require(!window.isBusy(), text("The dialog does not finish."));
    };
    settle();
    auto* table = window.findChild<QTableView*>(text("conformTable"));
    auto* candidates = window.findChild<QComboBox*>(text("conformCandidates"));
    require(table && candidates && table->model()->rowCount() == 4 && window.isVisible(), text("Four clips, and it waits as some are open."));
    check(window.chosen()[0].path.endsWith(text("A001C001.mov")) && window.chosen()[1].path.isEmpty(), text("Only the bin so far."));
    window.addFolder(originals);
    settle();
    check(window.chosen()[1].path.isEmpty() && table->model()->index(1, 5).data().toString().contains(QLatin1Char('2')), text("Two copies: ") + table->model()->index(1, 5).data().toString());
    table->selectRow(1);
    settle();
    require(candidates->count() == 3 && candidates->currentIndex() == -1, text("Both copies, and none: %1").arg(candidates->count()));
    window.choose(candidates->itemData(1).toInt());
    settle();
    check(!window.chosen()[1].path.isEmpty() && window.chosen()[2].path == window.chosen()[1].path && window.chosen()[3].path.isEmpty(), text("The other clip of that take followed."));
    window.setReference(originals + text("/A001C001.mov"));
    settle();
    check(!table->model()->index(0, 7).data().toString().isEmpty() && !table->model()->index(2, 7).data().toString().isEmpty() && table->model()->index(3, 7).data().toString().isEmpty(),
          text("Every found clip was compared."));
    const TimelineRecord record = TimelineExchange::toRecord(window.timeline(), window.chosen(), settings);
    check(record.model.clips().size() == 4 && record.model.clips()[1].sourceStartFrame == 24 && record.model.clips()[2].sourceStartFrame == 48, text("The clips begin where the timecode says."));

    // Alike: another size, brightness and a crop of the sides. Not: another picture.
    QImage picture(640, 360, QImage::Format_RGB32);
    picture.fill(Qt::darkGray);
    QImage other = picture;
    {
        QPainter a(&picture);
        a.fillRect(80, 40, 200, 220, Qt::white);
        a.fillRect(400, 200, 120, 100, Qt::black);
        QPainter b(&other);
        b.fillRect(0, 250, 640, 110, Qt::white);
    }
    QImage darker = picture.copy(40, 0, 560, 360).scaled(280, 180, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_RGBA64);
    {
        QPainter c(&darker);
        c.fillRect(darker.rect(), QColor(0, 0, 0, 90));
    }
    check(OriginalProbe::likeness(picture, darker) > 0.95 && OriginalProbe::likeness(picture, other) < 0.4,
          text("Likeness %1, %2").arg(OriginalProbe::likeness(picture, darker)).arg(OriginalProbe::likeness(picture, other)));
}

void cost(const QString& folder) {
    ExchangeTimeline cut = randomCut(1, {2500, true, 2, 2});
    std::vector<MediaMatcher::Original> bin;
    for (int index = 0; index < 5000; ++index) {
        bin.push_back({text("D:/m/A%1C001.mov").arg(index, 4, 10, QLatin1Char('0')), FrameRate(24, 1), 5000, index * 6000LL + 1, text("A%1").arg(index, 4, 10, QLatin1Char('0')), true, true});
    }
    QString error;
    for (const char* ending : {"otio", "fcpxml", "edl", "aaf"}) {
        const QString path = folder + text("/long.") + text(ending);
        QElapsedTimer clock;
        clock.start();
        ExchangeTimeline sent = cut;
        require(ExchangeFormat::write(sent, path, &error), error);
        const double write = msSince(clock);
        clock.restart();
        const auto back = ExchangeFormat::read(path, cut.rate, &error);
        require(back.has_value(), error);
        const double read = msSince(clock);
        std::printf("10000 clips as %-6s: write %.0f ms, read %.0f ms, %.1f MB\n", ending, write, read, static_cast<double>(QFile(path).size()) / 1048576.0);
        check(write < 3000.0 && read < 3000.0, text("%1 is slow.").arg(text(ending)));
    }
    QElapsedTimer clock;
    clock.start();
    (void)MediaMatcher::match(cut, bin);
    std::printf("10000 clips against 5000 originals: %.0f ms\n", msSince(clock));
    check(msSince(clock) < 1500.0, text("Matching is slow."));
}

} // namespace

int main(int argc, char* argv[]) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    QApplication application(argc, argv);
    QTemporaryDir temporary;
    const QString folder = argc > 1 ? QString::fromLocal8Bit(argv[1]) : temporary.path();
    const auto timed = [](const char* name, const auto& part) {
        QElapsedTimer clock;
        clock.start();
        part();
        std::printf("%-10s %.0f ms\n", name, msSince(clock));
    };
    timed("container", container);
    timed("foreign", foreignFiles);
    timed("originals", originals);
    timed("roundtrip", [&folder] { thereAndBack(folder); });
    timed("records", [&folder] { records(folder); });
    timed("dialog", [&folder] { dialog(folder); });
    timed("damaged", damaged);
    timed("cost", [&folder] { cost(folder); });
    return fxtest::finish("conform_exchange_tests");
}
