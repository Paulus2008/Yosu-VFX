#include "ExportCheck.h"

#include "TimelineAudioMix.h"
#include "backend/Effects/Catalog/EffectCatalog.h"
#include "backend/Export/Audio/LoudnessNormalizer.h"
#include "backend/ImageIO/ImageSequence.h"
#include "backend/ImageIO/MediaAddress.h"

#include <QFileInfo>
#include <QObject>
#include <QSet>

#include <algorithm>

namespace {

using Level = ExportIssue::Level;
using Kind = ExportIssue::Kind;

constexpr int SampleRate = 48000;
constexpr int MaximumListed = 50; // of one kind; more help nobody
constexpr double FastestReading = 25.0; // letters per second

void add(std::vector<ExportIssue>* issues, Kind kind, Level level, const QString& text, std::int64_t frame = -1) {
    if (issues->size() < MaximumListed) {
        issues->push_back({kind, level, text, static_cast<int>(frame)});
    }
}

} // namespace

std::vector<ExportIssue> ExportCheck::offlineMedia(const VideoExportRequest& request) {
    std::vector<ExportIssue> issues;
    QSet<QString> seen;
    const auto look = [&](const QString& media, int frame) {
        const QString source = MediaAddress::sourceOf(media);
        if (source.isEmpty() || seen.contains(source)) {
            return;
        }
        seen.insert(source);
        const QString path = MediaAddress::parse(source).path;
        if (!(ImageSequence::isPattern(path) ? ImageSequence::isOnDisk(source) : QFileInfo::exists(path)) && !request.stillMedia.contains(source)) {
            add(&issues, Kind::OfflineMedia, Level::Error, QObject::tr("Media is offline: %1").arg(path), frame);
        }
    };
    for (const TimelineClip& clip : request.timeline.clips()) {
        if (clip.disabled || clip.startFrame >= request.totalFrames) {
            continue;
        }
        if (!isCompositionSource(clip.sourcePath)) {
            look(QString::fromStdString(clip.sourcePath), clip.startFrame);
        }
        if (clip.effects) {
            for (const EffectInstance& node : clip.effects->instances()) {
                if (node.enabled) {
                    look(node.media, clip.startFrame);
                }
            }
        }
    }
    return issues;
}

std::vector<ExportIssue> ExportCheck::openGraphs(const VideoExportRequest& request) {
    std::vector<ExportIssue> issues;
    for (const TimelineClip& clip : request.timeline.clips()) {
        if (clip.disabled || !clip.effects || clip.effects->isEmpty() || clip.startFrame >= request.totalFrames || !request.timeline.isVideoClip(clip)) {
            continue;
        }
        int node = -1;
        const EffectStack::OutputState state = clip.effects->outputState(&node);
        if (state != EffectStack::OutputState::MediaOutOpen && state != EffectStack::OutputState::InputOpen) {
            continue;
        }
        const QString at = request.timeline.timecode().at(clip.startFrame);
        const std::vector<EffectInstance>& nodes = clip.effects->instances();
        const auto open = std::find_if(nodes.begin(), nodes.end(), [node](const EffectInstance& instance) { return instance.nodeId == node; });
        const EffectDefinition* definition = open != nodes.end() ? EffectCatalog::instance().find(open->effectId) : nullptr;
        add(&issues, Kind::OpenGraph, Level::Warning,
            definition ? QObject::tr("The clip at %1 stays black: an input of the node \"%2\" (%3) is open.").arg(at, definition->name()).arg(node)
                       : QObject::tr("The clip at %1 stays black: nothing is connected to its Media Out.").arg(at), clip.startFrame);
    }
    return issues;
}

std::vector<ExportIssue> ExportCheck::gaps(const VideoExportRequest& request) {
    std::vector<ExportIssue> issues;
    // Between two edges of clips the picture is there or not as a whole.
    std::vector<int> edges{0, request.totalFrames};
    for (const TimelineClip& clip : request.timeline.clips()) {
        if (request.timeline.isVideoClip(clip)) {
            edges.push_back(std::clamp(clip.startFrame, 0, request.totalFrames));
            edges.push_back(std::clamp(clip.endFrame(), 0, request.totalFrames));
        }
    }
    std::sort(edges.begin(), edges.end());
    edges.erase(std::unique(edges.begin(), edges.end()), edges.end());
    int from = -1;
    for (const int edge : edges) {
        const bool empty = edge < request.totalFrames && !request.timeline.layersAt(edge).primary;
        if (empty && from < 0) {
            from = edge;
        } else if (!empty && from >= 0) {
            const TimecodeCount timecode = request.timeline.timecode();
            add(&issues, Kind::PictureGap, Level::Warning,
                QObject::tr("No picture from %1 to %2 (%n frame(s), black)", nullptr, edge - from).arg(timecode.at(from), timecode.at(edge)), from);
            from = -1;
        }
    }
    return issues;
}

