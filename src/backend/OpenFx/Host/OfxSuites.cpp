#include "OfxSuites.h"

#include "OfxObjects.h"

#include "backend/Concurrency/Parallel.h"
#include "third_party/openfx/ofxGPURender.h"
#include "third_party/openfx/ofxMemory.h"
#include "third_party/openfx/ofxMessage.h"
#include "third_party/openfx/ofxMultiThread.h"
#include "third_party/openfx/ofxProgress.h"
#include "third_party/openfx/ofxTimeLine.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <thread>

int OfxParameter::dimensionOf(std::string_view type) noexcept {
    if (type == kOfxParamTypeDouble || type == kOfxParamTypeInteger || type == kOfxParamTypeBoolean || type == kOfxParamTypeChoice) return 1;
    if (type == kOfxParamTypeDouble2D || type == kOfxParamTypeInteger2D) return 2;
    if (type == kOfxParamTypeDouble3D || type == kOfxParamTypeInteger3D || type == kOfxParamTypeRGB) return 3;
    return type == kOfxParamTypeRGBA ? 4 : 0;
}

bool OfxParameter::isWhole(std::string_view type) noexcept {
    return type == kOfxParamTypeInteger || type == kOfxParamTypeInteger2D || type == kOfxParamTypeInteger3D || type == kOfxParamTypeBoolean || type == kOfxParamTypeChoice;
}

bool OfxParameter::isText(std::string_view type) noexcept { return type == kOfxParamTypeString || type == kOfxParamTypeCustom || type == kOfxParamTypeStrChoice; }

OfxParameter* OfxEffect::parameter(std::string_view name) {
    const auto found = std::find_if(parameters.begin(), parameters.end(), [name](const OfxParameter& each) { return each.name == name; });
    return found == parameters.end() ? nullptr : &*found;
}

OfxClip* OfxEffect::clip(std::string_view name) {
    const auto found = std::find_if(clips.begin(), clips.end(), [name](const OfxClip& each) { return each.name == name; });
    return found == clips.end() ? nullptr : &*found;
}

const OfxPicture& OfxClip::at(long offset) const {
    static const OfxPicture none;
    if (offset == 0) {
        return picture;
    }
    const auto found = std::find_if(others.begin(), others.end(), [offset](const auto& other) { return other.first == offset; });
    return found == others.end() ? none : found->second;
}

void OfxEffect::inherit(const OfxEffect& other) {
    properties = other.properties;
    parameterProperties = other.parameterProperties;
    parameters = other.parameters;
    clips = other.clips;
}

