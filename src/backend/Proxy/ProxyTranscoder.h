#pragma once

#include <QString>

#include <functional>

enum class ProxyCodec {
    ProRes422Proxy, // sources with alpha: ProRes 4444, which keeps it
    DnxhrLb         // no alpha
};

// Writes the proxy of one video file (ProxyFile): every frame at its exact
// source time, half resolution, same matrix and rotation. No RGB in between:
// decoder -> YUV scaler -> encoder. Blocks; meant for a worker thread.
class ProxyTranscoder final {
public:
    // Share of the file done, 0..1; false cancels.
    using Progress = std::function<bool(double)>;

    // False with an empty error: cancelled. The proxy appears under its name
    // only when it is complete.
    static bool run(const QString& original, ProxyCodec codec, const Progress& progress, QString* error);
};
