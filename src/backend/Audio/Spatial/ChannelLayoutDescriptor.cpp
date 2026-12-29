#include "ChannelLayoutDescriptor.h"

namespace {

// ACN 0 .. 15.
constexpr std::array<const char*, MaxAmbisonicChannels> Components{"W", "Y", "Z", "X", "V", "T", "R", "S",
                                                                   "U", "Q", "O", "M", "K", "L", "N", "P"};
constexpr int BackLeft = 4;
constexpr int SideLeft = 9;

// By speaker position (AV_CHAN_* bit). The rear pair of a layout without a
// side pair is its surround pair.
const char* speakerLabel(int bit, bool sides) noexcept {
    switch (bit) {
    case 0: return "L";
    case 1: return "R";
    case 2: return "C";
    case 3: return "LFE";
    case 4: return sides ? "Lrs" : "Ls";
    case 5: return sides ? "Rrs" : "Rs";
    case 6: return "Lc";
    case 7: return "Rc";
    case 8: return "Cs";
    case 9: return "Ls";
    case 10: return "Rs";
    case 11: return "Ts";
    case 12: return "Ltf";
    case 13: return "Ctf";
    case 14: return "Rtf";
    case 15: return "Ltr";
    case 16: return "Ctr";
    case 17: return "Rtr";
    case 31: return "Lw";
    case 32: return "Rw";
    case 33: return "Lsd";
    case 34: return "Rsd";
    case 35: return "LFE2";
    case 36: return "Ltm";
    case 37: return "Rtm";
    default: return "?";
    }
}

} // namespace

ChannelLayoutDescriptor ChannelLayoutDescriptor::of(const SourceChannels& source, MultichannelKind kind) noexcept {
    ChannelLayoutDescriptor result;
    if (!source.isMultichannel()) {
        result.count = source.mono ? 1 : 2;
        result.labels[0] = source.mono ? "M" : "L";
        result.labels[1] = source.mono ? nullptr : "R";
        return result;
    }
    result.count = source.count;
    result.ambisonicOrder = source.orderAs(kind);
    const auto count = static_cast<std::size_t>(source.count);
    if (result.ambisonicOrder > 0) {
        for (std::size_t channel = 0; channel < count; ++channel) {
            result.labels[channel] = Components[channel];
        }
        return result;
    }
    std::uint64_t mask = 0;
    for (std::size_t channel = 0; channel < count; ++channel) {
        mask |= std::uint64_t{1} << source.maskBits[channel];
    }
    const bool sides = (mask >> SideLeft & 1U) != 0 && (mask >> BackLeft & 1U) != 0;
    for (std::size_t channel = 0; channel < count; ++channel) {
        const int bit = source.maskBits[channel];
        result.labels[channel] = speakerLabel(bit, sides);
        if (bit == 3 || bit == 35) {
            result.lowFrequency = static_cast<std::uint16_t>(result.lowFrequency | 1U << channel);
        }
    }
    return result;
}

QString ChannelLayoutDescriptor::name() const {
    if (count <= 2) {
        return count == 1 ? QStringLiteral("Mono") : count == 2 ? QStringLiteral("Stereo") : QString();
    }
    if (ambisonicOrder > 0) {
        return QStringLiteral("Ambisonics %1").arg(ambisonicOrder);
    }
    int heights = 0;
    int low = 0;
    for (int channel = 0; channel < count; ++channel) {
        const QLatin1String text(label(channel));
        low += (lowFrequency >> channel & 1U) != 0 ? 1 : 0;
        heights += text.contains(QLatin1Char('t')) || text == QLatin1String("Ts") ? 1 : 0;
    }
    const QString base = QStringLiteral("%1.%2").arg(count - low - heights).arg(low);
    return heights > 0 ? QStringLiteral("%1.%2").arg(base).arg(heights) : base;
}
