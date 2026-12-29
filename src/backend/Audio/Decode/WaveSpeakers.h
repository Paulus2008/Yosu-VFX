#pragma once

#include <QString>

struct AVChannelLayout;

// A WAV file whose header names no speakers may do so in a chna chunk (ITU-R
// BS.2088), which FFmpeg does not read: the 9.0 and 9.1 files of this program,
// others that use the common definitions of BS.2094, and the beds of Dolby
// Atmos masters, whose axml chunk is read for it. Puts them into
// `layout`, whose channel count must be that of the file; leaves it as it is
// when there is no such chunk or a channel in it is not a speaker.
void applyWaveSpeakers(const QString& path, AVChannelLayout* layout);
