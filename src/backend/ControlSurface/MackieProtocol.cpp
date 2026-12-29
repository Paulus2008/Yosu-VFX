#include "MackieProtocol.h"

#include <algorithm>
#include <cmath>

namespace {

using Control = SurfaceControl;

constexpr int MasterChannel = SurfaceStrips;
constexpr std::uint8_t NoteOn = 0x90;
constexpr std::uint8_t NoteOff = 0x80;
constexpr std::uint8_t ControlChange = 0xB0;
constexpr std::uint8_t PitchBend = 0xE0;

// Notes of the buttons.
constexpr int Solo = 0x08;
constexpr int Mute = 0x10;
constexpr int PotPress = 0x20;
constexpr int AssignPan = 0x2A;
constexpr int AssignEq = 0x2C;
constexpr int Touch = 0x68; // nine, the last is the master
constexpr struct {
    std::uint8_t note;
    Control control;
} Buttons[] = {{0x2E, Control::BankLeft},   {0x2F, Control::BankRight},     {0x36, Control::MarkIn},      {0x37, Control::MarkOut},
               {0x38, Control::AddMarker},  {0x39, Control::GradeKey},      {0x3A, Control::ResetStage},  {0x51, Control::Undo},
               {0x5B, Control::PlayReverse}, {0x5C, Control::PlayForward},  {0x5D, Control::Stop},        {0x5E, Control::PlayPause},
               {0x5F, Control::Record},     {0x60, Control::PreviousStage}, {0x61, Control::NextStage},   {0x62, Control::PreviousEdit},
               {0x63, Control::NextEdit}};

constexpr Control GradePots[SurfaceStrips] = {Control::Lift,     Control::Gamma,    Control::Gain,  Control::Offset,
                                              Control::Exposure, Control::Contrast, Control::Pivot, Control::Saturation};

// Fader law: level at quarters of the way, straight between them.
constexpr float Law[] = {-60.0F, -30.0F, -10.0F, 0.0F, 10.0F};
constexpr float Quarter = 16383.0F / 4.0F;

// Seven letters of a strip.
void put(std::array<char, 112>& line, int row, int strip, const QString& words) {
    const QByteArray plain = words.left(6).toLatin1();
    for (qsizetype index = 0; index < plain.size(); ++index) {
        const char letter = plain[index];
        line[static_cast<std::size_t>(row * 56 + strip * 7 + index)] = letter >= 0x20 && letter < 0x7F ? letter : '?';
    }
}

} // namespace

int MackieProtocol::positionOf(float decibels) noexcept {
    if (!(decibels > Law[0])) {
        return 0;
    }
    for (int part = 0; part < 4; ++part) {
        if (decibels <= Law[part + 1]) {
            return static_cast<int>(std::lround((static_cast<float>(part) + (decibels - Law[part]) / (Law[part + 1] - Law[part])) * Quarter));
        }
    }
    return 16383;
}

float MackieProtocol::decibelsOf(int position) noexcept {
    const float at = static_cast<float>(std::clamp(position, 0, 16383)) / Quarter;
    const int part = std::min(3, static_cast<int>(at));
    return Law[part] + (at - static_cast<float>(part)) * (Law[part + 1] - Law[part]);
}

SurfaceControl MackieProtocol::pot(int index) const noexcept {
    return potsGrade_ ? GradePots[index] : stripControl(Control::Pan1, index);
}

std::optional<SurfaceEvent> MackieProtocol::receive(std::uint8_t status, std::uint8_t first, std::uint8_t second) {
    using Kind = SurfaceEvent::Kind;
    const int channel = status & 0x0F;
    switch (status & 0xF0) {
    case PitchBend: {
        if (channel > MasterChannel) {
            return std::nullopt;
        }
        const int position = (first & 0x7F) | (second & 0x7F) << 7;
        faders_[static_cast<std::size_t>(channel)] = position; // it stands there
        return SurfaceEvent{channel == MasterChannel ? Control::MasterFader : stripControl(Control::Fader1, channel), Kind::Set, decibelsOf(position)};
    }
    case ControlChange: {
        const auto ticks = static_cast<float>((second & 0x40) != 0 ? -(second & 0x3F) : second & 0x3F);
        if (first == 0x3C) {
            return SurfaceEvent{Control::Jog, Kind::Turn, ticks};
        }
        if (first >= 0x10 && first < 0x10 + SurfaceStrips) {
            const Control control = pot(first - 0x10);
            return SurfaceEvent{control, Kind::Turn, ticks * surfaceRange(control).step};
        }
        return std::nullopt;
    }
    case NoteOff:
        second = 0;
        [[fallthrough]];
    case NoteOn: {
        const bool down = second != 0;
        if (first >= Touch && first <= Touch + MasterChannel) {
            touched_[static_cast<std::size_t>(first - Touch)] = down;
            return std::nullopt;
        }
        if (!down) {
            return std::nullopt;
        }
        if (first >= Solo && first < Solo + SurfaceStrips) {
            return SurfaceEvent{stripControl(Control::Solo1, first - Solo), Kind::Press};
        }
        if (first >= Mute && first < Mute + SurfaceStrips) {
            return SurfaceEvent{stripControl(Control::Mute1, first - Mute), Kind::Press};
        }
        if (first >= PotPress && first < PotPress + SurfaceStrips) {
            return SurfaceEvent{pot(first - PotPress), Kind::Reset};
        }
        if (first == AssignPan || first == AssignEq) {
            potsGrade_ = first == AssignEq;
            return std::nullopt;
        }
        for (const auto& button : Buttons) {
            if (button.note == first) {
                return SurfaceEvent{button.control, Kind::Press};
            }
        }
        return std::nullopt;
    }
    default:
        return std::nullopt;
    }
}

