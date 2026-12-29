#pragma once

#include "TimedText.h"

#include <QByteArray>

#include <optional>

// SubRip (.srt) and WebVTT (.vtt) as text: no files, no streams.
namespace CaptionText {

enum class Form { SubRip, WebVtt };

// Either form, by what it looks like; UTF-8, UTF-16 with a byte order mark, else
// Latin-1. Tags and cue settings are left out. Broken blocks are skipped; none: it is
// neither.
std::optional<TimedTexts> parse(const QByteArray& file);
QByteArray write(const TimedTexts& texts, Form form);

} // namespace CaptionText
