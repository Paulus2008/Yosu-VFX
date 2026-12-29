#pragma once

#include <QString>

#include <optional>

// The graphics mode in the video header (vmhd) of a QuickTime file: it says
// whether the alpha of the picture is straight or premultiplied. FFmpeg does
// not pass it on. None for other files and for modes without alpha.
enum class QuickTimeAlpha { Straight, Premultiplied };

std::optional<QuickTimeAlpha> readQuickTimeAlpha(const QString& path);
