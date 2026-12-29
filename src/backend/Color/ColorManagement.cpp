#include "ColorManagement.h"

#include "backend/Scene3D/Model/Hash64.h"

#include <QLoggingCategory>
#include <QMutex>
#include <QMutexLocker>
#include <QRegularExpression>

#include <algorithm>
#include <cstdint>
#include <cstring>

#ifdef FX_WITH_OCIO
#include <OpenColorIO/OpenColorIO.h>
namespace OCIO = OCIO_NAMESPACE;
#endif

namespace {

Q_LOGGING_CATEGORY(lcColor, "fx.color")

QString firstExisting(const QStringList& candidates, const QStringList& available) {
    for (const QString& candidate : candidates) {
        if (available.contains(candidate)) {
            return candidate;
        }
    }
    return {};
}

} // namespace

class ColorManagement::Impl final {
public:
    Impl() {
#ifdef FX_WITH_OCIO
        if (!qEnvironmentVariableIsEmpty("OCIO")) {
            try {
                OCIO::ConstConfigRcPtr environmentConfig = OCIO::Config::CreateFromEnv();
                if (environmentConfig && environmentConfig->getNumColorSpaces() > 1) {
                    config = environmentConfig;
                    description = QStringLiteral("$OCIO: %1")
                        .arg(qEnvironmentVariable("OCIO"));
                }
            } catch (const OCIO::Exception& exception) {
                error = QString::fromUtf8(exception.what());
                qCWarning(lcColor) << "Could not load $OCIO config:" << error;
            }
        }
        if (!config) {
            try {
                config = OCIO::Config::CreateFromBuiltinConfig("studio-config-latest");
                description = QStringLiteral("OCIO built-in: studio-config-latest");
            } catch (const OCIO::Exception& exception) {
                error = QString::fromUtf8(exception.what());
                qCWarning(lcColor) << "Could not load the built-in OCIO config:" << error;
            }
        }
        if (config) {
            for (int index = 0; index < config->getNumColorSpaces(); ++index) {
                colorSpaces.append(QString::fromUtf8(
                    config->getColorSpaceNameByIndex(index)));
            }
            for (int index = 0; index < config->getNumDisplays(); ++index) {
                displays.append(QString::fromUtf8(config->getDisplay(index)));
            }
            qCInfo(lcColor).noquote() << "OpenColorIO" << OCIO::GetVersion() << "-"
                                      << description << "-" << colorSpaces.size()
                                      << "color spaces," << displays.size() << "displays";
        }
#endif
        if (colorSpaces.isEmpty()) {
            colorSpaces = {QStringLiteral("sRGB - Texture"),
                           QStringLiteral("Rec.1886 Rec.709 - Display"),
                           QStringLiteral("Linear Rec.709 (sRGB)"),
                           QStringLiteral("ACEScg"),
                           QStringLiteral("ACES2065-1")};
            displays = {QStringLiteral("sRGB - Display")};
            if (description.isEmpty()) {
                description = QStringLiteral("OpenColorIO not available (identity transforms)");
            }
        }
    }

    QString roleColorSpace(const char* role) const {
#ifdef FX_WITH_OCIO
        if (config && config->hasRole(role)) {
            if (OCIO::ConstColorSpaceRcPtr space = config->getColorSpace(role)) {
                return QString::fromUtf8(space->getName());
            }
        }
#else
        Q_UNUSED(role);
#endif
        return {};
    }

#ifdef FX_WITH_OCIO
    OCIO::ConstConfigRcPtr config;
    QHash<QString, OCIO::ConstCPUProcessorRcPtr> processors;
#endif
    mutable QMutex mutex;
    QHash<std::pair<QString, QString>, Working> working; // by the input and working space asked for
    QString description;
    QString error;
    QStringList colorSpaces;
    QStringList displays;
};

ColorManagement& ColorManagement::instance() {
    static ColorManagement management;
    return management;
}

