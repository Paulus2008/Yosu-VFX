#pragma once

#include <QString>

#include <array>
#include <string>

// A layer of an exported EXR. A frame is rendered once per layer, and the
// pictures reach the encoder one after the other in the order of the layers.
struct ExportLayer {
    QString name; // empty = the picture itself, always the first
    // The names of its channels in the file, for red, green, blue and alpha
    // of the rendered picture; empty = not written.
    std::array<std::string, 4> channels{"R", "G", "B", "A"};
    // Distances, vectors, ids: no colour transform, no filter, no
    // multiplication with alpha, always 32 bit, never a lossy compression.
    bool data = false;
};
