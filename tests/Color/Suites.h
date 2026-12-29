#pragma once

// Parts of broadcast_color_tests, each a file of its own.
namespace colortests {

void testGrading(); // stages, curves, windows, qualifier, tables, shot match
void testGradePanel(); // the Color page: stages, tools, viewer handles, picker
void testSignal();     // transfer curves, legalizer, HDR scopes: numbers, GPU = CPU, speed
void testCaptions();   // subtitle files, CEA-608 / 708, track, history, picture, panel
void testDelivery();   // ProRes / DNxHR profiles, colour tags, timecode and subtitle streams, the check before

} // namespace colortests