ColorManagement::ColorManagement() : impl_(std::make_unique<Impl>()) {}

ColorManagement::~ColorManagement() = default;

bool ColorManagement::isOcioAvailable() const noexcept {
#ifdef FX_WITH_OCIO
    return static_cast<bool>(impl_->config);
#else
    return false;
#endif
}

QString ColorManagement::ocioVersion() const {
#ifdef FX_WITH_OCIO
    return QString::fromLatin1(OCIO::GetVersion());
#else
    return {};
#endif
}

QString ColorManagement::configDescription() const {
    return impl_->description;
}

QString ColorManagement::lastError() const {
    QMutexLocker locker(&impl_->mutex);
    return impl_->error;
}

QStringList ColorManagement::colorSpaces() const {
    return impl_->colorSpaces;
}

QStringList ColorManagement::displays() const {
    return impl_->displays;
}

QStringList ColorManagement::views(const QString& display) const {
    QStringList result;
#ifdef FX_WITH_OCIO
    if (impl_->config) {
        const QByteArray name = display.toUtf8();
        for (int index = 0; index < impl_->config->getNumViews(name.constData()); ++index) {
            result.append(QString::fromUtf8(
                impl_->config->getView(name.constData(), index)));
        }
    }
#else
    Q_UNUSED(display);
#endif
    if (result.isEmpty()) {
        result.append(QStringLiteral("Un-tone-mapped"));
    }
    return result;
}

QString ColorManagement::defaultInputColorSpace() const {
    const QString preferred = firstExisting(
        {QStringLiteral("sRGB - Texture"), QStringLiteral("sRGB Encoded Rec.709 (sRGB)"),
         QStringLiteral("sRGB")},
        impl_->colorSpaces);
    if (!preferred.isEmpty()) {
        return preferred;
    }
#ifdef FX_WITH_OCIO
    const QString role = impl_->roleColorSpace(OCIO::ROLE_DEFAULT);
    if (!role.isEmpty()) {
        return role;
    }
#endif
    return impl_->colorSpaces.value(0);
}

QString ColorManagement::defaultWorkingColorSpace() const {
#ifdef FX_WITH_OCIO
    const QString role = impl_->roleColorSpace(OCIO::ROLE_SCENE_LINEAR);
    if (!role.isEmpty()) {
        return role;
    }
#endif
    const QString preferred = firstExisting({QStringLiteral("ACEScg")}, impl_->colorSpaces);
    return preferred.isEmpty() ? impl_->colorSpaces.value(0) : preferred;
}

QString ColorManagement::defaultDisplay() const {
#ifdef FX_WITH_OCIO
    if (impl_->config) {
        const QString display = QString::fromUtf8(impl_->config->getDefaultDisplay());
        if (impl_->displays.contains(display)) {
            return display;
        }
    }
#endif
    return impl_->displays.value(0);
}

QString ColorManagement::defaultView(const QString& display) const {
    const QStringList available = views(display);
    // "Un-tone-mapped" leaves sRGB media unchanged on an sRGB display, so a new
    // project looks exactly like the source until a view is chosen.
    const QString preferred = firstExisting({QStringLiteral("Un-tone-mapped")}, available);
    if (!preferred.isEmpty()) {
        return preferred;
    }
#ifdef FX_WITH_OCIO
    if (impl_->config) {
        const QString view = QString::fromUtf8(
            impl_->config->getDefaultView(display.toUtf8().constData()));
        if (available.contains(view)) {
            return view;
        }
    }
#endif
    return available.value(0);
}

