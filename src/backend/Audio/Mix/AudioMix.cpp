#include "AudioMix.h"

#include "MixSettingsJson.h"

#include <QJsonArray>
#include <QJsonValue>

#include <algorithm>
#include <cmath>
#include <utility>

namespace {

constexpr float Pi = 3.14159265358979F;

AudioTrackMix clamped(AudioTrackMix mix) {
    mix.pan = std::clamp(mix.pan, -1.0F, 1.0F);
    mix.strip = mix.strip.clamped();
    mix.roomSendDb = std::clamp(mix.roomSendDb, AudioTrackMix::RoomSendOff, 12.0F);
    return mix;
}

} // namespace

std::vector<std::int64_t> AudioTrackMix::keyFrames(Keys keys) const {
    std::vector<std::int64_t> frames;
    if (keys == Keys::Room) {
        frames = spatial.keyFrames();
        const std::vector<std::int64_t> turns = rotation.keyFrames();
        const auto middle = static_cast<std::ptrdiff_t>(frames.size());
        frames.insert(frames.end(), turns.begin(), turns.end());
        std::inplace_merge(frames.begin(), frames.begin() + middle, frames.end());
        frames.erase(std::unique(frames.begin(), frames.end()), frames.end());
        return frames;
    }
    for (const Keyframe& key : (keys == Keys::Gain ? gain : lfeSend).keys()) {
        frames.push_back(key.frame);
    }
    return frames;
}

bool AudioTrackMix::moveKey(Keys keys, std::int64_t from, std::int64_t to) {
    if (keys == Keys::Room) {
        const bool moved = spatial.moveKey(from, to);
        return rotation.moveKey(from, to) || moved;
    }
    return (keys == Keys::Gain ? gain : lfeSend).moveKey(from, to);
}

void AudioTrackMix::shiftKeys(std::int64_t from, std::int64_t distance) {
    spatial.shift(from, distance);
    rotation.shift(from, distance);
    gain.shift(from, distance);
    lfeSend.shift(from, distance);
}

void AudioTrackMix::moveInRoom(std::int64_t frame, const SpatialPosition& position, bool autoKey) {
    spatial.edit(frame, position, autoKey);
    mode = AudioTrackMode::Surround;
}

void AudioTrackMix::setMode(AudioTrackMode wanted, SpeakerLayout layout) {
    if (wanted == AudioTrackMode::Direct && mode != wanted && speakers.isEmpty()) {
        constexpr int Left = 0, Right = 1, Centre = 2; // Speaker::maskBit
        if ((speakerLayoutInfo(layout).channelMask() >> Centre & 1U) != 0) {
            speakers.set(Centre, 0.0F);
        } else {
            speakers.set(Left, 0.0F);
            speakers.set(Right, 0.0F);
        }
    }
    mode = wanted;
}

void AudioTrackMix::turnField(std::int64_t frame, const SoundfieldRotation& turn, bool autoKey) {
    rotation.edit(frame, turn, autoKey);
    mode = AudioTrackMode::Surround;
}

void AudioMix::setTrack(int trackId, const AudioTrackMix& mix) {
    const AudioTrackMix value = clamped(mix);
    if (value == AudioTrackMix{}) {
        tracks_.erase(trackId);
    } else {
        tracks_[trackId] = value;
    }
}

const AudioTrackMix& AudioMix::track(int trackId) const {
    static const AudioTrackMix untouched;
    const auto found = tracks_.find(trackId);
    return found == tracks_.end() ? untouched : found->second;
}

void AudioMix::setMasterGainDb(float gainDb) {
    masterGainDb_ = std::clamp(gainDb, MinimumGainDb, MaximumGainDb);
}

void AudioMix::rescaleKeys(const FrameRate& from, const FrameRate& to) {
    for (auto& [id, mix] : tracks_) {
        mix.spatial.rescale(from, to);
        mix.rotation.rescale(from, to);
        mix.gain.rescale(from, to);
        mix.lfeSend.rescale(from, to);
    }
}

void AudioMix::setLimiterCeiling(std::optional<float> dbtp) noexcept {
    limiterCeiling_ = dbtp ? std::optional<float>(std::clamp(*dbtp, -12.0F, 0.0F)) : std::nullopt;
}

