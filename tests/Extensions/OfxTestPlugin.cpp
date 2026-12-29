// Plugins for ofx_cryptomatte_python_tests, written against the plain C interface as
// other makers do.

#include "third_party/openfx/ofxImageEffect.h"
#include "third_party/openfx/ofxMemory.h"
#include "third_party/openfx/ofxMessage.h"
#include "third_party/openfx/ofxMultiThread.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

namespace {

OfxHost* host = nullptr;
const OfxImageEffectSuiteV1* effects = nullptr;
const OfxPropertySuiteV1* properties = nullptr;
const OfxParameterSuiteV1* parameters = nullptr;
const OfxMemorySuiteV1* memory = nullptr;
const OfxMultiThreadSuiteV1* threads = nullptr;
const OfxMessageSuiteV2* messages = nullptr;

void setHost(OfxHost* given) { host = given; }

OfxStatus load() {
    const auto fetch = [](const char* name, int version) { return host->fetchSuite(host->host, name, version); };
    effects = static_cast<const OfxImageEffectSuiteV1*>(fetch(kOfxImageEffectSuite, 1));
    properties = static_cast<const OfxPropertySuiteV1*>(fetch(kOfxPropertySuite, 1));
    parameters = static_cast<const OfxParameterSuiteV1*>(fetch(kOfxParameterSuite, 1));
    memory = static_cast<const OfxMemorySuiteV1*>(fetch(kOfxMemorySuite, 1));
    threads = static_cast<const OfxMultiThreadSuiteV1*>(fetch(kOfxMultiThreadSuite, 1));
    messages = static_cast<const OfxMessageSuiteV2*>(fetch(kOfxMessageSuite, 2));
    return effects && properties && parameters && memory && threads && messages && !fetch("NoSuchSuite", 1) && !fetch(kOfxImageEffectSuite, 7) ? kOfxStatOK
                                                                                                                                               : kOfxStatErrMissingHostFeature;
}

void put(OfxPropertySetHandle set, const char* name, const char* value, int index = 0) { properties->propSetString(set, name, index, value); }
void put(OfxPropertySetHandle set, const char* name, int value, int index = 0) { properties->propSetInt(set, name, index, value); }
void put(OfxPropertySetHandle set, const char* name, double value, int index = 0) { properties->propSetDouble(set, name, index, value); }

OfxStatus describe(OfxImageEffectHandle effect, const char* label, const char* context, const char* depth, bool parallel) {
    OfxPropertySetHandle set = nullptr;
    effects->getPropertySet(effect, &set);
    put(set, kOfxPropLabel, label);
    put(set, kOfxImageEffectPluginPropGrouping, "Yosu Tests/Deeper");
    put(set, kOfxPropPluginDescription, "Made for the tests.");
    put(set, kOfxImageEffectPropSupportedContexts, context);
    put(set, kOfxImageEffectPropSupportedPixelDepths, depth);
    put(set, kOfxImageEffectPluginRenderThreadSafety, parallel ? kOfxImageEffectRenderFullySafe : kOfxImageEffectRenderInstanceSafe);
    put(set, kOfxImageEffectPluginPropHostFrameThreading, parallel ? 1 : 0);
    return kOfxStatOK;
}

void clip(OfxImageEffectHandle effect, const char* name, bool optional = false, bool mask = false) {
    OfxPropertySetHandle set = nullptr;
    effects->clipDefine(effect, name, &set);
    put(set, kOfxImageEffectPropSupportedComponents, mask ? kOfxImageComponentAlpha : kOfxImageComponentRGBA);
    put(set, kOfxImageClipPropOptional, optional ? 1 : 0);
    put(set, kOfxImageClipPropIsMask, mask ? 1 : 0);
}

OfxPropertySetHandle parameter(OfxImageEffectHandle effect, const char* type, const char* name, const char* label, const char* parent = nullptr) {
    OfxParamSetHandle set = nullptr;
    effects->getParamSet(effect, &set);
    OfxPropertySetHandle made = nullptr;
    parameters->paramDefine(set, type, name, &made);
    put(made, kOfxPropLabel, label);
    if (parent) {
        put(made, kOfxParamPropParent, parent);
    }
    return made;
}

OfxParamHandle handleOf(OfxImageEffectHandle effect, const char* name) {
    OfxParamSetHandle set = nullptr;
    effects->getParamSet(effect, &set);
    OfxParamHandle found = nullptr;
    parameters->paramGetHandle(set, name, &found, nullptr);
    return found;
}

// A picture of a clip, given back at the end.
struct Picture {
    OfxPropertySetHandle set = nullptr;
    char* data = nullptr;
    int bounds[4] = {};
    int rowBytes = 0;