ColorTransformRequest ColorManagement::resolved(const ColorTransformRequest& request) const {
    ColorTransformRequest result = request;
    if (!impl_->colorSpaces.contains(result.inputColorSpace)) {
        result.inputColorSpace = defaultInputColorSpace();
    }
    if (!impl_->colorSpaces.contains(result.workingColorSpace)) {
        result.workingColorSpace = defaultWorkingColorSpace();
    }
    if (!impl_->displays.contains(result.display)) {
        result.display = defaultDisplay();
    }
    if (!views(result.display).contains(result.view)) {
        result.view = defaultView(result.display);
    }
    if (!result.outputColorSpace.isEmpty() &&
        !impl_->colorSpaces.contains(result.outputColorSpace)) {
        result.outputColorSpace.clear(); // unknown target: use display/view
    }
    return result;
}

namespace {

SignalLimiter limiterOf(const ColorManagement& color, const ColorTransformRequest& request) {
    return request.limit == SignalLimit::Off ? SignalLimiter() : SignalLimiter::of(request.limit, color.outputSignal(request));
}

} // namespace

#ifdef FX_WITH_OCIO
namespace {

QString processorKey(const ColorTransformRequest& request, int stage, bool floatPrecision) {
    const QChar separator(0x1f);
    return request.inputColorSpace + separator + request.workingColorSpace + separator +
           request.display + separator + request.view + separator +
           request.outputColorSpace + separator + QString::number(stage) +
           (floatPrecision ? QStringLiteral("|f32") : QStringLiteral("|u8"));
}

} // namespace
#endif