float AudioMix::trackLevel(int trackId) const {
    const AudioTrackMix mix = track(trackId);
    const bool anySolo = std::any_of(tracks_.begin(), tracks_.end(),
                                     [](const auto& entry) { return entry.second.solo; });
    if (mix.mute || (anySolo && !mix.solo)) {
        return 0.0F;
    }
    return (mix.gain.isAnimated() ? 1.0F : decibelsToGain(mix.gain.at(0.0))) * decibelsToGain(masterGainDb_);
}

std::array<float, 2> AudioMix::trackGains(int trackId) const {
    const float gain = trackLevel(trackId);
    // Constant power, scaled so the centre is unity: sqrt(2) * cos/sin.
    const float angle = (track(trackId).pan + 1.0F) * Pi / 4.0F;
    const float root2 = std::sqrt(2.0F);
    return {gain * root2 * std::cos(angle), gain * root2 * std::sin(angle)};
}

float AudioMix::decibelsToGain(float gainDb) {
    return gainDb <= MinimumGainDb ? 0.0F : std::pow(10.0F, gainDb / 20.0F);
}

float AudioMix::gainToDecibels(float gain) {
    return gain <= 0.0F ? MinimumGainDb
                        : std::max(MinimumGainDb, 20.0F * std::log10(gain));
}

QJsonObject AudioMix::toJson() const {
    QJsonArray tracks;
    for (const auto& [id, mix] : tracks_) {
        QJsonObject strip{{QStringLiteral("track"), id},
                          {QStringLiteral("gainDb"), static_cast<double>(mix.gain.at(0.0))},
                          {QStringLiteral("pan"), static_cast<double>(mix.pan)},
                          {QStringLiteral("levelByDistance"), mix.levelByDistance},
                          {QStringLiteral("mute"), mix.mute},
                          {QStringLiteral("solo"), mix.solo}};
        if (mix.gain.isAnimated()) {
            strip.insert(QStringLiteral("gain"), mix.gain.toJson());
        }
        if (mix.mode != AudioTrackMode::Stereo) {
            strip.insert(QStringLiteral("mode"), mix.mode == AudioTrackMode::Surround ? QStringLiteral("surround")
                                                                                      : QStringLiteral("direct"));
        }
        if (!(mix.strip == StripSettings{})) {
            strip.insert(QStringLiteral("strip"), mixjson::toJson(mix.strip));
        }
        if (!mix.speakers.isEmpty()) {
            strip.insert(QStringLiteral("speakers"), mixjson::toJson(mix.speakers));
        }
        if (mix.roomSendDb > AudioTrackMix::RoomSendOff) {
            strip.insert(QStringLiteral("roomSendDb"), static_cast<double>(mix.roomSendDb));
        }
        if (mix.roomByDistance) {
            strip.insert(QStringLiteral("roomByDistance"), true);
        }
        if (!(mix.spatial == SpatialTrack{})) {
            strip.insert(QStringLiteral("spatial"), mix.spatial.toJson());
        }
        if (mix.multichannel != MultichannelKind::Automatic) {
            strip.insert(QStringLiteral("multichannel"),
                         mix.multichannel == MultichannelKind::Speakers ? QStringLiteral("speakers")
                         : mix.multichannel == MultichannelKind::Object ? QStringLiteral("object")
                                                                        : QStringLiteral("ambisonics"));
        }
        if (!(mix.rotation == RotationTrack{})) {
            strip.insert(QStringLiteral("rotation"), mix.rotation.toJson());
        }
        if (!(mix.lfeSend == LevelAutomation{})) {
            strip.insert(QStringLiteral("lfeSend"), mix.lfeSend.toJson());
        }
        for (const auto& [key, channels] : {std::pair("channelMutes", mix.channelMutes),
                                            std::pair("channelSolos", mix.channelSolos)}) {
            if (channels != 0) {
                strip.insert(QLatin1String(key), static_cast<int>(channels));
            }
        }
        tracks.append(strip);
    }
    const int lfeHz = lfeFilter_ == LfeFilter::Off ? 0 : lfeFilter_ == LfeFilter::Hz80 ? 80 : 120;
    QJsonObject object{{QStringLiteral("lfeFilterHz"), lfeHz},
            {QStringLiteral("limiterDbtp"),
             limiterCeiling_ ? QJsonValue(static_cast<double>(*limiterCeiling_)) : QJsonValue()},
            {QStringLiteral("masterGainDb"), static_cast<double>(masterGainDb_)},
            {QStringLiteral("layout"), QString::fromLatin1(speakerLayoutInfo(layout_).id)},
            {QStringLiteral("tracks"), tracks}};
    if (!(eq_ == EqSettings{})) {
        object.insert(QStringLiteral("eq"), mixjson::toJson(eq_));
    }
    if (room_ != RoomSettings{}) {
        object.insert(QStringLiteral("room"), mixjson::toJson(room_));
    }
    return object;
}

