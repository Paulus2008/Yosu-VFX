#include "RoomResponse.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <random>

namespace {

struct Character {
    float decay;
    float damping;
    float reflectionMs; // mean time between the first reflections
    int reflections;
    float reflectionLevel; // of the first one, against the tail
    float tailMs;          // until the tail has built up
    float topHz;           // of the tail to begin with
};

const Character& characterOf(RoomKind kind) noexcept {
    static constexpr Character Characters[] = {
        {0.45F, 0.50F, 3.0F, 10, 6.0F, 8.0F, 12000.0F},     // Off: as Small Room
        {0.45F, 0.50F, 3.0F, 10, 6.0F, 8.0F, 12000.0F},     // Small Room
        {1.90F, 0.45F, 11.0F, 14, 5.0F, 45.0F, 10000.0F},   // Scoring Stage / Hall
        {3.20F, 0.25F, 7.0F, 24, 9.0F, 25.0F, 7000.0F},     // Concrete Tunnel
        {2.60F, 0.75F, 190.0F, 9, 26.0F, 420.0F, 5000.0F}}; // Open Canyon: single echoes
    return Characters[static_cast<std::size_t>(kind)];
}

// Uniform in -1 .. 1 on every platform (std distributions differ).
float uniform(std::mt19937& random) {
    return static_cast<float>(static_cast<double>(random()) / 2147483648.0 - 1.0);
}

} // namespace

RoomSettings RoomSettings::of(RoomKind kind) noexcept {
    RoomSettings settings;
    settings.kind = kind;
    settings.decaySeconds = characterOf(kind).decay;
    settings.damping = characterOf(kind).damping;
    return settings;
}

RoomSettings RoomSettings::clamped() const noexcept {
    return {kind, std::clamp(preDelayMs, 0.0F, MaximumPreDelayMs), std::clamp(decaySeconds, 0.2F, MaximumDecay),
            std::clamp(damping, 0.0F, 1.0F), std::clamp(levelDb, -60.0F, 12.0F)};
}

RoomResponse makeRoomResponse(const RoomSettings& settings, SpeakerLayout layout, int sampleRate) {
    const Character& room = characterOf(settings.kind);
    const SpeakerLayoutInfo& info = speakerLayoutInfo(layout);
    RoomResponse response;
    response.layout = layout;
    response.sampleRate = sampleRate;
    const auto framesOf = [sampleRate](double ms) { return static_cast<int>(ms * sampleRate / 1000.0); };
    const int preDelay = framesOf(settings.preDelayMs);
    const int body = framesOf(settings.decaySeconds * 1000.0);
    response.frames = preDelay + body;
    for (int channel = 0; channel < info.channels; ++channel) {
        if (!info.speakers[static_cast<std::size_t>(channel)].lowFrequency) {
            response.speakers.push_back(channel);
        }
    }
    response.samples.assign(response.speakers.size() * static_cast<std::size_t>(response.frames), 0.0F);
    const double fall = std::log(1000.0) / std::max(1, body); // 60 dB over the body
    double energy = 0.0;
    for (std::size_t index = 0; index < response.speakers.size(); ++index) {
        const Speaker& speaker = info.speakers[static_cast<std::size_t>(response.speakers[index])];
        // By speaker, not by place: a 5.1 room is that of 7.1.2 without its extras.
        std::mt19937 random(7919U * (static_cast<unsigned>(settings.kind) + 1U) + speaker.maskBit);
        float* const run = response.samples.data() + index * static_cast<std::size_t>(response.frames) + preDelay;
        // Tail: the cutoff of the low-pass falls with the time.
        const int build = framesOf(room.tailMs);
        double low = 0.0;
        double share = 1.0;
        for (int frame = 0; frame < body; ++frame) {
            if (frame % 32 == 0) {
                const double age = static_cast<double>(frame) / body;
                const double hz = std::max(300.0, room.topHz * std::exp(-4.0 * settings.damping * age));
                share = 1.0 - std::exp(-2.0 * 3.14159265358979 * std::min(hz, 0.45 * sampleRate) / sampleRate);
            }
            low += share * (uniform(random) - low);
            const double rise = frame < build ? static_cast<double>(frame) / build : 1.0;
            run[frame] = static_cast<float>(low * rise * std::exp(-fall * frame));
        }
        // Reflections: the more of them, the later and the denser; smeared by
        // the walls they have met.
        double at = room.reflectionMs * (0.6 + 0.4 * std::abs(uniform(random)));
        for (int each = 0; each < room.reflections; ++each) {
            const int first = framesOf(at);
            const int width = std::max(1, framesOf(0.05 + 0.02 * at));
            const double level = (each % 2 == 0 ? 1.0 : -1.0) * room.reflectionLevel / std::sqrt(width) / (1.0 + 0.35 * each);
            for (int frame = 0; frame < width && first + frame < body; ++frame) {
                const double bump = width == 1 ? 1.0 : std::abs(uniform(random));
                run[first + frame] += static_cast<float>(level * bump * std::exp(-fall * (first + frame)));
            }
            at += room.reflectionMs * (0.5 + 0.5 * std::abs(uniform(random)));
        }
        const int fade = std::min(body, 256);
        for (int frame = 0; frame < fade; ++frame) {
            run[body - 1 - frame] *= static_cast<float>(frame) / static_cast<float>(fade);
        }
        for (int frame = 0; frame < body; ++frame) {
            energy += static_cast<double>(run[frame]) * run[frame];
        }
    }
    const float level = static_cast<float>(std::pow(10.0, settings.levelDb / 20.0) / std::sqrt(std::max(energy, 1e-12)));
    for (float& sample : response.samples) {
        sample *= level;
    }
    return response;
}