#ifdef FX_WITH_OCIO
namespace {

// The transforms of one pipeline stage (see ColorManagement::Stage):
// 0 complete, 1 input -> working, 2 working -> output.
OCIO::GroupTransformRcPtr stageTransform(const ColorTransformRequest& request, int stage) {
    const QByteArray input = request.inputColorSpace.toUtf8();
    const QByteArray working = request.workingColorSpace.toUtf8();
    auto group = OCIO::GroupTransform::Create();
    if (stage != 2) {
        auto toWorking = OCIO::ColorSpaceTransform::Create();
        toWorking->setSrc(input.constData());
        toWorking->setDst(working.constData());
        group->appendTransform(toWorking);
    }
    if (stage != 1) {
        if (request.outputColorSpace.isEmpty()) {
            auto toDisplay = OCIO::DisplayViewTransform::Create();
            toDisplay->setSrc(working.constData());
            toDisplay->setDisplay(request.display.toUtf8().constData());
            toDisplay->setView(request.view.toUtf8().constData());
            group->appendTransform(toDisplay);
        } else {
            auto toTarget = OCIO::ColorSpaceTransform::Create();
            toTarget->setSrc(working.constData());
            toTarget->setDst(request.outputColorSpace.toUtf8().constData());
            group->appendTransform(toTarget);
        }
    }
    return group;
}

template <typename T>
void writeUniform(std::vector<std::uint8_t>& buffer, std::size_t offset, T value) {
    if (offset + sizeof(T) <= buffer.size()) {
        std::memcpy(buffer.data() + offset, &value, sizeof(T));
    }
}

// Extracts OCIO's GPU shader of one stage (GLSL for Vulkan) into plain data.
bool extractGpuStage(const OCIO::ConstConfigRcPtr& config, const ColorTransformRequest& request,
                     int stage, unsigned descriptorSet, const char* functionName,
                     const char* prefix, ColorGpuStage* out) {
    OCIO::ConstProcessorRcPtr processor = config->getProcessor(stageTransform(request, stage));
    *out = ColorGpuStage{};
    out->descriptorSet = descriptorSet;
    out->functionName = functionName;
    if (processor->isNoOp()) {
        return true;
    }
    OCIO::GpuShaderDescRcPtr shader = OCIO::GpuShaderDesc::CreateShaderDesc();
    shader->setLanguage(OCIO::GPU_LANGUAGE_GLSL_VK_4_6);
    shader->setFunctionName(functionName);
    shader->setResourcePrefix(prefix);
    shader->setDescriptorSetIndex(descriptorSet, 1);
    // Tables as 2D textures: one sampler type for every table.
    shader->setAllowTexture1D(false);
    processor->getOptimizedGPUProcessor(OCIO::OPTIMIZATION_DEFAULT)->extractGpuShaderInfo(shader);
    out->identity = false;
    out->shaderText = shader->getShaderText();

    out->uniformBuffer.assign(shader->getUniformBufferSize(), 0);
    for (unsigned index = 0; index < shader->getNumUniforms(); ++index) {
        OCIO::GpuShaderDesc::UniformData data;
        shader->getUniform(index, data);
        const std::size_t offset = data.m_bufferOffset;
        switch (data.m_type) {
        case OCIO::UNIFORM_DOUBLE:
            writeUniform(out->uniformBuffer, offset, static_cast<float>(data.m_getDouble()));
            break;
        case OCIO::UNIFORM_BOOL:
            writeUniform(out->uniformBuffer, offset, static_cast<std::int32_t>(data.m_getBool()));
            break;
        case OCIO::UNIFORM_FLOAT3: {
            const OCIO::Float3& value = data.m_getFloat3();
            for (int component = 0; component < 3; ++component) {
                writeUniform(out->uniformBuffer, offset + component * sizeof(float),
                             value[static_cast<std::size_t>(component)]);
            }
            break;
        }
        case OCIO::UNIFORM_VECTOR_FLOAT: {
            // std140: array elements are 16 bytes apart.
            const int size = data.m_vectorFloat.m_getSize();
            const float* values = data.m_vectorFloat.m_getVector();
            for (int element = 0; element < size; ++element) {
                writeUniform(out->uniformBuffer, offset + static_cast<std::size_t>(element) * 16,
                             values[element]);
            }
            break;
        }
        case OCIO::UNIFORM_VECTOR_INT: {
            const int size = data.m_vectorInt.m_getSize();
            const int* values = data.m_vectorInt.m_getVector();
            for (int element = 0; element < size; ++element) {
                writeUniform(out->uniformBuffer, offset + static_cast<std::size_t>(element) * 16,
                             static_cast<std::int32_t>(values[element]));
            }
            break;
        }
        case OCIO::UNIFORM_UNKNOWN:
            break;
        }
    }

    for (unsigned index = 0; index < shader->getNumTextures(); ++index) {
        const char* textureName = nullptr;
        const char* samplerName = nullptr;
        unsigned width = 0;
        unsigned height = 0;
        OCIO::GpuShaderDesc::TextureType channel = OCIO::GpuShaderDesc::TEXTURE_RGB_CHANNEL;
        OCIO::GpuShaderDesc::TextureDimensions dimensions = OCIO::GpuShaderDesc::TEXTURE_2D;
        OCIO::Interpolation interpolation = OCIO::INTERP_LINEAR;
        shader->getTexture(index, textureName, samplerName, width, height, channel, dimensions,
                           interpolation);
        const float* values = nullptr;
        shader->getTextureValues(index, values);
        ColorGpuTexture texture;
        texture.binding = shader->getTextureShaderBindingIndex(index);
        texture.samplerName = samplerName;
        texture.width = static_cast<int>(width);
        texture.height = static_cast<int>(std::max(1U, height));
        texture.channels = channel == OCIO::GpuShaderDesc::TEXTURE_RED_CHANNEL ? 1 : 3;
        texture.linear = interpolation != OCIO::INTERP_NEAREST;
        texture.values.assign(values, values + static_cast<std::size_t>(texture.width) *
                                                   texture.height * texture.channels);
        out->textures.push_back(std::move(texture));
    }
    for (unsigned index = 0; index < shader->getNum3DTextures(); ++index) {
        const char* textureName = nullptr;
        const char* samplerName = nullptr;
        unsigned edge = 0;
        OCIO::Interpolation interpolation = OCIO::INTERP_LINEAR;
        shader->get3DTexture(index, textureName, samplerName, edge, interpolation);
        const float* values = nullptr;
        shader->get3DTextureValues(index, values);
        ColorGpuTexture texture;
        texture.binding = shader->get3DTextureShaderBindingIndex(index);
        texture.samplerName = samplerName;
        texture.width = texture.height = texture.depth = static_cast<int>(edge);
        texture.channels = 3;
        texture.linear = interpolation != OCIO::INTERP_NEAREST;
        texture.values.assign(values, values + static_cast<std::size_t>(edge) * edge * edge * 3);
        out->textures.push_back(std::move(texture));
    }
    return true;
}

} // namespace
#endif