AudioMix AudioMix::fromJson(const QJsonObject& object) {
    AudioMix mix;
    mix.setMasterGainDb(static_cast<float>(object.value(QStringLiteral("masterGainDb")).toDouble()));
    mix.setLayout(speakerLayoutFromId(object.value(QStringLiteral("layout")).toString()));
    const int lfeHz = object.value(QStringLiteral("lfeFilterHz")).toInt(120);
    mix.lfeFilter_ = lfeHz == 0 ? LfeFilter::Off : lfeHz == 80 ? LfeFilter::Hz80 : LfeFilter::Hz120;
    const QJsonValue ceiling = object.value(QStringLiteral("limiterDbtp"));
    mix.setLimiterCeiling(ceiling.isDouble()
        ? std::optional<float>(static_cast<float>(ceiling.toDouble())) : std::nullopt);
    mix.setEq(mixjson::eqFromJson(object.value(QStringLiteral("eq")).toArray()));
    mix.setRoom(mixjson::roomFromJson(object.value(QStringLiteral("room")).toObject()));
    for (const QJsonValue& value : object.value(QStringLiteral("tracks")).toArray()) {
        const QJsonObject entry = value.toObject();
        AudioTrackMix track;
        track.gain.edit(0, static_cast<float>(entry.value(QStringLiteral("gainDb")).toDouble()));
        if (entry.contains(QStringLiteral("gain"))) {
            track.gain = LevelAutomation::fromJson(entry.value(QStringLiteral("gain")).toObject(), track.gain);
        }
        track.pan = static_cast<float>(entry.value(QStringLiteral("pan")).toDouble());
        track.mute = entry.value(QStringLiteral("mute")).toBool();
        track.solo = entry.value(QStringLiteral("solo")).toBool();
        const QString mode = entry.value(QStringLiteral("mode")).toString();
        track.mode = mode == QStringLiteral("surround") ? AudioTrackMode::Surround
                     : mode == QStringLiteral("direct") ? AudioTrackMode::Direct
                                                        : AudioTrackMode::Stereo;
        track.levelByDistance = entry.value(QStringLiteral("levelByDistance")).toBool(true);
        track.strip = mixjson::stripFromJson(entry.value(QStringLiteral("strip")).toObject());
        track.speakers = mixjson::sendsFromJson(entry.value(QStringLiteral("speakers")).toArray());
        track.roomSendDb = static_cast<float>(
            entry.value(QStringLiteral("roomSendDb")).toDouble(static_cast<double>(AudioTrackMix::RoomSendOff)));
        track.roomByDistance = entry.value(QStringLiteral("roomByDistance")).toBool();
        track.spatial = SpatialTrack::fromJson(entry.value(QStringLiteral("spatial")).toObject());
        const QString kind = entry.value(QStringLiteral("multichannel")).toString();
        track.multichannel = kind == QStringLiteral("speakers")     ? MultichannelKind::Speakers
                             : kind == QStringLiteral("ambisonics") ? MultichannelKind::Ambisonics
                             : kind == QStringLiteral("object")     ? MultichannelKind::Object
                                                                    : MultichannelKind::Automatic;
        track.rotation = RotationTrack::fromJson(entry.value(QStringLiteral("rotation")).toObject());
        track.lfeSend = LevelAutomation::fromJson(entry.value(QStringLiteral("lfeSend")).toObject(), LevelAutomation());
        track.channelMutes = static_cast<std::uint16_t>(entry.value(QStringLiteral("channelMutes")).toInt());
        track.channelSolos = static_cast<std::uint16_t>(entry.value(QStringLiteral("channelSolos")).toInt());
        mix.setTrack(entry.value(QStringLiteral("track")).toInt(-1), track);
    }
    return mix;
}
