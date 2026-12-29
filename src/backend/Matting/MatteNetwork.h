#pragma once

#include <QString>

#include <array>
#include <optional>
#include <string>

// The inputs and outputs of a matting network and what each of them means,
// read from the text of its .param file (no ncnn, no weights).
//
// Supported layouts:
//   picture                     MODNet, PP-Matting and similar
//   picture with 4 channels     RGB + trimap in one tensor (ViTMatte)
//   picture, trimap             two tensors
//   picture(, small picture), r1..r4   recurrent (Robust Video Matting):
//                               puts out the alpha and the next r1..r4
// Roles come from the blob names (src, image, trimap, r1i, pha, r1o ...) or,
// for pnnx names (in0, out0 ...), from their number.
struct MatteNetwork {
    static constexpr std::size_t StateCount = 4;

    std::string picture;
    std::string smallPicture; // second picture input of RVM, empty = none
    std::string trimap;       // own trimap input, empty = none
    bool packedTrimap = false; // the trimap is the picture's 4th channel
    std::array<std::string, StateCount> states;     // inputs, empty = none
    std::array<std::string, StateCount> nextStates; // outputs
    std::array<int, StateCount> stateChannels{};
    std::string alpha; // output

    bool wantsTrimap() const noexcept { return packedTrimap || !trimap.empty(); }
    bool isTemporal() const noexcept { return !states[0].empty(); }

    static std::optional<MatteNetwork> read(const QString& paramFile, QString* error);
};
