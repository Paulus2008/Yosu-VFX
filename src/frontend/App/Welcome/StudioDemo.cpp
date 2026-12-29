#include "StudioDemo.h"

#include "App/Timeline/TimelineWidget.h"
#include "backend/Audio/Library/SoundCatalog.h"
#include "backend/Effects/Templates/StackTemplates.h"

#include <QCoreApplication>

#include <cmath>

namespace {

constexpr FrameRate Rate{24, 1};
constexpr int Opening = 240; // frames of the three scenes
constexpr int Map = 192;
constexpr int Type = 144;
constexpr int Total = Opening + Map + Type;
constexpr int Hit = 83;      // the name stands, the sparks fly (studioIntro)
constexpr int FirstAudio = 5;
enum AudioTrack { Music = FirstAudio, Impacts, Sweeper, Air };

int framesOf(double seconds) { return static_cast<int>(std::lround(seconds * Rate.framesPerSecond())); }

struct Builder {
    TimelineRecord record;
    ProjectSnapshot project;
    std::vector<TimelineClip> clips;

    TimelineClip& scene(const char* id, int start, int frames) {
        TimelineClip clip;
        clip.sourcePath = TimelineWidget::CompositionSource;
        clip.trackId = 1;
        clip.startFrame = start;
        clip.durationFrames = frames;
        clip.effects = std::make_shared<const EffectStack>(StackTemplates::stack(QLatin1String(id), record.settings.resolution, Rate));
        return add(std::move(clip));
    }

    // `skipped` frames of the sound lie before the clip.
    TimelineClip& sound(const char* file, int track, int start, int frames, int skipped = 0) {
        const CatalogSound& entry = SoundCatalog[static_cast<std::size_t>(soundIndex(file))];
        const QString path = soundPath(entry);
        const bool known = std::any_of(project.media.cbegin(), project.media.cend(), [&path](const ProjectMediaEntry& media) { return media.filePath == path; });
        if (!known) {
            project.media.append({path, QStringLiteral("audio"), {}});
        }
        TimelineClip clip;
        clip.sourcePath = path.toUtf8().toStdString();
        clip.trackId = track;
        clip.startFrame = start;
        clip.durationFrames = std::min(frames, framesOf(static_cast<double>(entry.seconds)) - skipped);
        clip.sourceStartFrame = skipped;
        clip.sourceRate = FrameRate(1000, 1);
        clip.sourceFrameCount = std::llround(1000.0 * static_cast<double>(entry.seconds));
        return add(std::move(clip));
    }

private:
    TimelineClip& add(TimelineClip clip) {
        clip.id = static_cast<int>(clips.size()) + 1;
        clips.push_back(std::move(clip));
        return clips.back();
    }
};

// Once round the listener and up, in front when it hits; later from the left over the head.
SpatialTrack sweep() {
    SpatialTrack path;
    const auto at = [&path](int frame, float x, float y, float z, float radius) { path.edit(frame, {x, y, z, radius}, true); };
    at(0, -0.9F, 0.7F, 0.0F, 0.1F);
    at(20, -1.0F, -0.5F, 0.1F, 0.1F);
    at(40, 0.2F, -1.0F, 0.3F, 0.15F);
    at(60, 1.0F, 0.0F, 0.6F, 0.15F);
    at(76, 0.3F, 0.6F, 1.0F, 0.25F);
    at(Hit, 0.0F, 1.0F, 0.2F, 0.5F);
    at(Opening - 30, -1.0F, 0.4F, 0.0F, 0.1F);
    at(Opening, 0.0F, 0.0F, 1.0F, 0.2F);
    at(Opening + 30, 1.0F, -0.8F, 0.1F, 0.1F);
    at(Opening + Map - 14, 1.0F, 0.6F, 0.2F, 0.1F);
    at(Opening + Map + 14, -1.0F, -0.6F, 0.2F, 0.1F);
    return path;
}

} // namespace

