#pragma once

// One job of the suite: footage as files, a timeline, the graphs of its clips, the
// export and the finished file. finish() saves and reads every graph as a project
// does, exports on the threads of the program while the GUI thread goes on, and
// watches that thread, the memory and the time.

#include "App/Export/VideoExportRequest.h"
#include "Support/TestCheck.h"
#include "backend/Effects/Templates/TemplateParts.h"
#include "backend/Viewer/Decode/VideoStreamDecoder.h"

#include <QImage>
#include <QTemporaryDir>

#include <array>
#include <functional>
#include <initializer_list>
#include <memory>
#include <vector>

namespace production {

using fxtest::check;
using fxtest::require;
using Rgb = std::array<double, 3>; // 0 .. 255

struct Budget {
    double frameMs = 250.0; // decode, graph, render, encode
    double growthMb = 48.0; // private memory a second export of the same film may keep
};

class Film final {
public:
    explicit Film(const char* name, const QSize& size = QSize(960, 540), const FrameRate& rate = FrameRate(24, 1));

    const QSize& size() const noexcept { return size_; }
    const FrameRate& rate() const noexcept { return rate_; }
    // `seconds` in frames.
    int at(double seconds) const { return static_cast<int>(std::lround(seconds * rate_.framesPerSecond())); }
    GraphWriter writer(qint64 start = 0) const { return GraphWriter(size_, rate_, start); }

    // Footage: written as ProRes and read back from the file, or a still. Into the bin.
    QString shoot(const char* file, int frames, const std::function<QImage(int frame)>& picture);
    QString still(const char* file, const QImage& picture);
    QString path(const char* file) const { return directory_.filePath(QLatin1String(file)); }

    // Clips of the first video track (or another), and of the sound tracks.
    TimelineClip& add(const QString& source, int start, int length, EffectStack effects = {}, int track = 1);
    TimelineClip& sound(const QString& source, int start, int length, int track);
    std::vector<TimelineClip>& clips() noexcept { return clips_; }
    VideoExportRequest& request() noexcept { return request_; }
    TimelineModel timeline() const;

    void finish(const Budget& budget = {}, bool twice = false);

    // What `graph` hands to Media Out over `source`: the numbers, not as colours.
    QImage numbers(const QString& source, const EffectStack& graph, int frame) const;

    // Of the finished file; `deep`: its code values in float.
    QImage frame(int index, bool deep = false);
    const QString& file() const noexcept { return file_; }
    double millisecondsAFrame() const noexcept { return frameMs_; }

private:
    double exportOnce();

    QString name_;
    QSize size_;
    FrameRate rate_;
    QTemporaryDir directory_;
    std::vector<TimelineClip> clips_;
    VideoExportRequest request_;
    QString file_;
    double frameMs_ = 0.0;
    double longestTurnMs_ = 0.0;
    std::unique_ptr<VideoStreamDecoder> decoder_;
};

// Pictures.
QImage painted(const QSize& size, const std::function<QColor(int x, int y)>& colour);
QImage gradient(const QSize& size, const QColor& above, const QColor& below);
Rgb mean(const QImage& image, const QRect& area);
double luma(const Rgb& colour);
// Mean difference of the channels, 0 .. 255.
double apart(const QImage& a, const QImage& b, const QRect& area);
// Share of the pixels that differ by more than `step`, and the box around them.
struct Change {
    double share = 0.0;
    QRect box;
};
Change changed(const QImage& a, const QImage& b, int step = 24);

// Scenes.
int both(GraphWriter& w, int first, int second);
// What the media node or the tracker of `effect` is, after GraphWriter::take().
int nodeOf(const EffectStack& stack, const char* effect, int occurrence = 0);

// Privately committed memory of the program.
double privateMb();

// The jobs, by their number in the briefing.
void shatterTitle();
void collapsingWall();
void explosion();
void tracer();
void godRays();
void photorealPlate();
void projectedPainting();
void foggyCity();
void trackedHologram();
void greenscreen();
void beautyRetouch();
void screenReplacement();
void jumpCut();
void anamorphicLook();
void hdrGrade();
void atmosMix();

} // namespace production
