#pragma once

#include "backend/Time/RationalTime.h"

#include <QString>

#include <cstdint>

// Fields in the words of a Text node, filled for every frame:
//   {number}     the Counter of the node as a whole number
//   {number:2}   with so many decimals
//   {number:,}   its thousands apart by that character (one of , . ' or a space)
//   {timecode}   HH:MM:SS:FF of the frame
namespace TextFields {

QString filled(const QString& text, double number, std::int64_t frame, const FrameRate& rate);
// The same words are others in the next frame, without a key.
bool usesTime(const QString& text);

} // namespace TextFields