ProjectSnapshot StudioDemo::project(const QSize& resolution, bool withSounds) {
    Builder made;
    made.record.settings.resolution = resolution;
    made.record.settings.frameRate = Rate;
    made.record.settings.bitDepth = TimelineBitDepth::Half16;

    made.scene("scifi.studio", 0, Opening);
    TimelineClip& map = made.scene("documentary.map", Opening, Map);
    map.transition = TransitionStyle(TransitionKind::CameraPush, TransitionShape::of(TransitionKind::CameraPush), TransitionAlignment::StartAtCut);
    map.transitionFrames = 20;
    TimelineClip& type = made.scene("music.chrome", Opening + Map, Type);
    type.transition = TransitionStyle(TransitionKind::WhipPan, TransitionShape::of(TransitionKind::WhipPan), TransitionAlignment::StartAtCut);
    type.transitionFrames = 12;
    type.fadeOutFrames = 24;

    // On the beat: the type jumps with 120 BPM, and so does this.
    constexpr int Beat = 12;
    constexpr int Start = Hit + 1;
    static_assert((Opening + Map - Start) % Beat == 0);
    if (withSounds) {
        const int loop = framesOf(16.0);
        made.sound("music/thriller/thriller_mix", Music, Start, loop);
        made.sound("music/thriller/thriller_mix", Music, Start + loop, Total - Start - loop).fadeOutFrames = 36;
        made.sound("braam/deep_braam", Impacts, Hit, framesOf(6.0));
        made.sound("impact/cinema_deep_boom", Impacts, Opening + 8, framesOf(4.0));
        made.sound("impact/double_cinema_hit", Impacts, Opening + Map, framesOf(4.0));
        const int riser = framesOf(8.0);
        made.sound("riser/noise_riser_8s", Sweeper, 0, Hit, riser - Hit);
        made.sound("riser/heavy_fly_by", Sweeper, Opening - 30, 60);
        made.sound("riser/fast_whoosh", Sweeper, Opening + Map - 12, 24);
        made.sound("suspense/dark_tension_drone", Air, 0, Opening).fadeOutFrames = 48;
        made.sound("interface/hud_text_ticks", Air, Opening + 46, 36);
    }

    AudioMix& mix = made.record.processing.audioMix;
    mix.setLayout(SpeakerLayout::Surround712);
    mix.setLimiterCeiling(-1.0F);
    mix.setRoom(RoomSettings::of(RoomKind::ScoringStage));
    const auto track = [&mix](int id, float gainDb, float roomDb, float lfeDb) {
        AudioTrackMix strip = mix.track(id);
        strip.gain = LevelAutomation(gainDb, AudioTrackMix::MaximumGainDb);
        strip.roomSendDb = roomDb;
        strip.lfeSend = LevelAutomation(lfeDb, LevelAutomation::MaximumDb);
        mix.setTrack(id, strip);
    };
    track(Music, -9.0F, AudioTrackMix::RoomSendOff, LevelAutomation::MinimumDb);
    track(Impacts, -5.0F, -14.0F, -8.0F);
    track(Air, -13.0F, -12.0F, LevelAutomation::MinimumDb);
    track(Sweeper, -7.0F, -10.0F, LevelAutomation::MinimumDb);
    AudioTrackMix moving = mix.track(Sweeper);
    moving.mode = AudioTrackMode::Surround;
    moving.spatial = sweep();
    mix.setTrack(Sweeper, moving);

    made.record.model = TimelineModel::of(std::move(made.clips), TimelineModel::startingTracks(), Rate);
    for (const auto& [id, name] : {std::pair(int{Music}, "Music"), std::pair(int{Impacts}, "Impacts"), std::pair(int{Sweeper}, "Sweeper 7.1.2"), std::pair(int{Air}, "Atmosphere")}) {
        made.record.model.renameTrack(id, QCoreApplication::translate("StudioDemo", name).toStdString());
    }
    made.project.timelines.push_back({QCoreApplication::translate("StudioDemo", "Studio Demo"), std::make_shared<const TimelineRecord>(std::move(made.record))});
    made.project.scene3d = Scene3DSettings::lastAccepted();
    made.project.scene3d.showOverlays = false; // no grid through the pictures
    return std::move(made.project);
}