std::vector<ExportIssue> ExportCheck::timecode(const VideoExportRequest& request) {
    std::vector<ExportIssue> issues;
    const TimecodeCount timecode = request.timeline.timecode();
    // The number goes back to 00:00:00:00 after a day.
    const std::int64_t day = timecode.frameOfSecond(24 * 3600);
    if (day > 0 && day < request.totalFrames) {
        add(&issues, Kind::Timecode, Level::Warning, QObject::tr("The timecode passes 24 hours and begins again at 00:00:00:00."), day);
    }
    if (exportCodecSpec(request.format.codec).imageSequence && timecode.start != 0) {
        add(&issues, Kind::Timecode, Level::Warning, QObject::tr("A picture sequence has no timecode track: the start at %1 is lost.").arg(timecode.at(0)));
    }
    return issues;
}

std::vector<ExportIssue> ExportCheck::captions(const VideoExportRequest& request) {
    std::vector<ExportIssue> issues;
    if (request.format.captions == ExportCaptions::None) {
        return issues;
    }
    const TimecodeCount timecode = request.timeline.timecode();
    const FrameRate& rate = request.frameRate;
    for (const Caption& caption : request.timeline.captions()->captions) {
        const double seconds = static_cast<double>(caption.end - caption.start) * static_cast<double>(rate.den) / static_cast<double>(rate.num);
        if (caption.start >= request.totalFrames) {
            add(&issues, Kind::Captions, Level::Warning, QObject::tr("The caption at %1 begins after the end of the timeline and is left out.").arg(timecode.at(caption.start)), caption.start);
        } else if (static_cast<double>(caption.text.size()) > FastestReading * seconds) {
            add(&issues, Kind::Captions, Level::Warning,
                QObject::tr("The caption at %1 is too short to be read (%2 letters per second).").arg(timecode.at(caption.start)).arg(qRound(static_cast<double>(caption.text.size()) / seconds)), caption.start);
        }
    }
    return issues;
}

std::vector<ExportIssue> ExportCheck::truePeak(const VideoExportRequest& request, const std::atomic<bool>& cancelled,
                                               const std::function<void(double)>& progress) {
    std::vector<ExportIssue> issues;
    const std::optional<float> ceiling = request.audioMix.limiterCeiling();
    if (exportCodecSpec(request.format.codec).imageSequence || request.format.audio.targetLufs || (ceiling && *ceiling <= HighestTruePeak)) {
        return issues; // no sound, or a limiter keeps it below: nothing to measure
    }
    AudioMixPlan plan = timelineAudioMix(request.timeline, request.audioMix, request.frameRate, SampleRate);
    if (plan.clips.empty()) {
        return issues;
    }
    QString error;
    const std::optional<Loudness> loudness = LoudnessNormalizer::measure(
        std::move(plan), request.format.audio.layout, OfflineMix::Form::Mix, request.frameRate.timeOfFrame(request.totalFrames).roundScaled(SampleRate),
        [&](double share) {
            progress(share);
            return !cancelled.load(std::memory_order_relaxed);
        },
        &error);
    if (!loudness) {
        if (!error.isEmpty()) {
            add(&issues, Kind::TruePeak, Level::Error, QObject::tr("The sound cannot be mixed: %1").arg(error));
        }
    } else if (loudness->truePeak > HighestTruePeak) {
        add(&issues, Kind::TruePeak, Level::Warning,
            QObject::tr("The sound peaks at %1 dBTP; %2 dBTP is the most that broadcasters and streaming services take. The master limiter or a loudness target of the export keeps it below.")
                .arg(static_cast<double>(loudness->truePeak), 0, 'f', 1).arg(static_cast<double>(HighestTruePeak), 0, 'f', 1));
    }
    return issues;
}

std::vector<ExportIssue> ExportCheck::run(const VideoExportRequest& request, int unbaked, const std::atomic<bool>& cancelled,
                                          const std::function<void(double)>& progress) {
    std::vector<ExportIssue> all = offlineMedia(request);
    const bool offline = !all.empty();
    if (unbaked > 0) {
        add(&all, Kind::UnbakedSimulation, Level::Warning,
            QObject::tr("%n simulation(s) are not baked. The export can simulate them while it runs, which takes longer and stores nothing.", nullptr, unbaked));
    }
    for (std::vector<ExportIssue> found : {openGraphs(request), gaps(request), timecode(request), captions(request),
                                           offline ? std::vector<ExportIssue>() : truePeak(request, cancelled, progress)}) {
        all.insert(all.end(), std::make_move_iterator(found.begin()), std::make_move_iterator(found.end()));
    }
    std::stable_sort(all.begin(), all.end(), [](const ExportIssue& a, const ExportIssue& b) { return a.level < b.level; });
    return all;
}