bool ColorManagement::gpuProgram(const ColorTransformRequest& request, ColorGpuProgram* program,
                                 QString* error) const {
    *program = ColorGpuProgram{};
    program->toWorking.functionName = "fxOcioToWorking";
    program->toWorking.descriptorSet = 1;
    program->toOutput.functionName = "fxOcioToOutput";
    program->toOutput.descriptorSet = 2;
    program->limiter = limiterOf(*this, request);
#ifdef FX_WITH_OCIO
    if (!impl_->config) {
        return true;
    }
    const ColorTransformRequest resolvedRequest = resolved(request);
    try {
        return extractGpuStage(impl_->config, resolvedRequest, 1, 1, "fxOcioToWorking",
                               "fxW", &program->toWorking) &&
               extractGpuStage(impl_->config, resolvedRequest, 2, 2, "fxOcioToOutput",
                               "fxO", &program->toOutput);
    } catch (const OCIO::Exception& exception) {
        if (error) {
            *error = QString::fromUtf8(exception.what());
        }
        *program = ColorGpuProgram{};
        return false;
    }
#else
    Q_UNUSED(request);
    Q_UNUSED(error);
    return true;
#endif
}

// One processor per resolved request, stage and precision, shared by
// isIdentity(), apply(), toWorking(), toOutput() and bakePipeline().
bool ColorManagement::processorFor(const ColorTransformRequest& resolvedRequest, Stage stage,
                                   bool floatPrecision, void* processorOut,
                                   QString* error) const {
#ifdef FX_WITH_OCIO
    auto* result = static_cast<OCIO::ConstCPUProcessorRcPtr*>(processorOut);
    if (!impl_->config) {
        if (error) {
            *error = QStringLiteral("OpenColorIO config is not loaded.");
        }
        return false;
    }
    const QString key = processorKey(resolvedRequest, static_cast<int>(stage), floatPrecision);
    QMutexLocker locker(&impl_->mutex);
    OCIO::ConstCPUProcessorRcPtr processor = impl_->processors.value(key);
    if (!processor) {
        try {
            OCIO::ConstProcessorRcPtr base = impl_->config->getProcessor(
                stageTransform(resolvedRequest, static_cast<int>(stage)));
            const OCIO::BitDepth depth =
                floatPrecision ? OCIO::BIT_DEPTH_F32 : OCIO::BIT_DEPTH_UINT8;
            processor = base->getOptimizedCPUProcessor(
                depth, depth, OCIO::OPTIMIZATION_DEFAULT);
            impl_->processors.insert(key, processor);
        } catch (const OCIO::Exception& exception) {
            impl_->error = QString::fromUtf8(exception.what());
            if (error) {
                *error = impl_->error;
            }
            return false;
        }
    }
    *result = processor;
    return true;
#else
    Q_UNUSED(resolvedRequest);
    Q_UNUSED(stage);
    Q_UNUSED(floatPrecision);
    Q_UNUSED(processorOut);
    if (error) {
        *error = QStringLiteral("Yosu VFX was built without OpenColorIO.");
    }
    return false;
#endif
}

