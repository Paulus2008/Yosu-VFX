#pragma once

#include <algorithm>
#include <cstdint>
#include <optional>
#include <vector>

// The speakers a track goes to directly, each with its level. Speakers are
// named by their place in the room (Speaker::maskBit), so the choice outlives
// a change of the project's layout. Sorted, usually one to four entries.
class SpeakerSends final {
public:
    static constexpr int MaskBits = 40;
    static constexpr float MinimumGainDb = -60.0F; // silent
    static constexpr float MaximumGainDb = 12.0F;

    struct Send {
        std::uint8_t maskBit = 0;
        float gainDb = 0.0F;
        bool operator==(const Send& other) const noexcept { return maskBit == other.maskBit && gainDb == other.gainDb; }
    };

    const std::vector<Send>& all() const noexcept { return sends_; }
    bool isEmpty() const noexcept { return sends_.empty(); }
    // None: the track does not go there.
    std::optional<float> gainDb(int maskBit) const noexcept {
        const auto at = std::find_if(sends_.begin(), sends_.end(), [maskBit](const Send& send) { return send.maskBit == maskBit; });
        return at == sends_.end() ? std::nullopt : std::optional<float>(at->gainDb);
    }
    void set(int maskBit, float gainDb) {
        const Send send{static_cast<std::uint8_t>(maskBit), std::clamp(gainDb, MinimumGainDb, MaximumGainDb)};
        const auto at = std::lower_bound(sends_.begin(), sends_.end(), send,
                                         [](const Send& a, const Send& b) { return a.maskBit < b.maskBit; });
        if (at != sends_.end() && at->maskBit == send.maskBit) {
            *at = send;
        } else {
            sends_.insert(at, send);
        }
    }
    void remove(int maskBit) {
        sends_.erase(std::remove_if(sends_.begin(), sends_.end(), [maskBit](const Send& send) { return send.maskBit == maskBit; }),
                     sends_.end());
    }
    void clear() noexcept { sends_.clear(); }

    bool operator==(const SpeakerSends& other) const noexcept { return sends_ == other.sends_; }

private:
    std::vector<Send> sends_;
};
