#pragma once

#include "backend/Audio/Spatial/SpeakerLayout.h"

#include <QByteArray>
#include <QString>

// Says in an MXF file which speaker every audio channel belongs to: the
// Multichannel Audio Labels of SMPTE ST 377-4 (a soundfield group and one
// label per channel under the sound descriptor), with the registered labels of
// ST 428-12, ST 2067-8 and ST 377-42. FFmpeg reads them but does not write
// them, so they are put into its finished file:
//
//   before the header   metadata entry MxfLabelReserveKey = mxfLabelReserve()
//                       keeps room in the header
//   after closing it    writeMxfChannelLabels() replaces that entry by the
//                       labels; the header keeps its size, nothing else moves
//
// 9.x has no registered group: it is a 7.x group plus labels for Lw and Rw.
constexpr const char* MxfLabelReserveKey = "comment_YosuLabels";
QByteArray mxfLabelReserve();
// False with `error` set when the file has no such header.
bool writeMxfChannelLabels(const QString& path, SpeakerLayout layout, QString* error);
