#pragma once

// Matting networks for tests, written as ncnn files: their answers are known
// and no weights have to be shipped. Every kind of input a real network has
// (picture, trimap, recurrent states) exists once.
#include <QByteArray>
#include <QFile>
#include <QString>

#include <cstdio>
#include <cstdlib>
#include <vector>

namespace fxtest {

inline void writeFile(const QString& path, const QByteArray& bytes) {
    QFile file(path);
    if (!(file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size())) {
        std::fprintf(stderr, "cannot write %s\n", qPrintable(path));
        std::exit(1);
    }
}

// `folder`/`name`.param and .bin. `convolutions`: weights then bias of each
// convolution in the order of the layers. Returns the .param path.
inline QString writeNetwork(const QString& folder, const QString& name, const QByteArray& layers,
                            const std::vector<std::vector<float>>& convolutions) {
    const QString base = folder + QLatin1Char('/') + name;
    QByteArray bytes;
    for (const std::vector<float>& weights : convolutions) {
        bytes.append(4, '\0'); // tag: plain 32 bit floats
        bytes.append(reinterpret_cast<const char*>(weights.data()),
                     static_cast<qsizetype>(weights.size() * sizeof(float)));
    }
    writeFile(base + QStringLiteral(".param"), "7767517\n" + layers);
    writeFile(base + QStringLiteral(".bin"), bytes);
    return base + QStringLiteral(".param");
}

// alpha = 1 + 4 (red - green), clamped.
inline QString writeMatteModel(const QString& folder) {
    return writeNetwork(folder, QStringLiteral("key"),
                        "3 3\n"
                        "Input            picture  0 1 picture 0=0 1=0 2=3\n"
                        "Convolution      key      1 1 picture raw 0=1 1=1 5=1 6=3\n"
                        "Clip             limit    1 1 raw alpha 0=0.0 1=1.0\n",
                        {{4.0F, -4.0F, 0.0F, 1.0F}});
}

// Two tensors: alpha = red * trimap.
inline QString writeTrimapModel(const QString& folder) {
    return writeNetwork(folder, QStringLiteral("trimap"),
                        "4 4\n"
                        "Input            image    0 1 image\n"
                        "Input            trimap   0 1 trimap\n"
                        "Convolution      red      1 1 image red 0=1 1=1 5=0 6=3\n"
                        "BinaryOp         join     2 1 red trimap pha 0=2\n",
                        {{1.0F, 0.0F, 0.0F}});
}

// One tensor with four channels (as ViTMatte): alpha = the trimap channel.
inline QString writePackedTrimapModel(const QString& folder) {
    return writeNetwork(folder, QStringLiteral("packed"),
                        "2 2\n"
                        "Input            in0      0 1 in0\n"
                        "Convolution      last     1 1 in0 out0 0=1 1=1 5=0 6=4\n",
                        {{0.0F, 0.0F, 0.0F, 1.0F}});
}

// Four recurrent states (as Robust Video Matting, pnnx names): every state
// grows by 0.125 per frame, alpha = the first one.
inline QString writeTemporalModel(const QString& folder) {
    return writeNetwork(folder, QStringLiteral("temporal"),
                        "14 17\n"
                        "Input            in0      0 1 in0\n"
                        "Input            in1      0 1 in1\n"
                        "Input            in2      0 1 in2\n"
                        "Input            in3      0 1 in3\n"
                        "Input            in4      0 1 in4\n"
                        "Convolution      none     1 1 in0 none 0=1 1=1 5=0 6=3\n"
                        "Convolution      r1       1 1 in1 r1 0=1 1=1 5=1 6=1\n"
                        "Split            both     1 2 r1 r1a r1b\n"
                        "Interp           up       1 1 r1a up 0=1 1=2.0 2=2.0\n"
                        "BinaryOp         alpha    2 1 up none out0 0=0\n"
                        "Clip             s1       1 1 r1b out1 0=0.0 1=100.0\n"
                        "Convolution      r2       1 1 in2 out2 0=2 1=1 5=1 6=4\n"
                        "Convolution      r3       1 1 in3 out3 0=1 1=1 5=1 6=1\n"
                        "Convolution      r4       1 1 in4 out4 0=1 1=1 5=1 6=1\n",
                        {{0.0F, 0.0F, 0.0F},
                         {1.0F, 0.125F},
                         {1.0F, 0.0F, 0.0F, 1.0F, 0.125F, 0.125F},
                         {1.0F, 0.125F},
                         {1.0F, 0.125F}});
}

} // namespace fxtest
