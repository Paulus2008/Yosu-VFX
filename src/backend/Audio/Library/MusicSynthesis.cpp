#include "MusicSynthesis.h"

#include "Music/Track.h"

#include <string>

using namespace Synthesis;

std::array<std::vector<float>, MusicParts> synthesiseTrack(std::size_t mixInCatalog) {
    const CatalogSound& sound = SoundCatalog[mixInCatalog];
    Track track(static_cast<double>(sound.seconds), sound.tempo);
    for (const std::vector<Score>* scores : {&loopScores(), &sceneScores()}) {
        for (const Score& score : *scores) {
            if ("music/" + std::string(score.stem) + "/" + score.stem + "_mix" == sound.file) {
                score.write(track);
            }
        }
    }
    const std::array<const Ring*, MusicParts> stems{nullptr, &track.drums, &track.bass, &track.synths, &track.strings};
    Ring mix(track.frames());
    for (std::size_t part = 1; part < stems.size(); ++part) {
        mix.add(*stems[part]);
    }
    const double gain = 0.89125 / mix.peak();
    std::array<std::vector<float>, MusicParts> result;
    for (std::size_t part = 0; part < stems.size(); ++part) {
        const Ring& ring = part == 0 ? mix : *stems[part];
        result[part].resize(2 * ring.frames());
        for (std::size_t i = 0; i < ring.frames(); ++i) {
            result[part][2 * i] = static_cast<float>(gain * static_cast<double>(ring.left[i]));
            result[part][2 * i + 1] = static_cast<float>(gain * static_cast<double>(ring.right[i]));
        }
    }
    return result;
}