    Picture(OfxImageEffectHandle effect, const char* name, double time) {
        OfxImageClipHandle handle = nullptr;
        effects->clipGetHandle(effect, name, &handle, nullptr);
        if (!handle || effects->clipGetImage(handle, time, nullptr, &set) != kOfxStatOK) {
            set = nullptr;
            return;
        }
        properties->propGetPointer(set, kOfxImagePropData, 0, reinterpret_cast<void**>(&data));
        properties->propGetIntN(set, kOfxImagePropBounds, 4, bounds);
        properties->propGetInt(set, kOfxImagePropRowBytes, 0, &rowBytes);
    }
    ~Picture() {
        if (set) {
            effects->clipReleaseImage(set);
        }
    }
    template <typename T>
    T* row(int y) const { return data ? reinterpret_cast<T*>(data + static_cast<std::ptrdiff_t>(y - bounds[1]) * rowBytes) : nullptr; }
};

struct Render {
    double time = 0.0;
    double scale = 1.0;
    int window[4] = {};
    explicit Render(OfxPropertySetHandle in) {
        properties->propGetDouble(in, kOfxPropTime, 0, &time);
        properties->propGetDouble(in, kOfxImageEffectPropRenderScale, 0, &scale);
        properties->propGetIntN(in, kOfxImageEffectPropRenderWindow, 4, window);
    }
};

bool is(const char* action, const char* name) { return std::strcmp(action, name) == 0; }

// Gain, with a parameter of every kind and a mark at a place.
OfxStatus gain(const char* action, const void* handle, OfxPropertySetHandle in, OfxPropertySetHandle) {
    auto effect = static_cast<OfxImageEffectHandle>(const_cast<void*>(handle));
    static std::atomic<int> changes{0};
    if (is(action, kOfxActionLoad)) return load();
    if (is(action, kOfxActionDescribe)) return describe(effect, "Test Gain", kOfxImageEffectContextFilter, kOfxBitDepthFloat, true);
    if (is(action, kOfxImageEffectActionDescribeInContext)) {
        clip(effect, kOfxImageEffectSimpleSourceClipName);
        clip(effect, kOfxImageEffectOutputClipName);
        parameter(effect, kOfxParamTypeGroup, "main", "Main Values");
        OfxPropertySetHandle set = parameter(effect, kOfxParamTypeDouble, "gain", "Gain", "main");
        put(set, kOfxParamPropDefault, 2.0);
        put(set, kOfxParamPropMin, 0.0);
        put(set, kOfxParamPropDisplayMin, 0.0);
        put(set, kOfxParamPropDisplayMax, 4.0);
        put(set, kOfxParamPropHint, "How bright");
        set = parameter(effect, kOfxParamTypeDouble2D, "point", "Point");
        put(set, kOfxParamPropDoubleType, kOfxParamDoubleTypeXYAbsolute);
        put(set, kOfxParamPropDefaultCoordinateSystem, kOfxParamCoordinatesNormalised);
        put(set, kOfxParamPropDefault, 0.25, 0);
        put(set, kOfxParamPropDefault, 0.75, 1);
        set = parameter(effect, kOfxParamTypeRGBA, "colour", "Color");
        for (int index = 0; index < 4; ++index) put(set, kOfxParamPropDefault, 0.25 * index, index);
        set = parameter(effect, kOfxParamTypeChoice, "mode", "Mode");
        for (int index = 0; index < 3; ++index) put(set, kOfxParamPropChoiceOption, index == 0 ? "Gain" : index == 1 ? "Time" : "Words", index);
        parameter(effect, kOfxParamTypeBoolean, "off", "Off");
        put(parameter(effect, kOfxParamTypeInteger, "count", "Count"), kOfxParamPropDefault, 7);
        put(parameter(effect, kOfxParamTypeString, "title", "Title"), kOfxParamPropDefault, "first");
        set = parameter(effect, kOfxParamTypeString, "notes", "Notes");
        put(set, kOfxParamPropStringMode, kOfxParamStringIsMultiLine);
        put(set, kOfxParamPropDefault, "a\\b\nc");
        put(parameter(effect, kOfxParamTypeDouble, "hidden", "Hidden"), kOfxParamPropSecret, 1);
        parameter(effect, kOfxParamTypePushButton, "button", "Button");
        parameter(effect, kOfxParamTypeCustom, "custom", "Custom");
        return kOfxStatOK;
    }
    if (is(action, kOfxActionInstanceChanged)) {
        ++changes;
        return kOfxStatOK;
    }
    if (is(action, kOfxImageEffectActionIsIdentity)) return kOfxStatReplyDefault;
    if (!is(action, kOfxImageEffectActionRender)) return kOfxStatReplyDefault;
    const Render render(in);
    const Picture source(effect, kOfxImageEffectSimpleSourceClipName, render.time);
    const Picture output(effect, kOfxImageEffectOutputClipName, render.time);
    double factor = 0.0;
    double point[2] = {};
    double colour[4] = {};
    int mode = 0;
    int off = 0;
    int count = 0;
    char* title = nullptr;
    char* notes = nullptr;
    parameters->paramGetValueAtTime(handleOf(effect, "gain"), render.time, &factor);
    parameters->paramGetValue(handleOf(effect, "point"), &point[0], &point[1]);
    parameters->paramGetValue(handleOf(effect, "colour"), &colour[0], &colour[1], &colour[2], &colour[3]);
    parameters->paramGetValue(handleOf(effect, "mode"), &mode);
    parameters->paramGetValue(handleOf(effect, "off"), &off);
    parameters->paramGetValue(handleOf(effect, "count"), &count);
    parameters->paramGetValue(handleOf(effect, "title"), &title);
    parameters->paramGetValue(handleOf(effect, "notes"), &notes);
    if (!source.data || !output.data) return kOfxStatFailed;
    const bool words = title && notes && std::string(title) == "changed" && std::string(notes) == "x\ny" && count == 9;
    const int markX = static_cast<int>(std::floor(point[0] * render.scale));
    const int markY = static_cast<int>(std::floor(point[1] * render.scale));
    for (int y = render.window[1]; y < render.window[3]; ++y) {
        const float* from = source.row<float>(y);
        float* to = output.row<float>(y);
        for (int x = render.window[0]; x < render.window[2]; ++x) {
            for (int channel = 0; channel < 4; ++channel) {
                float value = from[x * 4 + channel];
                if (channel < 3 && !off) {
                    value = mode == 0 ? value * static_cast<float>(factor) : mode == 1 ? static_cast<float>(render.time) : words ? 1.0F : 0.0F;
                }
                to[x * 4 + channel] = x == markX && y == markY ? static_cast<float>(colour[channel]) : value;
            }
        }
    }
    return kOfxStatOK;
}

// 8 bits only, and it says its output is premultiplied.
OfxStatus bytes(const char* action, const void* handle, OfxPropertySetHandle in, OfxPropertySetHandle out) {
    auto effect = static_cast<OfxImageEffectHandle>(const_cast<void*>(handle));
    if (is(action, kOfxActionLoad)) return load();
    if (is(action, kOfxActionDescribe)) return describe(effect, "Test Bytes", kOfxImageEffectContextFilter, kOfxBitDepthByte, false);
    if (is(action, kOfxImageEffectActionDescribeInContext)) {
        clip(effect, kOfxImageEffectSimpleSourceClipName);
        clip(effect, kOfxImageEffectOutputClipName);
        return kOfxStatOK;
    }
    if (is(action, kOfxImageEffectActionGetClipPreferences)) {
        put(out, kOfxImageEffectPropPreMultiplication, kOfxImagePreMultiplied);
        return kOfxStatOK;
    }
    if (is(action, kOfxImageEffectActionGetRegionOfDefinition)) { // the left half
        double size[2] = {};
        OfxPropertySetHandle set = nullptr;
        effects->getPropertySet(effect, &set);
        properties->propGetDoubleN(set, kOfxImageEffectPropProjectSize, 2, size);
        const double region[4] = {0.0, 0.0, size[0] / 2.0, size[1]};
        properties->propSetDoubleN(out, kOfxImageEffectPropRegionOfDefinition, 4, region);
        return kOfxStatOK;
    }
    if (!is(action, kOfxImageEffectActionRender)) return kOfxStatReplyDefault;
    const Render render(in);
    const Picture source(effect, kOfxImageEffectSimpleSourceClipName, render.time);
    const Picture output(effect, kOfxImageEffectOutputClipName, render.time);
    for (int y = render.window[1]; y < render.window[3]; ++y) {
        const auto* from = source.row<unsigned char>(y);
        auto* to = output.row<unsigned char>(y);
        for (int x = render.window[0]; x < render.window[2]; ++x) {
            for (int channel = 0; channel < 3; ++channel) {
                to[x * 4 + channel] = static_cast<unsigned char>(from[x * 4 + channel] * from[x * 4 + 3] / 255);
            }
            to[x * 4 + 3] = from[x * 4 + 3];
        }
    }
    return kOfxStatOK;
}

// A over B where the mask is; also tries out the other suites.
OfxStatus mix(const char* action, const void* handle, OfxPropertySetHandle in, OfxPropertySetHandle) {
    auto effect = static_cast<OfxImageEffectHandle>(const_cast<void*>(handle));
    if (is(action, kOfxActionLoad)) return load();
    if (is(action, kOfxActionDescribe)) return describe(effect, "Test Mix", kOfxImageEffectContextGeneral, kOfxBitDepthFloat, false);
    if (is(action, kOfxImageEffectActionDescribeInContext)) {
        clip(effect, "B");
        clip(effect, "A", true);
        clip(effect, "Matte", true, true);
        clip(effect, kOfxImageEffectOutputClipName);
        return kOfxStatOK;
    }
    if (!is(action, kOfxImageEffectActionRender)) return kOfxStatReplyDefault;
    const Render render(in);
    const Picture b(effect, "B", render.time);
    const Picture a(effect, "A", render.time);
    const Picture matte(effect, "Matte", render.time);
    const Picture output(effect, kOfxImageEffectOutputClipName, render.time);
    void* block = nullptr;
    if (memory->memoryAlloc(nullptr, 1000, &block) != kOfxStatOK || reinterpret_cast<std::uintptr_t>(block) % 16 != 0 || memory->memoryFree(block) != kOfxStatOK) {
        return kOfxStatErrMemory;
    }
    int nothing = 0;
    if (properties->propGetInt(in, "NoSuchProperty", 0, &nothing) != kOfxStatErrUnknown || properties->propGetInt(in, kOfxImageEffectPropRenderWindow, 9, &nothing) != kOfxStatErrBadIndex) {
        return kOfxStatErrValue;
    }
    struct Shared {
        const Render& render;
        const Picture& a;
        const Picture& b;
        const Picture& matte;
        const Picture& output;
        OfxMutexHandle mutex;
        int rows;
    } shared{render, a, b, matte, output, nullptr, 0};
    threads->mutexCreate(&shared.mutex, 0);
    const OfxStatus status = threads->multiThread([](unsigned int index, unsigned int count, void* data) {
        auto& s = *static_cast<Shared*>(data);
        int rows = 0;
        for (int y = s.render.window[1] + static_cast<int>(index); y < s.render.window[3]; y += static_cast<int>(count), ++rows) {
            for (int x = s.render.window[0]; x < s.render.window[2]; ++x) {
                const float amount = !s.a.data ? 0.0F : s.matte.data ? s.matte.row<float>(y)[x] : 1.0F;
                for (int channel = 0; channel < 4; ++channel) {
                    const float below = s.b.row<float>(y)[x * 4 + channel];
                    const float above = s.a.data ? s.a.row<float>(y)[x * 4 + channel] : 0.0F;
                    s.output.row<float>(y)[x * 4 + channel] = below + (above - below) * amount;
                }
            }
        }
        unsigned int own = 99999;
        threads->multiThreadIndex(&own);
        threads->mutexLock(s.mutex);
        s.rows += own == index && threads->multiThreadIsSpawnedThread() ? rows : 0;
        threads->mutexUnLock(s.mutex);
    }, 5, &shared);
    threads->mutexDestroy(shared.mutex);
    return status == kOfxStatOK && shared.rows == render.window[3] - render.window[1] ? kOfxStatOK : kOfxStatFailed;
}

// Fails and says why.
OfxStatus fails(const char* action, const void* handle, OfxPropertySetHandle, OfxPropertySetHandle) {
    auto effect = static_cast<OfxImageEffectHandle>(const_cast<void*>(handle));
    if (is(action, kOfxActionLoad)) return load();
    if (is(action, kOfxActionDescribe)) return describe(effect, "Test Failure", kOfxImageEffectContextGenerator, kOfxBitDepthFloat, false);
    if (is(action, kOfxImageEffectActionDescribeInContext)) {
        clip(effect, kOfxImageEffectOutputClipName);
        return kOfxStatOK;
    }
    if (is(action, kOfxImageEffectActionRender)) {
        messages->message(effect, kOfxMessageError, "id", "No licence for %s", "tests");
        return kOfxStatFailed;
    }
    return kOfxStatReplyDefault;
}

// A generator that takes its time.
OfxStatus slow(const char* action, const void* handle, OfxPropertySetHandle in, OfxPropertySetHandle) {
    auto effect = static_cast<OfxImageEffectHandle>(const_cast<void*>(handle));
    if (is(action, kOfxActionLoad)) return load();
    if (is(action, kOfxActionDescribe)) return describe(effect, "Test Slow", kOfxImageEffectContextGenerator, kOfxBitDepthFloat, false);
    if (is(action, kOfxImageEffectActionDescribeInContext)) {
        clip(effect, kOfxImageEffectOutputClipName);
        return kOfxStatOK;
    }
    if (!is(action, kOfxImageEffectActionRender)) return kOfxStatReplyDefault;
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    const Render render(in);
    const Picture output(effect, kOfxImageEffectOutputClipName, render.time);
    for (int y = render.window[1]; y < render.window[3]; ++y) {
        for (int x = render.window[0] * 4; x < render.window[2] * 4; ++x) {
            output.row<float>(y)[x] = static_cast<float>(render.time);
        }
    }
    return kOfxStatOK;
}

// Red, green and blue of the frames `reach` before, at and after its own.
OfxStatus temporal(const char* action, const void* handle, OfxPropertySetHandle in, OfxPropertySetHandle out) {
    auto effect = static_cast<OfxImageEffectHandle>(const_cast<void*>(handle));
    if (is(action, kOfxActionLoad)) return load();
    if (is(action, kOfxActionDescribe)) {
        describe(effect, "Test Temporal", kOfxImageEffectContextFilter, kOfxBitDepthFloat, false);
        OfxPropertySetHandle set = nullptr;
        effects->getPropertySet(effect, &set);
        put(set, kOfxImageEffectPropTemporalClipAccess, 1);
        return kOfxStatOK;
    }
    if (is(action, kOfxImageEffectActionDescribeInContext)) {
        clip(effect, kOfxImageEffectSimpleSourceClipName);
        clip(effect, kOfxImageEffectOutputClipName);
        put(parameter(effect, kOfxParamTypeInteger, "reach", "Reach"), kOfxParamPropDefault, 1);
        return kOfxStatOK;
    }
    double time = 0.0;
    int reach = 0;
    if (is(action, kOfxImageEffectActionGetFramesNeeded)) {
        properties->propGetDouble(in, kOfxPropTime, 0, &time);
        parameters->paramGetValue(handleOf(effect, "reach"), &reach);
        const double range[2] = {time - reach, time + reach};
        properties->propSetDoubleN(out, "OfxImageClipPropFrameRange_Source", 2, range);
        return kOfxStatOK;
    }
    if (!is(action, kOfxImageEffectActionRender)) return kOfxStatReplyDefault;
    const Render render(in);
    parameters->paramGetValue(handleOf(effect, "reach"), &reach);
    const Picture before(effect, kOfxImageEffectSimpleSourceClipName, render.time - reach);
    const Picture now(effect, kOfxImageEffectSimpleSourceClipName, render.time);
    const Picture after(effect, kOfxImageEffectSimpleSourceClipName, render.time + reach);
    const Picture beyond(effect, kOfxImageEffectSimpleSourceClipName, render.time + reach + 5);
    const Picture output(effect, kOfxImageEffectOutputClipName, render.time);
    if (!before.data || !now.data || !after.data || beyond.data) return kOfxStatFailed;
    for (int y = render.window[1]; y < render.window[3]; ++y) {
        for (int x = render.window[0]; x < render.window[2]; ++x) {
            float* to = output.row<float>(y) + x * 4;
            to[0] = before.row<float>(y)[x * 4];
            to[1] = now.row<float>(y)[x * 4];
            to[2] = after.row<float>(y)[x * 4];
            to[3] = 1.0F;
        }
    }
    return kOfxStatOK;
}

OfxPlugin plugins[] = {
    {kOfxImageEffectPluginApi, 1, "test.gain", 1, 3, setHost, gain},       {kOfxImageEffectPluginApi, 1, "test.bytes", 1, 0, setHost, bytes},
    {kOfxImageEffectPluginApi, 1, "test.mix", 2, 0, setHost, mix},         {kOfxImageEffectPluginApi, 1, "test.failure", 1, 0, setHost, fails},
    {kOfxImageEffectPluginApi, 1, "test.slow", 1, 0, setHost, slow},       {kOfxImageEffectPluginApi, 1, "test.temporal", 1, 0, setHost, temporal},
};

} // namespace

#ifdef FX_TEST_CRASHES
OfxExport OfxPlugin* OfxGetPlugin(int) { std::abort(); }
#else
OfxExport OfxPlugin* OfxGetPlugin(int index) { return index >= 0 && index < static_cast<int>(sizeof(plugins) / sizeof(plugins[0])) ? &plugins[index] : nullptr; }
#endif
OfxExport int OfxGetNumberOfPlugins() { return static_cast<int>(sizeof(plugins) / sizeof(plugins[0])); }
