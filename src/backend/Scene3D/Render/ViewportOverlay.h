#pragma once

#include <vector>

// Viewer helpers drawn into the 3D render (viewer only, never exported):
// a ground grid on the XZ plane through the origin and the three world
// axes (X red, Y green, Z blue). Line list, 6 floats per vertex
// (position xyz, colour rgb), in metres of the internal convention.
struct ViewportOverlaySettings {
    bool grid = true;
    bool axes = true;
    int gridHalfLines = 10;    // lines on each side of the origin
    float gridSpacing = 1.0F;  // metres between lines
};

std::vector<float> viewportOverlayLines(const ViewportOverlaySettings& settings);
