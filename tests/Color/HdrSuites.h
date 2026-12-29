#pragma once

// Parts of hdr_grade_keys_tests, each a file of its own.
namespace hdrtests {

void testGradeKeys(); // keys of the grading tools: numbers, picture, Color page
void testHdrViewer(); // SignalMapping, 10 bit swapchain, SDR fallback
void testVideoOutputs(); // packed pictures, sound, loopback, NDI
void testControlSurfaces(); // Mackie Control, Tangent Hub, the program at one

} // namespace hdrtests
