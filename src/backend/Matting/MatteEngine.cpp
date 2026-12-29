#include "MatteEngine.h"

#include "MatteNetwork.h"
#include "backend/Files/ProgramFiles.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QFile>
#include <QFileInfo>

#include <ncnn/gpu.h>
#include <ncnn/net.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <list>
#include <mutex>
#include <optional>
#include <thread>

namespace {

QString tr(const char* text) { return QCoreApplication::translate("Matting", text); }

QString weightsOf(const QString& model) {
    const QFileInfo info(model);
    return info.path() + QLatin1Char('/') + info.completeBaseName() + QStringLiteral(".bin");
}

// ncnn keeps one Vulkan instance per process; it must be gone before exit.
class GpuInstance final {
public:
    GpuInstance() {
        const std::lock_guard lock(mutex());
        if (users()++ == 0) {
            ncnn::create_gpu_instance();
        }
        available_ = ncnn::get_gpu_count() > 0;
    }
    ~GpuInstance() {
        const std::lock_guard lock(mutex());
        if (--users() == 0) {
            ncnn::destroy_gpu_instance();
        }
    }
    GpuInstance(const GpuInstance&) = delete;
    GpuInstance& operator=(const GpuInstance&) = delete;
    bool available() const noexcept { return available_; }

private:
    static std::mutex& mutex() {
        static std::mutex value;
        return value;
    }
    static int& users() {
        static int value = 0;
        return value;
    }
    bool available_ = false;
};

// Network input: aspect kept, both sides multiples of 32 (the usual stride).
QSize inputSize(const QSize& picture, int longSide) {
    const double scale = static_cast<double>(longSide) / std::max(picture.width(), picture.height());
    const auto side = [scale](int length) {
        return std::max(32, static_cast<int>(std::lround(length * scale / 32.0)) * 32);
    };
    return {side(picture.width()), side(picture.height())};
}

// A grey picture as one channel: 0..1 times `scale` plus `offset`.
void copyGrey(const QImage& grey, const QSize& size, float scale, float offset, float* target) {
    const QImage scaled = grey.scaled(size, Qt::IgnoreAspectRatio, Qt::FastTransformation)
                              .convertToFormat(QImage::Format_Grayscale8);
    for (int y = 0; y < size.height(); ++y) {
        const uchar* row = scaled.constScanLine(y);
        for (int x = 0; x < size.width(); ++x) {
            *target++ = static_cast<float>(row[x]) / 255.0F * scale + offset;
        }
    }
}

ncnn::Mat pictureTensor(const QImage& picture, const QSize& size, MatteRequest::Range range) {
    const QImage rgb = picture.scaled(size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                           .convertToFormat(QImage::Format_RGB888);
    ncnn::Mat tensor = ncnn::Mat::from_pixels(rgb.constBits(), ncnn::Mat::PIXEL_RGB, size.width(), size.height(),
                                              static_cast<int>(rgb.bytesPerLine()));
    static constexpr float Mean[3][3] = {{0, 0, 0}, {127.5F, 127.5F, 127.5F}, {123.675F, 116.28F, 103.53F}};
    static constexpr float Scale[3][3] = {{1 / 255.0F, 1 / 255.0F, 1 / 255.0F},
                                          {1 / 127.5F, 1 / 127.5F, 1 / 127.5F},
                                          {1 / 58.395F, 1 / 57.12F, 1 / 57.375F}};
    const int index = std::clamp(static_cast<int>(range), 0, 2);
    tensor.substract_mean_normalize(Mean[index], Scale[index]);
    return tensor;
}

QImage matteOf(const ncnn::Mat& output) {
    // Two channels: background, foreground.
    const ncnn::Mat alpha = output.channel(output.c - 1);
    QImage matte(output.w, output.h, QImage::Format_Grayscale16);
    for (int y = 0; y < output.h; ++y) {
        const float* source = alpha.row(y);
        auto* target = reinterpret_cast<quint16*>(matte.scanLine(y));
        for (int x = 0; x < output.w; ++x) {
            const float value = std::isfinite(source[x]) ? std::clamp(source[x], 0.0F, 1.0F) : 0.0F;
            target[x] = static_cast<quint16>(std::lround(value * 65535.0F));
        }
    }
    return matte;
}

} // namespace

class MatteEngine::Impl {
public:
    explicit Impl(const LoadingHandler& loading) : loading_(loading) {}

