#include "OfxBinary.h"

#include "OfxSuites.h"

#include "third_party/openfx/ofxImageEffect.h"

#include <QCoreApplication>
#include <QDir>

#include <algorithm>
#include <cstring>
#include <map>
#include <mutex>

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace {

QString text(const char* source) { return QCoreApplication::translate("OpenFx", source); }

// Its own libraries are found beside it.
void* open(const QString& file, QString* error) {
#ifdef _WIN32
    const std::wstring path = QDir::toNativeSeparators(file).toStdWString();
    HMODULE library = LoadLibraryExW(path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!library) {
        *error = text("The library cannot be loaded (Windows error %1).").arg(GetLastError());
    }
    return library;
#else
    void* library = dlopen(file.toUtf8().constData(), RTLD_NOW | RTLD_LOCAL);
    if (!library) {
        *error = QString::fromUtf8(dlerror());
    }
    return library;
#endif
}

template <typename Function>
Function symbol(void* library, const char* name) {
#ifdef _WIN32
    return reinterpret_cast<Function>(reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(library), name)));
#else
    return reinterpret_cast<Function>(dlsym(library, name));
#endif
}

std::mutex loading;

} // namespace

std::shared_ptr<OfxBinary> OfxBinary::load(const QString& file, QString* error) {
    static std::map<QString, std::shared_ptr<OfxBinary>> loaded;
    const std::lock_guard<std::mutex> lock(loading);
    if (const auto known = loaded.find(file); known != loaded.end()) {
        return known->second;
    }
    void* library = open(file, error);
    if (!library) {
        return nullptr;
    }
    const auto count = symbol<int (*)()>(library, "OfxGetNumberOfPlugins");
    const auto plugin = symbol<OfxPlugin* (*)(int)>(library, "OfxGetPlugin");
    if (!count || !plugin) {
        *error = text("The library is no OpenFX plugin.");
        return nullptr;
    }
    // Newer ones want to know the host first and may not care for it.
    if (const auto setHost = symbol<OfxStatus (*)(const OfxHost*)>(library, "OfxSetHost"); setHost && setHost(&ofxHost()) == kOfxStatFailed) {
        *error = text("The plugin does not work with this program.");
        return nullptr;
    }
    auto binary = std::make_shared<OfxBinary>();
    const int all = std::clamp(count(), 0, 4096);
    for (int index = 0; index < all; ++index) {
        OfxPlugin* each = plugin(index);
        if (each && each->pluginApi && std::strcmp(each->pluginApi, kOfxImageEffectPluginApi) == 0 && each->pluginIdentifier && each->mainEntry && each->setHost) {
            binary->plugins_.push_back(each);
        }
    }
    loaded.emplace(file, binary);
    return binary;
}

OfxPlugin* OfxBinary::start(const std::string& id, int major, QString* error) {
    const std::lock_guard<std::mutex> lock(loading);
    const auto found = std::find_if(plugins_.begin(), plugins_.end(), [&](const OfxPlugin* each) {
        return id == each->pluginIdentifier && major == static_cast<int>(each->pluginVersionMajor);
    });
    if (found == plugins_.end()) {
        *error = text("The library no longer holds this plugin.");
        return nullptr;
    }
    if (std::find(started_.begin(), started_.end(), *found) != started_.end()) {
        return *found;
    }
    (*found)->setHost(&ofxHost());
    const OfxStatus status = (*found)->mainEntry(kOfxActionLoad, nullptr, nullptr, nullptr);
    if (status != kOfxStatOK && status != kOfxStatReplyDefault) {
        *error = text("The plugin refused to load (%1).").arg(status);
        return nullptr;
    }
    started_.push_back(*found);
    return *found;
}
