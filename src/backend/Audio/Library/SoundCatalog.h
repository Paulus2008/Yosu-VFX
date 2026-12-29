#pragma once

#include <QString>

#include <array>
#include <cstdint>

// The sounds and the music that come with the program (resources/audio/library), by group.
// Written by tools/sound_library from SoundSynthesis and MusicSynthesis: FLAC, stereo,
// 48 kHz.
enum class SoundGroup : std::uint8_t { SciFi, Destruction, Thriller, Documentary, Transition, Nature, Music };
inline constexpr int SoundGroups = 7;
constexpr bool isMusic(SoundGroup group) noexcept { return group == SoundGroup::Music; }
// Of a track: the whole mix, or one of the stems it is the sum of.
enum class MusicPart : std::uint8_t { Mix, Drums, Bass, Synths, Strings };
inline constexpr int MusicParts = 5;

struct CatalogSound {
    SoundGroup group;
    const char* name;
    const char* file; // below resources/audio/library, without the suffix
    int channels; // 1: the same on both sides
    float seconds;
    bool loops;        // its end goes over into its beginning
    int tempo;         // beats a minute; 0: none
    const char* about;  // what it is for (UTF-8)
    const char* german; // the same in German: only SoundSearch reads it, which finds sounds in both languages
    MusicPart part = MusicPart::Mix;
};

// The four stems of a track follow its mix.
inline constexpr std::size_t SoundCount = 239;
extern const std::array<CatalogSound, SoundCount> SoundCatalog;

const char* groupLabel(SoundGroup group) noexcept;
// The index of the entry with `file`; -1: none.
int soundIndex(const char* file) noexcept;
// Of the installed file; it need not exist.
QString soundPath(const CatalogSound& sound);
// The setup can leave the library out: then the program shows nothing of it.
bool soundLibraryInstalled();
// What lies under a scene for minutes is stored with 16 bits: the other eight would only
// hold noise 96 dB down, and take more room than all the rest.
constexpr int libraryBits(const CatalogSound& sound) noexcept { return sound.loops ? 16 : 24; }
// Where the library sound `path` names lies now: projects keep the place of the program
// that saved them, and before 1.1 the files were WAV. Empty if it is none.
QString installedSound(const QString& path);
