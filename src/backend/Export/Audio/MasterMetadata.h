#pragma once

#include "backend/Time/RationalTime.h"

#include <QByteArray>

// The dbmd chunk of a Dolby Atmos master in ADM BWF form, which importers
// look for next to chna and axml: who wrote the file, the frame rate of the
// picture, and how a renderer folds down (everything automatic here).
//
// Dolby does not publish its layout. This one follows the open readers
// (MediaInfoLib) and writers of it; `channels` counts bed and objects.
QByteArray masterMetadata(int channels, const FrameRate& frameRate);