void MackieProtocol::forget() {
    touched_.fill(false);
    faders_.fill(-1);
    rings_.fill(-1);
    lamps_.fill(-1);
    digits_.fill(-1);
    text_.fill('\0');
}

std::vector<MackieProtocol::Bytes> MackieProtocol::show(const SurfaceState& state) {
    std::vector<Bytes> messages;
    const auto fader = [&](int channel, float decibels) {
        const auto index = static_cast<std::size_t>(channel);
        // Not against the finger.
        const int position = std::isnan(decibels) ? 0 : positionOf(decibels);
        if (!touched_[index] && std::abs(position - faders_[index]) > (faders_[index] < 0 ? -1 : 8)) {
            faders_[index] = position;
            messages.push_back({static_cast<std::uint8_t>(PitchBend | channel), static_cast<std::uint8_t>(position & 0x7F), static_cast<std::uint8_t>(position >> 7)});
        }
    };
    const auto lamp = [&](int note, bool lit) {
        int& shown = lamps_[static_cast<std::size_t>(note)];
        if (shown != (lit ? 1 : 0)) {
            shown = lit ? 1 : 0;
            messages.push_back({NoteOn, static_cast<std::uint8_t>(note), static_cast<std::uint8_t>(lit ? 0x7F : 0)});
        }
    };
    std::array<char, 112> line;
    line.fill(' ');
    for (int strip = 0; strip < SurfaceStrips; ++strip) {
        fader(strip, state[stripControl(Control::Fader1, strip)]);
        lamp(Mute + strip, state[stripControl(Control::Mute1, strip)] == 1.0F);
        lamp(Solo + strip, state[stripControl(Control::Solo1, strip)] == 1.0F);
        const Control turned = pot(strip);
        const SurfaceRange& range = surfaceRange(turned);
        const float value = state[turned];
        // A ring of eleven lamps around the neutral value; dark without a value.
        int ring = 0;
        if (!std::isnan(value)) {
            const float side = value < range.neutral ? range.neutral - range.least : range.most - range.neutral;
            const float way = side > 0.0F ? std::clamp((value - range.neutral) / side, -1.0F, 1.0F) : 0.0F;
            ring = 0x10 | (6 + static_cast<int>(std::lround(way * 5.0F)));
        }
        if (rings_[static_cast<std::size_t>(strip)] != ring) {
            rings_[static_cast<std::size_t>(strip)] = ring;
            messages.push_back({ControlChange, static_cast<std::uint8_t>(0x30 + strip), static_cast<std::uint8_t>(ring)});
        }
        put(line, 0, strip, potsGrade_ ? QString::fromLatin1(range.name) : state.names[static_cast<std::size_t>(strip)]);
        if (!std::isnan(value)) {
            put(line, 1, strip, QString::number(static_cast<double>(value), 'f', 2));
        }
    }
    fader(MasterChannel, state[Control::MasterFader]);
    lamp(AssignPan, !potsGrade_);
    lamp(AssignEq, potsGrade_);
    lamp(0x5E, state[Control::PlayPause] == 1.0F);
    lamp(0x5F, state[Control::Record] == 1.0F);
    text(messages, line);

    // Ten digits from the right, a point belongs to the digit before it.
    int digit = 0;
    bool point = false;
    for (qsizetype index = state.timecode.size() - 1; index >= 0 && digit < 10; --index) {
        const int letter = state.timecode[index].toLatin1();
        if (letter < '0' || letter > '9') {
            point = true;
            continue;
        }
        const int code = letter | (point ? 0x40 : 0);
        point = false;
        if (digits_[static_cast<std::size_t>(digit)] != code) {
            digits_[static_cast<std::size_t>(digit)] = code;
            messages.push_back({ControlChange, static_cast<std::uint8_t>(0x40 + digit), static_cast<std::uint8_t>(code)});
        }
        ++digit;
    }
    return messages;
}

void MackieProtocol::text(std::vector<Bytes>& messages, const std::array<char, 112>& wanted) {
    // Whole strips that differ, neighbours in one message.
    for (std::size_t from = 0; from < wanted.size();) {
        std::size_t to = from;
        while (to < wanted.size() && !std::equal(wanted.begin() + static_cast<std::ptrdiff_t>(to), wanted.begin() + static_cast<std::ptrdiff_t>(to) + 7, text_.begin() + static_cast<std::ptrdiff_t>(to))) {
            to += 7;
        }
        if (to > from) {
            Bytes message{0xF0, 0x00, 0x00, 0x66, 0x14, 0x12, static_cast<std::uint8_t>(from)};
            message.insert(message.end(), wanted.begin() + static_cast<std::ptrdiff_t>(from), wanted.begin() + static_cast<std::ptrdiff_t>(to));
            message.push_back(0xF7);
            messages.push_back(std::move(message));
        }
        from = std::max(to, from + 7);
    }
    text_ = wanted;
}
