#include "CudaFrameImport.h"

extern "C" {
#include <ffnvcodec/dynlink_loader.h>
#include <libavutil/buffer.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_cuda.h>
}

#include <QObject>

#include <cstring>
#include <unordered_map>

class CudaFrameImport::Impl final {
public:
    struct Memory {
        CUexternalMemory external = nullptr;
        CUdeviceptr address = 0;
    };

    ~Impl() {
        if (context && cuda) {
            cuda->cuCtxPushCurrent(context);
            for (const auto& entry : imported) {
                cuda->cuDestroyExternalMemory(entry.second.external);
            }
            CUcontext previous = nullptr;
            cuda->cuCtxPopCurrent(&previous);
        }
        av_buffer_unref(&frames);
        av_buffer_unref(&device);
        cuda_free_functions(&cuda);
    }

    // The mapped address of a shared allocation, imported on first use.
    CUdeviceptr addressOf(const ExportPlanes& planes) {
        const auto known = imported.find(planes.sharedMemory);
        if (known != imported.end()) {
            return known->second.address;
        }
        CUDA_EXTERNAL_MEMORY_HANDLE_DESC handle{};
        handle.type = CU_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32;
        handle.handle.win32.handle = planes.sharedMemory;
        handle.size = planes.sharedBytes;
        Memory memory;
        if (cuda->cuImportExternalMemory(&memory.external, &handle) != CUDA_SUCCESS) {
            return 0;
        }
        CUDA_EXTERNAL_MEMORY_BUFFER_DESC buffer{};
        buffer.size = planes.sharedBytes;
        if (cuda->cuExternalMemoryGetMappedBuffer(&memory.address, memory.external, &buffer) != CUDA_SUCCESS) {
            cuda->cuDestroyExternalMemory(memory.external);
            return 0;
        }
        imported.emplace(planes.sharedMemory, memory);
        return memory.address;
    }

    CudaFunctions* cuda = nullptr;
    CUcontext context = nullptr;
    AVBufferRef* device = nullptr;
    AVBufferRef* frames = nullptr;
    std::unordered_map<void*, Memory> imported; // by handle: a few export outputs
};

CudaFrameImport::CudaFrameImport(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
CudaFrameImport::~CudaFrameImport() = default;

std::unique_ptr<CudaFrameImport> CudaFrameImport::create(const DeviceId& wanted, const QSize& size,
                                                         AVPixelFormat samples, QString* error) {
    auto impl = std::make_unique<Impl>();
    const auto unavailable = [error](const char* what) {
        *error = QObject::tr("CUDA is not available for the export: %1").arg(QString::fromLatin1(what));
        return nullptr;
    };
    if (cuda_load_functions(&impl->cuda, nullptr) < 0 || impl->cuda->cuInit(0) != CUDA_SUCCESS) {
        return unavailable("driver");
    }
    const CudaFunctions& cuda = *impl->cuda;
    if (!cuda.cuImportExternalMemory || !cuda.cuExternalMemoryGetMappedBuffer || !cuda.cuDestroyExternalMemory) {
        return unavailable("external memory");
    }
    int count = 0;
    cuda.cuDeviceGetCount(&count);
    int index = -1;
    for (int candidate = 0; candidate < count && index < 0; ++candidate) {
        CUdevice device = 0;
        CUuuid uuid{};
        if (cuda.cuDeviceGet(&device, candidate) == CUDA_SUCCESS &&
            (cuda.cuDeviceGetUuid_v2 ? cuda.cuDeviceGetUuid_v2(&uuid, device)
                                     : cuda.cuDeviceGetUuid(&uuid, device)) == CUDA_SUCCESS &&
            std::memcmp(uuid.bytes, wanted.data(), wanted.size()) == 0) {
            index = candidate;
        }
    }
    if (index < 0) {
        return unavailable("no device renders and encodes");
    }
    if (av_hwdevice_ctx_create(&impl->device, AV_HWDEVICE_TYPE_CUDA, QByteArray::number(index).constData(),
                               nullptr, 0) < 0) {
        return unavailable("device context");
    }
    const auto* device = reinterpret_cast<const AVHWDeviceContext*>(impl->device->data);
    impl->context = static_cast<const AVCUDADeviceContext*>(device->hwctx)->cuda_ctx;
    impl->frames = av_hwframe_ctx_alloc(impl->device);
    if (!impl->frames) {
        return unavailable("surfaces");
    }
    auto* frames = reinterpret_cast<AVHWFramesContext*>(impl->frames->data);
    frames->format = AV_PIX_FMT_CUDA;
    frames->sw_format = samples;
    frames->width = size.width();
    frames->height = size.height();
    if (av_hwframe_ctx_init(impl->frames) < 0) {
        return unavailable("surfaces");
    }
    return std::unique_ptr<CudaFrameImport>(new CudaFrameImport(std::move(impl)));
}

AVBufferRef* CudaFrameImport::frames() const noexcept { return impl_->frames; }

bool CudaFrameImport::copy(const ExportPlanes& planes, AVFrame* surface, QString* error) {
    const auto failed = [error] {
        *error = QObject::tr("Could not hand a rendered frame to NVENC.");
        return false;
    };
    if (av_hwframe_get_buffer(impl_->frames, surface, 0) < 0) {
        return failed();
    }
    const CudaFunctions& cuda = *impl_->cuda;
    if (cuda.cuCtxPushCurrent(impl_->context) != CUDA_SUCCESS) {
        return failed();
    }
    const CUdeviceptr source = impl_->addressOf(planes);
    bool copied = source != 0;
    for (std::size_t plane = 0; copied && plane < 4 && planes.planes.stride[plane] > 0; ++plane) {
        CUDA_MEMCPY2D region{};
        region.srcMemoryType = CU_MEMORYTYPE_DEVICE;
        region.srcDevice = source + static_cast<CUdeviceptr>(planes.planes.offset[plane]);
        region.srcPitch = static_cast<std::size_t>(planes.planes.stride[plane]);
        region.dstMemoryType = CU_MEMORYTYPE_DEVICE;
        region.dstDevice = reinterpret_cast<CUdeviceptr>(surface->data[plane]);
        region.dstPitch = static_cast<std::size_t>(surface->linesize[plane]);
        region.WidthInBytes = static_cast<std::size_t>(planes.planes.rowBytes[plane]);
        region.Height = static_cast<std::size_t>(planes.planes.rows[plane]);
        copied = cuda.cuMemcpy2D(&region) == CUDA_SUCCESS;
    }
    // Device copies may return early; the export reuses its memory at once.
    copied = copied && cuda.cuStreamSynchronize(nullptr) == CUDA_SUCCESS;
    CUcontext previous = nullptr;
    cuda.cuCtxPopCurrent(&previous);
    return copied || failed();
}
