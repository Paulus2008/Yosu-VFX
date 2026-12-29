#pragma once

#include "backend/Audio/Library/SoundStage.h"

// What plays in the bundled music: each lays one note on a stem, `at` seconds from its
// beginning, `note` in MIDI numbers, `pan` -1 .. 1. Used by the tracks only.
namespace Synthesis {

// Many bows: saws beside each other with a vibrato of their own.
void bows(Ring& ring, double at, double seconds, double note, double gain, double attack, double bright, double spread = 0.7);
// A short bow stroke.
void spiccato(Ring& ring, double at, double note, double gain, double pan, double length = 0.22);
// A wide, slow chord note of detuned saws behind a filter that breathes.
void pad(Ring& ring, double at, double seconds, double note, double gain, double low, double high);
void pluck(Ring& ring, double at, double note, double gain, double pan, double bright, double length);
// Wood: the bar and its tuned overtone, the mallet.
void marimba(Ring& ring, double at, double note, double gain, double pan);
// A felt piano: overtones a little sharp, the high ones gone first.
void piano(Ring& ring, double at, double note, double gain, double pan, double length = 3.2);
void bell(Ring& ring, double at, double note, double gain, double pan, double detune = 0.0);
void deep(Ring& ring, double at, double seconds, double note, double gain, double drive, double attack);
void kick(Ring& ring, double at, double gain, double hz = 46.0, double length = 0.45);
// A big drum of skin, with the room it stands in.
void taiko(Ring& ring, double at, double gain, double hz, double pan);
void snare(Ring& ring, double at, double gain, double pan = 0.0);
void hat(Ring& ring, double at, double gain, double pan, double length = 0.05);
void boomAt(Ring& ring, double at, double gain, double hz, double length);
void brassAt(Ring& ring, double at, double seconds, double note, double gain, double bright);
// Struck metal: partials that are no overtones.
void metal(Ring& ring, double at, double gain, double pan, double hz, double length);
void riser(Ring& ring, double at, double seconds, double gain);
// One player with a bow, close: he slides into the note.
void cello(Ring& ring, double at, double seconds, double note, double gain, double from);
// Singers on one vowel, men below middle C and women above.
void choir(Ring& ring, double at, double seconds, double note, double gain, Vowel vowel);
// An analogue lead: two saws, a filter that opens, vibrato once it stands.
void lead(Ring& ring, double at, double seconds, double note, double gain, double bright);
// The long bass of a drum machine; it may slide to another note.
void bass808(Ring& ring, double at, double seconds, double note, double to, double gain);
void clap(Ring& ring, double at, double gain, double pan = 0.0);
// Something small and dry: a click on a tone.
void tick(Ring& ring, double at, double hz, double gain, double pan);

} // namespace Synthesis