    QImage run(const MatteRequest& request, const QImage& picture, const Inputs& inputs, QString* error) {
        if (picture.isNull()) {
            *error = tr("No picture for the matte.");
            return {};
        }
        if (!load(fileOf(request.model), error)) {
            return {};
        }
        const int longSide = std::clamp(request.size, 64, 2048);
        const QSize size = inputSize(picture.size(), longSide);
        // The bundled network wants -1..1, whatever the node says.
        const MatteRequest::Range range = request.model.isEmpty() ? MatteRequest::Range::Signed : request.range;
        ncnn::Mat input = pictureTensor(picture, size, range);
        ncnn::Mat trimap;
        if (layout_.wantsTrimap() && !addTrimap(inputs, size, range, &input, &trimap, error)) {
            return {};
        }
        Stream* stream = layout_.isTemporal() ? &streamOf(inputs, size) : nullptr;

        ncnn::Mat output;
        States next;
        {
            ncnn::Extractor extractor = net_->create_extractor();
            const auto feed = [&](const std::string& blob, const ncnn::Mat& tensor) {
                return blob.empty() || extractor.input(blob.c_str(), tensor) == 0;
            };
            bool ok = feed(layout_.picture, input) && feed(layout_.smallPicture, input) &&
                      feed(layout_.trimap, trimap);
            for (std::size_t i = 0; stream && i < next.size(); ++i) {
                ok = ok && feed(layout_.states[i], stream->states[i]);
            }
            ok = ok && extractor.extract(layout_.alpha.c_str(), output) == 0;
            for (std::size_t i = 0; stream && i < next.size(); ++i) {
                ok = ok && extractor.extract(layout_.nextStates[i].c_str(), next[i]) == 0;
            }
            if (!ok) {
                *error = tr("The matting network failed.");
                return {};
            }
        }
        if (output.empty() || output.w < 2 || output.h < 2 || output.c > 2 || output.elemsize != sizeof(float)) {
            *error = tr("The network puts out no alpha map (%1 x %2, %3 channels).")
                         .arg(output.w).arg(output.h).arg(output.c);
            return {};
        }
        if (stream) {
            stream->states = std::move(next);
            stream->frame = inputs.frame;
            stream->started = true;
        }
        // The rounding to multiples of 32 must not reach the picture.
        const QImage matte = matteOf(output);
        const QSize shown = picture.size().scaled(longSide, longSide, Qt::KeepAspectRatio);
        return matte.size() == shown ? matte
                                     : matte.scaled(shown, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                                           .convertToFormat(QImage::Format_Grayscale16);
    }

    QString device() const {
        if (!net_) {
            return {};
        }
        return gpu_.available() ? tr("ncnn on %1").arg(QString::fromUtf8(ncnn::get_gpu_info().device_name()))
                                : tr("ncnn on the CPU");
    }

private:
    using States = std::array<ncnn::Mat, MatteNetwork::StateCount>;
    // Reports the end on every way out.
    struct LoadingScope {
        explicit LoadingScope(const LoadingHandler& handler) : handler_(handler) { report(true); }
        ~LoadingScope() { report(false); }
        LoadingScope(const LoadingScope&) = delete;
        LoadingScope& operator=(const LoadingScope&) = delete;
        void report(bool loading) const {
            if (handler_) {
                handler_(loading);
            }
        }
        const LoadingHandler& handler_;
    };
    struct Stream {
        QString id;
        QSize size;
        std::int64_t frame = 0;
        bool started = false; // `states` are those after `frame`
        States states;
    };

    bool load(const QString& model, QString* error) {
        const qint64 revision = revisionOf(model);
        if (net_ && model == model_ && revision == revision_) {
            return true;
        }
        streams_.clear();
        net_.reset();
        if (*error = problemOf(model); !error->isEmpty()) {
            return false;
        }
        const std::optional<MatteNetwork> layout = MatteNetwork::read(model, error);
        if (!layout) {
            return false;
        }
        const LoadingScope scope(loading_);
        auto net = std::make_unique<ncnn::Net>();
        net->opt.use_vulkan_compute = gpu_.available();
        // Half the cores: the interface, the decoder and audio go on.
        net->opt.num_threads = std::max(1, static_cast<int>(std::thread::hardware_concurrency()) / 2);
        if (net->load_param(QFile::encodeName(model).constData()) != 0 ||
            net->load_model(QFile::encodeName(weightsOf(model)).constData()) != 0) {
            *error = tr("%1 is no readable ncnn model.").arg(QFileInfo(model).fileName());
            return false;
        }
        net_ = std::move(net);
        layout_ = *layout;
        model_ = model;
        revision_ = revision;
        return true;
    }

    // As the 4th channel of `input` (in its range) or as a tensor in 0..1.
    bool addTrimap(const Inputs& inputs, const QSize& size, MatteRequest::Range range, ncnn::Mat* input,
                   ncnn::Mat* trimap, QString* error) const {
        const QImage picture = inputs.trimap ? inputs.trimap(error) : QImage();
        if (picture.isNull()) {
            if (error->isEmpty()) {
                *error = tr("This network needs a trimap: wire Trimap, Core or Garbage of the node.");
            }
            return false;
        }
        if (!layout_.packedTrimap) {
            trimap->create(size.width(), size.height(), 1);
            copyGrey(picture, size, 1.0F, 0.0F, trimap->channel(0));
            return true;
        }
        ncnn::Mat packed(size.width(), size.height(), 4);
        for (int c = 0; c < 3; ++c) {
            const float* source = input->channel(c);
            float* target = packed.channel(c);
            std::copy_n(source, static_cast<std::size_t>(size.width()) * static_cast<std::size_t>(size.height()),
                        target);
        }
        const bool centred = range == MatteRequest::Range::Signed;
        copyGrey(picture, size, centred ? 2.0F : 1.0F, centred ? -1.0F : 0.0F, packed.channel(3));
        *input = packed;
        return true;
    }

    // The states `inputs` continues; zero after a jump and for a new stream.
    Stream& streamOf(const Inputs& inputs, const QSize& size) {
        auto found = std::find_if(streams_.begin(), streams_.end(),
                                  [&](const Stream& stream) { return stream.id == inputs.stream; });
        if (found == streams_.end()) {
            if (streams_.size() >= MaximumStreams) {
                streams_.pop_back();
            }
            found = streams_.emplace(streams_.begin());
            found->id = inputs.stream;
        } else {
            streams_.splice(streams_.begin(), streams_, found);
            const std::int64_t step = inputs.frame - found->frame;
            if (found->started && found->size == size && step > 0 && step <= inputs.largestStep) {
                return *found;
            }
        }
        found->size = size;
        found->started = false;
        for (std::size_t i = 0; i < found->states.size(); ++i) {
            const int divisor = 2 << i; // 1/2, 1/4, 1/8, 1/16 of the picture
            found->states[i] = ncnn::Mat(size.width() / divisor, size.height() / divisor, layout_.stateChannels[i]);
            found->states[i].fill(0.0F);
        }
        return *found;
    }

    const LoadingHandler& loading_; // of the engine
    GpuInstance gpu_; // outlives the network and the states
    std::unique_ptr<ncnn::Net> net_;
    MatteNetwork layout_;
    std::list<Stream> streams_; // most recently used first
    QString model_;
    qint64 revision_ = 0;
};

MatteEngine::MatteEngine(LoadingHandler loading) : loading_(std::move(loading)) {}
MatteEngine::~MatteEngine() = default;

QImage MatteEngine::run(const MatteRequest& request, const QImage& picture, const Inputs& inputs, QString* error) {
    if (!impl_) {
        // The files first: without a model no GPU instance is created.
        if (*error = problemOf(request.model); !error->isEmpty()) {
            return {};
        }
        impl_ = std::make_unique<Impl>(loading_);
    }
    return impl_->run(request, picture, inputs, error);
}

QString MatteEngine::device() const { return impl_ ? impl_->device() : QString(); }

QString MatteEngine::fileOf(const QString& model) {
    return model.trimmed().isEmpty()
               ? ProgramFiles::resource(QStringLiteral("models/modnet.param"))
               : model;
}

qint64 MatteEngine::revisionOf(const QString& model) {
    const auto stamp = [](const QString& path) {
        const QFileInfo info(path);
        return info.exists() ? info.lastModified().toMSecsSinceEpoch() : 0;
    };
    const QString file = fileOf(model);
    return stamp(file) + stamp(weightsOf(file));
}

QString MatteEngine::problemOf(const QString& model) {
    const QString file = fileOf(model);
    if (!QFileInfo::exists(file)) {
        return tr("The matting model %1 does not exist.").arg(file);
    }
    if (!QFileInfo::exists(weightsOf(file))) {
        return tr("The weights %1 are missing.").arg(weightsOf(file));
    }
    return {};
}
