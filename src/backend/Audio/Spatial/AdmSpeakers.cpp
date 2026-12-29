#include "AdmSpeakers.h"

namespace {

struct Pair {
    int number;
    int maskBit;
};

// The first entry of a mask bit is the one that is written.
constexpr Pair Speakers[] = {
    {0x01, 0},  {0x02, 1},  {0x03, 2},  {0x04, 3},  // L R C LFE
    {0x1C, 4},  {0x1D, 5},                          // rear at 135 degrees
    {0x05, 4},  {0x06, 5},                          // surrounds at 110 degrees
    {0x07, 6},  {0x08, 7},  {0x09, 8},              // left and right of centre, rear centre
    {0x0A, 9},  {0x0B, 10},                         // side
    {0x0C, 11}, {0x0D, 12}, {0x0E, 13}, {0x0F, 14}, // top: centre, front
    {0x1E, 15}, {0x11, 16}, {0x1F, 17},             // top rear
    {0x10, 15}, {0x12, 17},
    {0x18, 31}, {0x19, 32},                         // wide
    {0x13, 36}, {0x14, 37},                         // top side
};

constexpr AtmosBedSpeaker Atmos[AtmosBedSpeakers] = {
    {"L", 0, "RoomCentricLeft", "RC_L", -1, 1, 0},
    {"R", 1, "RoomCentricRight", "RC_R", 1, 1, 0},
    {"C", 2, "RoomCentricCenter", "RC_C", 0, 1, 0},
    {"LFE", 3, "RoomCentricLFE", "RC_LFE", -1, 1, -1},
    {"Ls", 4, "RoomCentricLeftSurround", "RC_Ls", -1, -0.36397, 0},
    {"Rs", 5, "RoomCentricRightSurround", "RC_Rs", 1, -0.36397, 0},
    {"Lss", 9, "RoomCentricLeftSideSurround", "RC_Lss", -1, 0, 0},
    {"Rss", 10, "RoomCentricRightSideSurround", "RC_Rss", 1, 0, 0},
    {"Lb", 4, "RoomCentricLeftRearSurround", "RC_Lrs", -1, -1, 0},
    {"Rb", 5, "RoomCentricRightRearSurround", "RC_Rrs", 1, -1, 0},
    {"Ltf", 12, "RoomCentricLeftTopSurround", "RC_Lts", -1, 0, 1},
    {"Rtf", 14, "RoomCentricRightTopSurround", "RC_Rts", 1, 0, 1}};

} // namespace

const AtmosBedSpeaker& atmosBedSpeaker(int index) noexcept {
    return Atmos[index];
}

const AtmosBedSpeaker* atmosBedSpeaker(std::string_view roomLabel) noexcept {
    for (const AtmosBedSpeaker& each : Atmos) {
        if (roomLabel == each.roomLabel) {
            return &each;
        }
    }
    return nullptr;
}

int admSpeakerNumber(int maskBit) noexcept {
    for (const Pair& each : Speakers) {
        if (each.maskBit == maskBit) {
            return each.number;
        }
    }
    return 0;
}

int maskBitOfAdmSpeaker(int number) noexcept {
    for (const Pair& each : Speakers) {
        if (each.number == number) {
            return each.maskBit;
        }
    }
    return -1;
}