VideoSignal ColorManagement::outputSignal(const ColorTransformRequest& request) const {
    const ColorTransformRequest r = resolved(request);
    VideoSignal signal = VideoSignal::of(r.outputColorSpace.isEmpty() ? r.display : r.outputColorSpace);
    if (isLinear(r.outputColorSpace)) {
        signal.transfer = SignalTransfer::Linear;
    }
    return signal;
}

float ColorManagement::outputPeakNits(const ColorTransformRequest& request) const {
    if (!outputSignal(request).isHdr()) {
        return VideoSignal::WhiteNits;
    }
    static const QRegularExpression nits(QStringLiteral("(\\d{3,5})\\s*nits?\\b"), QRegularExpression::CaseInsensitiveOption);
    const ColorTransformRequest r = resolved(request);
    const QRegularExpressionMatch found = nits.match(r.outputColorSpace.isEmpty() ? r.view : r.outputColorSpace);
    return found.hasMatch() ? std::clamp(found.captured(1).toFloat(), VideoSignal::WhiteNits, VideoSignal::PqPeakNits) : VideoSignal::HlgPeakNits;
}

VideoSignal ColorManagement::workingSignal(const ColorTransformRequest& request) const {
    const QString working = resolved(request).workingColorSpace;
    VideoSignal signal = VideoSignal::of(working);
    if (isLinear(working)) {
        signal.transfer = SignalTransfer::Linear;
    }
    return signal;
}

bool ColorManagement::isIdentity(const ColorTransformRequest& request) const {
    if (request.limit != SignalLimit::Off) {
        return false;
    }
#ifdef FX_WITH_OCIO
    OCIO::ConstCPUProcessorRcPtr processor;
    if (!processorFor(resolved(request), Stage::Complete, true, &processor, nullptr)) {
        return true;
    }
    return processor->isNoOp();
#else
    Q_UNUSED(request);
    return true;
#endif
}

ColorManagement::Working ColorManagement::working(const ColorTransformRequest& request) const {
    const std::pair key(request.inputColorSpace, request.workingColorSpace);
    {
        const QMutexLocker locker(&impl_->mutex);
        if (const auto known = impl_->working.constFind(key); known != impl_->working.cend()) {
            return *known;
        }
    }
    const ColorTransformRequest r = resolved(request);
    Hasher64 hasher;
    for (const QString& part : {configDescription(), r.inputColorSpace, r.workingColorSpace}) {
        hasher.addString(part.toStdString());
    }
    const Working result{isLinear(r.workingColorSpace), hasher.value()};
    const QMutexLocker locker(&impl_->mutex);
    impl_->working.insert(key, result);
    return result;
}

bool ColorManagement::isLinear(const QString& colorSpace) const {
#ifdef FX_WITH_OCIO
    if (!impl_->config || colorSpace.isEmpty()) {
        return false;
    }
    try {
        return impl_->config->isColorSpaceLinear(colorSpace.toUtf8().constData(),
                                                 OCIO::REFERENCE_SPACE_SCENE);
    } catch (const OCIO::Exception&) {
        return false;
    }
#else
    return colorSpace.contains(QStringLiteral("Linear"), Qt::CaseInsensitive) ||
           colorSpace.startsWith(QStringLiteral("ACES"));
#endif
}

#ifdef FX_WITH_OCIO
namespace {

// Runs a float processor over an RGBA32FPx4 image in place.
void applyFloat(const OCIO::ConstCPUProcessorRcPtr& processor, QImage* image) {
    OCIO::PackedImageDesc description(
        image->bits(), image->width(), image->height(), OCIO::CHANNEL_ORDERING_RGBA,
        OCIO::BIT_DEPTH_F32, sizeof(float), 4 * static_cast<ptrdiff_t>(sizeof(float)),
        image->bytesPerLine());
    processor->apply(description);
}

} // namespace
#endif