namespace {

OfxProperties& hostProperties() {
    static OfxProperties host = [] {
        OfxProperties made;
        made.set(kOfxPropType, kOfxTypeImageEffectHost);
        made.set(kOfxPropAPIVersion, {1, 4});
        made.set(kOfxPropName, "com.yosuvfx.YosuVFX");
        made.set(kOfxPropLabel, "Yosu VFX");
        made.set(kOfxPropVersion, {1, 0, 0});
        made.set(kOfxPropVersionLabel, "1.0");
        made.set(kOfxImageEffectHostPropIsBackground, 0);
        made.set(kOfxImageEffectPropSupportsOverlays, 0);
        made.set(kOfxImageEffectPropSupportsMultiResolution, 1);
        made.set(kOfxImageEffectPropSupportsTiles, 1);
        made.set(kOfxImageEffectPropTemporalClipAccess, 1);
        made.set(kOfxImageEffectPropSupportsMultipleClipDepths, 0);
        made.set(kOfxImageEffectPropSupportsMultipleClipPARs, 0);
        made.set(kOfxImageEffectPropSetableFrameRate, 0);
        made.set(kOfxImageEffectPropSetableFielding, 0);
        made.set(kOfxImageEffectInstancePropSequentialRender, 0);
        made.set(kOfxImageEffectPropRenderQualityDraft, 0);
        made.set(kOfxImageEffectHostPropNativeOrigin, kOfxHostNativeOriginTopLeft);
        made.set(kOfxImageEffectPropSupportedComponents, {std::string(kOfxImageComponentRGBA), std::string(kOfxImageComponentRGB), std::string(kOfxImageComponentAlpha)});
        made.set(kOfxImageEffectPropSupportedPixelDepths, {std::string(kOfxBitDepthFloat), std::string(kOfxBitDepthShort), std::string(kOfxBitDepthByte)});
        made.set(kOfxImageEffectPropSupportedContexts, {std::string(kOfxImageEffectContextFilter), std::string(kOfxImageEffectContextGeneral),
                                                        std::string(kOfxImageEffectContextGenerator), std::string(kOfxImageEffectContextTransition)});
        made.set(kOfxParamHostPropSupportsCustomAnimation, 0);
        made.set(kOfxParamHostPropSupportsStringAnimation, 0);
        made.set(kOfxParamHostPropSupportsBooleanAnimation, 1);
        made.set(kOfxParamHostPropSupportsChoiceAnimation, 1);
        made.set(kOfxParamHostPropSupportsStrChoice, 0);
        made.set(kOfxParamHostPropSupportsStrChoiceAnimation, 0);
        made.set(kOfxParamHostPropSupportsCustomInteract, 0);
        made.set(kOfxParamHostPropMaxParameters, -1);
        made.set(kOfxParamHostPropMaxPages, 0);
        made.set(kOfxParamHostPropPageRowColumnCount, {0, 0});
        made.set(kOfxImageEffectPropCPURenderSupported, "true");
        for (const char* name : {kOfxImageEffectPropOpenGLRenderSupported, kOfxImageEffectPropCudaRenderSupported, kOfxImageEffectPropCudaStreamSupported,
                                 kOfxImageEffectPropMetalRenderSupported, kOfxImageEffectPropMetalTextureSupported, kOfxImageEffectPropOpenCLRenderSupported,
                                 kOfxImageEffectPropOpenCLSupported}) {
            made.set(name, "false");
        }
        made.set(kOfxPropHostOSHandle, static_cast<void*>(nullptr));
        return made;
    }();
    return host;
}

// --- Image effects ----------------------------------------------------------

OfxStatus clipDefine(OfxImageEffectHandle effect, const char* name, OfxPropertySetHandle* properties) {
    if (!effect || !name) {
        return kOfxStatErrBadHandle;
    }
    if (OfxEffect::of(effect)->clip(name)) {
        return kOfxStatErrExists;
    }
    OfxClip& clip = OfxEffect::of(effect)->clips.emplace_back();
    clip.name = name;
    clip.properties.set(kOfxPropType, kOfxTypeClip);
    clip.properties.set(kOfxPropName, name);
    clip.properties.set(kOfxPropLabel, name);
    clip.properties.set(kOfxPropShortLabel, name);
    clip.properties.set(kOfxPropLongLabel, name);
    clip.properties.setEmpty(kOfxImageEffectPropSupportedComponents);
    clip.properties.set(kOfxImageEffectPropTemporalClipAccess, 0);
    clip.properties.set(kOfxImageClipPropOptional, 0);
    clip.properties.set(kOfxImageClipPropIsMask, 0);
    clip.properties.set(kOfxImageClipPropFieldExtraction, kOfxImageFieldDoubled);
    clip.properties.set(kOfxImageEffectPropSupportsTiles, 1);
    if (properties) {
        *properties = clip.properties.handle();
    }
    return kOfxStatOK;
}

OfxStatus clipGetHandle(OfxImageEffectHandle effect, const char* name, OfxImageClipHandle* clip, OfxPropertySetHandle* properties) {
    OfxClip* found = effect && name ? OfxEffect::of(effect)->clip(name) : nullptr;
    if (!found) {
        return kOfxStatErrBadHandle;
    }
    if (clip) {
        *clip = reinterpret_cast<OfxImageClipHandle>(found);
    }
    if (properties) {
        *properties = found->properties.handle();
    }
    return kOfxStatOK;
}


OfxStatus clipGetImage(OfxImageClipHandle handle, OfxTime time, const OfxRectD*, OfxPropertySetHandle* image) {
    auto* clip = reinterpret_cast<OfxClip*>(handle);
    auto* effect = clip ? static_cast<OfxEffect*>(clip->properties.pointer(kOfxPropEffectInstance)) : nullptr;
    if (!effect || !image) {
        return kOfxStatErrBadHandle;
    }
    const OfxPicture& picture = clip->at(std::isfinite(time) ? std::lround(time - effect->time) : 0);
    if (!picture.bottom) {
        return kOfxStatFailed; // not connected, not asked for, or outside a render
    }
    auto made = std::make_unique<OfxProperties>();
    made->set(kOfxPropType, kOfxTypeImage);
    made->set(kOfxImageEffectPropPixelDepth, picture.depth.c_str());
    made->set(kOfxImageEffectPropComponents, picture.components.c_str());
    made->set(kOfxImageEffectPropPreMultiplication, picture.premultiplied ? kOfxImagePreMultiplied : kOfxImageUnPreMultiplied);
    made->set(kOfxImageEffectPropRenderScale, {effect->scale, effect->scale});
    made->set(kOfxImagePropPixelAspectRatio, 1.0);
    made->set(kOfxImagePropData, picture.bottom);
    made->set(kOfxImagePropBounds, {0, 0, picture.width, picture.height});
    made->set(kOfxImagePropRegionOfDefinition, {0, 0, picture.width, picture.height});
    made->set(kOfxImagePropRowBytes, picture.rowBytes);
    made->set(kOfxImagePropField, kOfxImageFieldNone);
    made->set(kOfxImagePropUniqueIdentifier, picture.identity.c_str());
    // Who gives it back is asked by the picture alone.
    made->set(kOfxPropEffectInstance, static_cast<void*>(effect));
    *image = made->handle();
    const std::lock_guard<std::mutex> lock(effect->mutex);
    effect->held.emplace(*image, std::move(made));
    return kOfxStatOK;
}

OfxStatus clipReleaseImage(OfxPropertySetHandle image) {
    auto* effect = image ? static_cast<OfxEffect*>(OfxProperties::of(image)->pointer(kOfxPropEffectInstance)) : nullptr;
    if (!effect) {
        return kOfxStatErrBadHandle;
    }
    const std::lock_guard<std::mutex> lock(effect->mutex);
    return effect->held.erase(image) == 1 ? kOfxStatOK : kOfxStatErrBadHandle;
}

OfxStatus clipGetRegionOfDefinition(OfxImageClipHandle handle, OfxTime, OfxRectD* bounds) {
    auto* clip = reinterpret_cast<OfxClip*>(handle);
    auto* effect = clip ? static_cast<OfxEffect*>(clip->properties.pointer(kOfxPropEffectInstance)) : nullptr;
    if (!effect || !bounds) {
        return kOfxStatErrBadHandle;
    }
    if (!clip->picture.bottom) {
        return kOfxStatFailed;
    }
    *bounds = {0.0, 0.0, clip->picture.width / effect->scale, clip->picture.height / effect->scale};
    return kOfxStatOK;
}

// Memory plugins ask for, fit for any vector instruction.
constexpr std::size_t MemoryAlignment = 64;

void* allocate(std::size_t bytes) noexcept {
    return bytes == 0 || bytes > SIZE_MAX / 2 ? nullptr : ::operator new(bytes, std::align_val_t(MemoryAlignment), std::nothrow);
}
void release(void* data) noexcept { ::operator delete(data, std::align_val_t(MemoryAlignment)); }

const OfxImageEffectSuiteV1& imageEffectSuite() {
    static const OfxImageEffectSuiteV1 suite = [] {
        OfxImageEffectSuiteV1 made{};
        made.getPropertySet = [](OfxImageEffectHandle effect, OfxPropertySetHandle* properties) {
            if (!effect || !properties) return kOfxStatErrBadHandle;
            *properties = OfxEffect::of(effect)->properties.handle();
            return kOfxStatOK;
        };
        made.getParamSet = [](OfxImageEffectHandle effect, OfxParamSetHandle* parameters) {
            if (!effect || !parameters) return kOfxStatErrBadHandle;
            *parameters = reinterpret_cast<OfxParamSetHandle>(effect);
            return kOfxStatOK;
        };
        made.clipDefine = clipDefine;
        made.clipGetHandle = clipGetHandle;
        made.clipGetPropertySet = [](OfxImageClipHandle clip, OfxPropertySetHandle* properties) {
            if (!clip || !properties) return kOfxStatErrBadHandle;
            *properties = reinterpret_cast<OfxClip*>(clip)->properties.handle();
            return kOfxStatOK;
        };
        made.clipGetImage = clipGetImage;
        made.clipReleaseImage = clipReleaseImage;
        made.clipGetRegionOfDefinition = clipGetRegionOfDefinition;
        made.abort = [](OfxImageEffectHandle effect) { return effect && OfxEffect::of(effect)->aborted.load(std::memory_order_relaxed) ? 1 : 0; };
        made.imageMemoryAlloc = [](OfxImageEffectHandle, size_t bytes, OfxImageMemoryHandle* memory) {
            if (!memory) return kOfxStatErrBadHandle;
            *memory = static_cast<OfxImageMemoryHandle>(allocate(bytes));
            return *memory ? kOfxStatOK : kOfxStatErrMemory;
        };
        made.imageMemoryFree = [](OfxImageMemoryHandle memory) {
            release(memory);
            return kOfxStatOK;
        };
        made.imageMemoryLock = [](OfxImageMemoryHandle memory, void** data) {
            if (!memory || !data) return kOfxStatErrBadHandle;
            *data = memory;
            return kOfxStatOK;
        };
        made.imageMemoryUnlock = [](OfxImageMemoryHandle memory) { return memory ? kOfxStatOK : kOfxStatErrBadHandle; };
        return made;
    }();
    return suite;
}

// --- Parameters -------------------------------------------------------------

OfxParameter* parameterOf(OfxParamHandle handle) { return reinterpret_cast<OfxParameter*>(handle); }

OfxStatus paramDefine(OfxParamSetHandle set, const char* type, const char* name, OfxPropertySetHandle* properties) {
    if (!set || !type || !name) {
        return kOfxStatErrBadHandle;
    }
    OfxEffect& effect = *OfxEffect::of(set);
    if (effect.parameter(name)) {
        return kOfxStatErrExists;
    }
    const std::string_view kind = type;
    const int dimension = OfxParameter::dimensionOf(kind);
    if (dimension == 0 && !OfxParameter::isText(kind) && kind != kOfxParamTypeGroup && kind != kOfxParamTypePage && kind != kOfxParamTypePushButton) {
        return kOfxStatErrUnsupported;
    }
    OfxParameter& made = effect.parameters.emplace_back();
    made.name = name;
    made.type = type;
    OfxProperties& p = made.properties;
    p.set(kOfxPropType, kOfxTypeParameter);
    p.set(kOfxPropName, name);
    p.set(kOfxPropLabel, name);
    p.set(kOfxPropShortLabel, name);
    p.set(kOfxPropLongLabel, name);
    p.set(kOfxParamPropType, type);
    p.set(kOfxParamPropSecret, 0);
    p.set(kOfxParamPropEnabled, 1);
    p.set(kOfxParamPropHint, "");
    p.set(kOfxParamPropScriptName, name);
    p.set(kOfxParamPropParent, "");
    p.set(kOfxParamPropCanUndo, 1);
    p.set(kOfxParamPropDataPtr, static_cast<void*>(nullptr));
    p.set(kOfxParamPropAnimates, dimension > 0 ? 1 : 0);
    p.set(kOfxParamPropIsAnimating, 0);
    p.set(kOfxParamPropIsAutoKeying, 0);
    p.set(kOfxParamPropPersistant, 1);
    p.set(kOfxParamPropEvaluateOnChange, 1);
    p.set(kOfxParamPropPluginMayWrite, 0);
    p.set(kOfxParamPropCacheInvalidation, kOfxParamInvalidateValueChange);
    const bool whole = OfxParameter::isWhole(kind);
    const bool colour = kind == kOfxParamTypeRGB || kind == kOfxParamTypeRGBA;
    for (int index = 0; index < dimension; ++index) {
        if (whole) {
            p.write(kOfxParamPropDefault, index, 0);
        } else {
            p.write(kOfxParamPropDefault, index, 0.0);
        }
        if (kind == kOfxParamTypeBoolean || kind == kOfxParamTypeChoice) {
            continue;
        }
        const char* parts = "xyz";
        p.write(kOfxParamPropDimensionLabel, index, std::string(1, colour ? "rgba"[index] : parts[index]));
        if (whole) {
            p.write(kOfxParamPropMin, index, INT_MIN);
            p.write(kOfxParamPropMax, index, INT_MAX);
            p.write(kOfxParamPropDisplayMin, index, INT_MIN);
            p.write(kOfxParamPropDisplayMax, index, INT_MAX);
        } else {
            const double most = colour ? 1.0 : 1.0e30;
            p.write(kOfxParamPropMin, index, colour ? 0.0 : -most);
            p.write(kOfxParamPropMax, index, most);
            p.write(kOfxParamPropDisplayMin, index, colour ? 0.0 : -most);
            p.write(kOfxParamPropDisplayMax, index, most);
        }
    }
    if (dimension > 0 && !whole) {
        p.set(kOfxParamPropIncrement, 1.0);
        p.set(kOfxParamPropDigits, 2);
        p.set(kOfxParamPropDoubleType, kOfxParamDoubleTypePlain);
        p.set(kOfxParamPropDefaultCoordinateSystem, kOfxParamCoordinatesCanonical);
        p.set(kOfxParamPropShowTimeMarker, 0);
    }
    if (OfxParameter::isText(kind)) {
        p.set(kOfxParamPropDefault, "");
        p.set(kOfxParamPropStringMode, kOfxParamStringIsSingleLine);
        p.set(kOfxParamPropStringFilePathExists, 1);
    }
    if (kind == kOfxParamTypeChoice) {
        p.setEmpty(kOfxParamPropChoiceOption);
    }
    if (properties) {
        *properties = p.handle();
    }
    return kOfxStatOK;
}

// Writes what a plugin asked for to the addresses it gave.
OfxStatus giveValues(const OfxParameter& parameter, double factor, va_list arguments) {
    const int dimension = OfxParameter::dimensionOf(parameter.type);
    if (OfxParameter::isText(parameter.type)) {
        const char** to = va_arg(arguments, const char**);
        if (!to) return kOfxStatErrValue;
        *to = parameter.text.c_str();
        return kOfxStatOK;
    }
    if (dimension == 0) {
        return kOfxStatErrUnsupported;
    }
    for (int index = 0; index < dimension; ++index) {
        const double value = parameter.value[static_cast<std::size_t>(index)] * factor;
        if (OfxParameter::isWhole(parameter.type)) {
            if (int* to = va_arg(arguments, int*)) *to = static_cast<int>(value);
        } else if (double* to = va_arg(arguments, double*)) {
            *to = value;
        }
    }
    return kOfxStatOK;
}

OfxStatus takeValues(OfxParameter& parameter, va_list arguments) {
    if (OfxParameter::isText(parameter.type)) {
        const char* text = va_arg(arguments, const char*);
        parameter.text = text ? text : "";
        return kOfxStatOK;
    }
    const int dimension = OfxParameter::dimensionOf(parameter.type);
    for (int index = 0; index < dimension; ++index) {
        parameter.value[static_cast<std::size_t>(index)] = OfxParameter::isWhole(parameter.type) ? va_arg(arguments, int) : va_arg(arguments, double);
    }
    return dimension > 0 ? kOfxStatOK : kOfxStatErrUnsupported;
}

// Values are those of the frame that is rendered; keys are the business of the graph.
OfxStatus paramGetValue(OfxParamHandle handle, ...) {
    if (!handle) return kOfxStatErrBadHandle;
    va_list arguments;
    va_start(arguments, handle);
    const OfxStatus status = giveValues(*parameterOf(handle), 1.0, arguments);
    va_end(arguments);
    return status;
}

OfxStatus paramGetValueAtTime(OfxParamHandle handle, OfxTime time, ...) {
    if (!handle) return kOfxStatErrBadHandle;
    va_list arguments;
    va_start(arguments, time);
    const OfxStatus status = giveValues(*parameterOf(handle), 1.0, arguments);
    va_end(arguments);
    return status;
}

OfxStatus paramGetDerivative(OfxParamHandle handle, OfxTime time, ...) {
    if (!handle) return kOfxStatErrBadHandle;
    va_list arguments;
    va_start(arguments, time);
    const OfxStatus status = OfxParameter::isText(parameterOf(handle)->type) ? kOfxStatErrUnsupported : giveValues(*parameterOf(handle), 0.0, arguments);
    va_end(arguments);
    return status;
}

OfxStatus paramGetIntegral(OfxParamHandle handle, OfxTime from, OfxTime to, ...) {
    if (!handle) return kOfxStatErrBadHandle;
    va_list arguments;
    va_start(arguments, to);
    const OfxStatus status = OfxParameter::isText(parameterOf(handle)->type) ? kOfxStatErrUnsupported : giveValues(*parameterOf(handle), to - from, arguments);
    va_end(arguments);
    return status;
}

OfxStatus paramSetValue(OfxParamHandle handle, ...) {
    if (!handle) return kOfxStatErrBadHandle;
    va_list arguments;
    va_start(arguments, handle);
    const OfxStatus status = takeValues(*parameterOf(handle), arguments);
    va_end(arguments);
    return status;
}

OfxStatus paramSetValueAtTime(OfxParamHandle handle, OfxTime time, ...) {
    if (!handle) return kOfxStatErrBadHandle;
    va_list arguments;
    va_start(arguments, time);
    const OfxStatus status = takeValues(*parameterOf(handle), arguments);
    va_end(arguments);
    return status;
}

const OfxParameterSuiteV1& parameterSuite() {
    static const OfxParameterSuiteV1 suite = [] {
        OfxParameterSuiteV1 made{};
        made.paramDefine = paramDefine;
        made.paramGetHandle = [](OfxParamSetHandle set, const char* name, OfxParamHandle* handle, OfxPropertySetHandle* properties) {
            if (!set || !name) return kOfxStatErrBadHandle;
            OfxParameter* found = OfxEffect::of(set)->parameter(name);
            if (!found) return kOfxStatErrUnknown;
            if (handle) *handle = reinterpret_cast<OfxParamHandle>(found);
            if (properties) *properties = found->properties.handle();
            return kOfxStatOK;
        };
        made.paramSetGetPropertySet = [](OfxParamSetHandle set, OfxPropertySetHandle* properties) {
            if (!set || !properties) return kOfxStatErrBadHandle;
            *properties = OfxEffect::of(set)->parameterProperties.handle();
            return kOfxStatOK;
        };
        made.paramGetPropertySet = [](OfxParamHandle handle, OfxPropertySetHandle* properties) {
            if (!handle || !properties) return kOfxStatErrBadHandle;
            *properties = parameterOf(handle)->properties.handle();
            return kOfxStatOK;
        };
        made.paramGetValue = paramGetValue;
        made.paramGetValueAtTime = paramGetValueAtTime;
        made.paramGetDerivative = paramGetDerivative;
        made.paramGetIntegral = paramGetIntegral;
        made.paramSetValue = paramSetValue;
        made.paramSetValueAtTime = paramSetValueAtTime;
        made.paramGetNumKeys = [](OfxParamHandle handle, unsigned int* count) {
            if (!handle || !count) return kOfxStatErrBadHandle;
            *count = 0;
            return kOfxStatOK;
        };
        made.paramGetKeyTime = [](OfxParamHandle handle, unsigned int, OfxTime*) { return handle ? kOfxStatErrBadIndex : kOfxStatErrBadHandle; };
        made.paramGetKeyIndex = [](OfxParamHandle handle, OfxTime, int, int*) { return handle ? kOfxStatFailed : kOfxStatErrBadHandle; };
        made.paramDeleteKey = [](OfxParamHandle handle, OfxTime) { return handle ? kOfxStatErrBadIndex : kOfxStatErrBadHandle; };
        made.paramDeleteAllKeys = [](OfxParamHandle handle) { return handle ? kOfxStatOK : kOfxStatErrBadHandle; };
        made.paramCopy = [](OfxParamHandle to, OfxParamHandle from, OfxTime, const OfxRangeD*) {
            if (!to || !from) return kOfxStatErrBadHandle;
            if (parameterOf(to)->type != parameterOf(from)->type) return kOfxStatErrValue;
            parameterOf(to)->value = parameterOf(from)->value;
            parameterOf(to)->text = parameterOf(from)->text;
            return kOfxStatOK;
        };
        made.paramEditBegin = [](OfxParamSetHandle set, const char*) { return set ? kOfxStatOK : kOfxStatErrBadHandle; };
        made.paramEditEnd = [](OfxParamSetHandle set) { return set ? kOfxStatOK : kOfxStatErrBadHandle; };
        return made;
    }();
    return suite;
}

// --- Memory, threads, messages, progress, time --------------------------------

const OfxMemorySuiteV1& memorySuite() {
    static const OfxMemorySuiteV1 suite{[](void*, size_t bytes, void** data) {
                                            if (!data) return kOfxStatErrBadHandle;
                                            *data = allocate(bytes);
                                            return *data ? kOfxStatOK : kOfxStatErrMemory;
                                        },
                                        [](void* data) {
                                            release(data);
                                            return kOfxStatOK;
                                        }};
    return suite;
}

thread_local int threadIndex = -1; // -1: none of multiThread()

OfxStatus multiThread(OfxThreadFunctionV1 function, unsigned int count, void* data) {
    if (!function) {
        return kOfxStatFailed;
    }
    if (threadIndex >= 0) {
        return kOfxStatErrExists; // not inside each other
    }
    const unsigned int all = count == 0 ? std::max(1U, std::thread::hardware_concurrency()) : std::min(count, 1024U);
    parallelFor(static_cast<int>(all), [&](int from, int to) {
        for (int index = from; index < to; ++index) {
            threadIndex = index;
            function(static_cast<unsigned int>(index), all, data);
            threadIndex = -1;
        }
    }, 1);
    return kOfxStatOK;
}

std::recursive_mutex* mutexOf(OfxMutexHandle handle) { return reinterpret_cast<std::recursive_mutex*>(handle); }

const OfxMultiThreadSuiteV1& threadSuite() {
    static const OfxMultiThreadSuiteV1 suite = [] {
        OfxMultiThreadSuiteV1 made{};
        made.multiThread = multiThread;
        made.multiThreadNumCPUs = [](unsigned int* count) {
            if (!count) return kOfxStatFailed;
            *count = threadIndex >= 0 ? 1U : std::max(1U, std::thread::hardware_concurrency());
            return kOfxStatOK;
        };
        made.multiThreadIndex = [](unsigned int* index) {
            if (!index) return kOfxStatFailed;
            *index = static_cast<unsigned int>(std::max(0, threadIndex));
            return kOfxStatOK;
        };
        made.multiThreadIsSpawnedThread = [] { return threadIndex >= 0 ? 1 : 0; };
        made.mutexCreate = [](OfxMutexHandle* handle, int locks) {
            if (!handle) return kOfxStatErrBadHandle;
            auto* mutex = new (std::nothrow) std::recursive_mutex;
            for (int lock = 0; mutex && lock < locks; ++lock) {
                mutex->lock();
            }
            *handle = reinterpret_cast<OfxMutexHandle>(mutex);
            return mutex ? kOfxStatOK : kOfxStatErrMemory;
        };
        made.mutexDestroy = [](const OfxMutexHandle handle) {
            delete mutexOf(handle);
            return handle ? kOfxStatOK : kOfxStatErrBadHandle;
        };
        made.mutexLock = [](const OfxMutexHandle handle) {
            if (!handle) return kOfxStatErrBadHandle;
            mutexOf(handle)->lock();
            return kOfxStatOK;
        };
        made.mutexUnLock = [](const OfxMutexHandle handle) {
            if (!handle) return kOfxStatErrBadHandle;
            mutexOf(handle)->unlock();
            return kOfxStatOK;
        };
        made.mutexTryLock = [](const OfxMutexHandle handle) {
            if (!handle) return kOfxStatErrBadHandle;
            return mutexOf(handle)->try_lock() ? kOfxStatOK : kOfxStatFailed;
        };
        return made;
    }();
    return suite;
}

OfxStatus keepMessage(void* handle, const char* type, const char* format, va_list arguments) {
    char text[1024] = {};
    if (format) {
        std::vsnprintf(text, sizeof(text), format, arguments);
    }
    if (auto* effect = static_cast<OfxEffect*>(handle)) {
        const std::lock_guard<std::mutex> lock(effect->mutex);
        effect->message = text;
    }
    // Nobody is asked in the middle of a render.
    return type && std::strcmp(type, kOfxMessageQuestion) == 0 ? kOfxStatReplyDefault : kOfxStatOK;
}

OfxStatus message(void* handle, const char* type, const char*, const char* format, ...) {
    va_list arguments;
    va_start(arguments, format);
    const OfxStatus status = keepMessage(handle, type, format, arguments);
    va_end(arguments);
    return status;
}

const OfxMessageSuiteV2& messageSuite() {
    static const OfxMessageSuiteV2 suite{message, message, [](void* handle) {
        if (auto* effect = static_cast<OfxEffect*>(handle)) {
            const std::lock_guard<std::mutex> lock(effect->mutex);
            effect->message.clear();
        }
        return kOfxStatOK;
    }};
    return suite;
}
const OfxMessageSuiteV1& messageSuiteV1() {
    static const OfxMessageSuiteV1 suite{message};
    return suite;
}

const OfxProgressSuiteV1& progressSuite() {
    static const OfxProgressSuiteV1 suite{[](void*, const char*) { return kOfxStatOK; },
                                          [](void* effect, double) {
                                              return effect && static_cast<OfxEffect*>(effect)->aborted.load(std::memory_order_relaxed) ? kOfxStatReplyNo : kOfxStatOK;
                                          },
                                          [](void*) { return kOfxStatOK; }};
    return suite;
}

const OfxTimeLineSuiteV1& timeLineSuite() {
    static const OfxTimeLineSuiteV1 suite{[](void* effect, double* time) {
                                              if (!effect || !time) return kOfxStatErrBadHandle;
                                              *time = static_cast<OfxEffect*>(effect)->time;
                                              return kOfxStatOK;
                                          },
                                          [](void*, double) { return kOfxStatFailed; }, // the playhead is the user's
                                          [](void* effect, double* first, double* last) {
                                              if (!effect || !first || !last) return kOfxStatErrBadHandle;
                                              *first = static_cast<OfxEffect*>(effect)->first;
                                              *last = *first + std::max(0.0, static_cast<OfxEffect*>(effect)->frames - 1.0);
                                              return kOfxStatOK;
                                          }};
    return suite;
}

const void* fetchSuite(OfxPropertySetHandle, const char* name, int version) {
    if (!name) {
        return nullptr;
    }
    const std::string_view wanted = name;
    if (wanted == kOfxMessageSuite) {
        return version == 1 ? static_cast<const void*>(&messageSuiteV1()) : version == 2 ? &messageSuite() : nullptr;
    }
    if (version != 1) {
        return nullptr;
    }
    if (wanted == kOfxImageEffectSuite) return &imageEffectSuite();
    if (wanted == kOfxPropertySuite) return &OfxProperties::suite();
    if (wanted == kOfxParameterSuite) return &parameterSuite();
    if (wanted == kOfxMemorySuite) return &memorySuite();
    if (wanted == kOfxMultiThreadSuite) return &threadSuite();
    if (wanted == kOfxProgressSuite) return &progressSuite();
    if (wanted == kOfxTimeLineSuite) return &timeLineSuite();
    return nullptr;
}

} // namespace

OfxHost& ofxHost() {
    static OfxHost host{hostProperties().handle(), fetchSuite};
    return host;
}
