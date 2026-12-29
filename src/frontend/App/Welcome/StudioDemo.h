#pragma once

#include "App/Project/ProjectSnapshot.h"
#include "backend/Audio/Library/SoundCatalog.h"

// The show the program opens with and Help > Play Studio Demo: an ordinary project out of
// the effects and the sound library, made anew each time. Everything in it can be changed.
// Without the library it is silent.
namespace StudioDemo {

ProjectSnapshot project(const QSize& resolution = QSize(1920, 1080), bool withSounds = soundLibraryInstalled());

} // namespace StudioDemo
