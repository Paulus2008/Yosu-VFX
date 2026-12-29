#pragma once

#include "backend/Effects/Stack/MatteRequest.h"

#include <QImage>
#include <QString>

#include <cstdint>
#include <functional>
#include <memory>

// Runs a matting network with ncnn (Vulkan, else CPU). Not thread-safe; its
// owner calls it from one thread. The only file that knows ncnn is the .cpp;
// which networks fit, MatteNetwork.h tells.
class MatteEngine final {
public:
    // The tensors besides the picture.
    struct Inputs {
        // Called only by a network with a trimap input: Grayscale8 at any
        // size (255 foreground, 0 background, 128 unknown), null with *error.
        std::function<QImage(QString* error)> trimap;
        // The recurrent states belong to `stream` (one footage in one node
        // setting). They are handed on while frame follows frame and start
        // again at zero after a jump.
        QString stream;
        std::int64_t frame = 0;    // the source's own frame
        std::int64_t largestStep = 1; // frames ahead that still count as the next one
    };
    static constexpr std::size_t MaximumStreams = 4; // recurrent states kept

    // Told when a network is being loaded (true) and when that is over
    // (false), on the thread of run(). The first load on a computer takes
    // seconds: the driver compiles the shaders.
    using LoadingHandler = std::function<void(bool loading)>;

    explicit MatteEngine(LoadingHandler loading = {});
    ~MatteEngine();
    MatteEngine(const MatteEngine&) = delete;
    MatteEngine& operator=(const MatteEngine&) = delete;

    // The matte of `picture` (Grayscale16, long side = request.size, the
    // picture's aspect), null with *error set. Loads the model on first use
    // and when it changed.
    QImage run(const MatteRequest& request, const QImage& picture, const Inputs& inputs, QString* error);

    // "ncnn on <GPU>" or "ncnn on the CPU", empty before the first run.
    QString device() const;

    // The file behind MatteRequest::model: the bundled model if it is empty.
    static QString fileOf(const QString& model);
    // Why the model cannot be used (a file is missing), else empty. Only
    // looks at the files.
    static QString problemOf(const QString& model);
    // Changes when the model or its weights change on disk (0: no files).
    static qint64 revisionOf(const QString& model);

private:
    class Impl;
    const LoadingHandler loading_;
    std::unique_ptr<Impl> impl_; // refers to loading_
};