QImage ColorManagement::apply(const QImage& image, const ColorTransformRequest& request,
                              QString* error) const {
    if (error) {
        error->clear();
    }
    if (image.isNull()) {
        return image;
    }
    if (request.limit != SignalLimit::Off) {
        return toOutput(toWorking(image, request, error), request, image.depth() > 32, error);
    }
#ifdef FX_WITH_OCIO
    // Stages 2 + 4 without effects, as one optimized processor (identical to
    // toOutput(toWorking(image)), only faster).
    const ColorTransformRequest resolvedRequest = resolved(request);
    // Deep images (16 bit per channel and more) are always processed in float
    // and keep 16 bit per channel, so a 10/12/16-bit export is not truncated.
    const bool deepImage = image.depth() > 32;
    const bool floatPrecision = resolvedRequest.floatPrecision || deepImage;
    OCIO::ConstCPUProcessorRcPtr processor;
    if (!processorFor(resolvedRequest, Stage::Complete, floatPrecision, &processor, error)) {
        return image;
    }
    if (processor->isNoOp()) {
        return image;
    }

    try {
        if (floatPrecision) {
            QImage working = image.convertToFormat(QImage::Format_RGBA32FPx4);
            applyFloat(processor, &working);
            return working.convertToFormat(deepImage ? QImage::Format_RGBA64
                                                     : QImage::Format_RGBA8888);
        }
        QImage working = image.convertToFormat(QImage::Format_RGBA8888);
        OCIO::PackedImageDesc description(
            working.bits(), working.width(), working.height(),
            OCIO::CHANNEL_ORDERING_RGBA, OCIO::BIT_DEPTH_UINT8,
            1, 4, working.bytesPerLine());
        processor->apply(description);
        return working;
    } catch (const OCIO::Exception& exception) {
        QMutexLocker locker(&impl_->mutex);
        impl_->error = QString::fromUtf8(exception.what());
        if (error) {
            *error = impl_->error;
        }
        return image;
    }
#else
    Q_UNUSED(request);
    if (error) {
        *error = QStringLiteral("Yosu VFX was built without OpenColorIO.");
    }
    return image;
#endif
}

QImage ColorManagement::toWorking(const QImage& image, const ColorTransformRequest& request,
                                  QString* error) const {
    if (error) {
        error->clear();
    }
    // Straight alpha: colour transforms must not see premultiplied values.
    QImage working = image.convertToFormat(QImage::Format_RGBA32FPx4);
    if (working.isNull()) {
        return working;
    }
#ifdef FX_WITH_OCIO
    OCIO::ConstCPUProcessorRcPtr processor;
    if (!processorFor(resolved(request), Stage::InputToWorking, true, &processor, error) ||
        processor->isNoOp()) {
        return working;
    }
    try {
        applyFloat(processor, &working);
    } catch (const OCIO::Exception& exception) {
        QMutexLocker locker(&impl_->mutex);
        impl_->error = QString::fromUtf8(exception.what());
        if (error) {
            *error = impl_->error;
        }
    }
#else
    Q_UNUSED(request);
#endif
    return working;
}

QImage ColorManagement::toOutput(const QImage& working, const ColorTransformRequest& request,
                                 bool deep, QString* error, bool floatOutput) const {
    if (error) {
        error->clear();
    }
    QImage output = working.convertToFormat(QImage::Format_RGBA32FPx4);
    if (output.isNull()) {
        return output;
    }
#ifdef FX_WITH_OCIO
    OCIO::ConstCPUProcessorRcPtr processor;
    if (processorFor(resolved(request), Stage::WorkingToOutput, true, &processor, error) &&
        !processor->isNoOp()) {
        try {
            applyFloat(processor, &output);
        } catch (const OCIO::Exception& exception) {
            QMutexLocker locker(&impl_->mutex);
            impl_->error = QString::fromUtf8(exception.what());
            if (error) {
                *error = impl_->error;
            }
        }
    }
#endif
    if (const SignalLimiter limiter = limiterOf(*this, request); limiter.isActive()) {
        for (int y = 0; y < output.height(); ++y) {
            auto* row = reinterpret_cast<float*>(output.scanLine(y));
            for (int x = 0; x < output.width(); ++x) {
                limiter.apply(row + 4 * x);
            }
        }
    }
    if (floatOutput) {
        return output;
    }
    // Integer outputs quantize here, at the very end of the pipeline.
    return output.convertToFormat(deep ? QImage::Format_RGBA64 : QImage::Format_RGBA8888);
}

