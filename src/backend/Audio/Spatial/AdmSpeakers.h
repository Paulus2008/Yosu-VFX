#pragma once

#include <string_view>

// Speakers in the common definitions of the Audio Definition Model (ITU-R
// BS.2094): the number NNNN of AC_0001NNNN / AT_0001NNNN_01. A chna chunk
// names channels by it, the wide speakers too, for which the mask of a WAV
// header has no bit.

// Number of the speaker at `maskBit` (Speaker::maskBit), 0: none.
int admSpeakerNumber(int maskBit) noexcept;
// The mask bit of a number, -1: not a speaker this program knows.
int maskBitOfAdmSpeaker(int number) noexcept;

// A speaker of the Dolby Atmos Master ADM Profile, whose beds have channel
// formats of their own and place speakers on the walls of a room.
struct AtmosBedSpeaker {
    const char* label;     // Speaker::label
    int maskBit;           // Speaker::maskBit
    const char* name;      // audioChannelFormatName
    const char* roomLabel; // speakerLabel
    double x;
    double y;
    double z;
};
constexpr int AtmosBedSpeakers = 12;
// In the channel order of the profile; `index` below AtmosBedSpeakers.
const AtmosBedSpeaker& atmosBedSpeaker(int index) noexcept;
// Null: no such speaker.
const AtmosBedSpeaker* atmosBedSpeaker(std::string_view roomLabel) noexcept;