std::shared_ptr<const ColorLut3D> ColorManagement::bakeStage(
    const ColorTransformRequest& resolvedRequest, Stage stage, const ColorLutShaper& shaper,
    int size, QString* error) const {
    const SignalLimiter limiter = stage == Stage::InputToWorking ? SignalLimiter() : limiterOf(*this, resolvedRequest);
#ifdef FX_WITH_OCIO
    OCIO::ConstCPUProcessorRcPtr processor;
    if (!processorFor(resolvedRequest, stage, true, &processor, error) || (processor->isNoOp() && !limiter.isActive())) {
        return {};
    }
    auto lut = std::make_shared<ColorLut3D>();
    lut->size = size;
    lut->shaper = shaper;
    const std::size_t points = static_cast<std::size_t>(size) * size * size;
    lut->rgb.resize(points * 3);
    // Lattice point i holds the transform of shaper.decode(i / (size - 1)).
    std::vector<float> axis(static_cast<std::size_t>(size));
    for (int index = 0; index < size; ++index) {
        axis[static_cast<std::size_t>(index)] =
            shaper.decode(static_cast<float>(index) / static_cast<float>(size - 1));
    }
    std::size_t index = 0;
    for (int blue = 0; blue < size; ++blue) {
        for (int green = 0; green < size; ++green) {
            for (int red = 0; red < size; ++red) {
                lut->rgb[index++] = axis[static_cast<std::size_t>(red)];
                lut->rgb[index++] = axis[static_cast<std::size_t>(green)];
                lut->rgb[index++] = axis[static_cast<std::size_t>(blue)];
            }
        }
    }
    try {
        OCIO::PackedImageDesc description(lut->rgb.data(), static_cast<long>(points), 1, 3);
        processor->apply(description);
    } catch (const OCIO::Exception& exception) {
        QMutexLocker locker(&impl_->mutex);
        impl_->error = QString::fromUtf8(exception.what());
        if (error) {
            *error = impl_->error;
        }
        return {};
    }
    for (std::size_t point = 0; limiter.isActive() && point < points; ++point) {
        limiter.apply(lut->rgb.data() + 3 * point);
    }
    return lut;
#else
    Q_UNUSED(resolvedRequest);
    Q_UNUSED(stage);
    Q_UNUSED(shaper);
    Q_UNUSED(size);
    Q_UNUSED(error);
    return {};
#endif
}

ColorPipelineLuts ColorManagement::bakePipeline(const ColorTransformRequest& request, int size,
                                                QString* error) const {
    if (error) {
        error->clear();
    }
    size = std::clamp(size, 2, 129);
    const ColorTransformRequest resolvedRequest = resolved(request);
    auto shaperFor = [this](const QString& space) {
        return isLinear(space) ? ColorLutShaper::sceneLinear() : ColorLutShaper::encoded();
    };
    ColorPipelineLuts luts;
    luts.output = outputSignal(request);
    luts.outputPeakNits = outputPeakNits(request);
    luts.toWorking = bakeStage(resolvedRequest, Stage::InputToWorking,
                               shaperFor(resolvedRequest.inputColorSpace), size, error);
    if (error && !error->isEmpty()) {
        return {};
    }
    luts.toOutput = bakeStage(resolvedRequest, Stage::WorkingToOutput,
                              shaperFor(resolvedRequest.workingColorSpace), size, error);
    if (error && !error->isEmpty()) {
        return {};
    }
    return luts;
}
