// USD files are read by an add-on: a library of its own (src/addons/usd) that
// holds the importer and OpenUSD. The program is delivered without it and
// loads it from addons/usd beside the executable when the first USD file is
// opened. It stays loaded until the program ends.
#include "SceneImporter.h"
#include "UsdAddon.h"

#include <string>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
#endif

namespace {

std::filesystem::path programFolder() {
#ifdef _WIN32
    std::wstring name(32768, L'\0');
    name.resize(GetModuleFileNameW(nullptr, name.data(), static_cast<DWORD>(name.size())));
    return std::filesystem::path(name).parent_path();
#elif defined(__APPLE__)
    char name[4096];
    std::uint32_t size = sizeof(name);
    return _NSGetExecutablePath(name, &size) == 0 ? std::filesystem::path(name).parent_path() : std::filesystem::path();
#else
    std::error_code none;
    return std::filesystem::read_symlink("/proc/self/exe", none).parent_path();
#endif
}

// The importer of the add-on, which owns it. Null without one that fits this program.
const SceneImporter* addon() {
    static const SceneImporter* const importer = []() -> const SceneImporter* {
        const std::filesystem::path folder = programFolder() / "addons" / "usd";
#ifdef _WIN32
        // What it needs lies beside it (OpenUSD) or beside the program (the rest).
        const HMODULE library = LoadLibraryExW((folder / "yosu_usd.dll").c_str(), nullptr,
                                               LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        const auto entry = library ? reinterpret_cast<UsdAddonEntry>(reinterpret_cast<void*>(GetProcAddress(library, UsdAddonEntryName))) : nullptr;
#else
        void* const library = dlopen((folder / "yosu_usd.so").c_str(), RTLD_NOW | RTLD_LOCAL);
        const auto entry = library ? reinterpret_cast<UsdAddonEntry>(dlsym(library, UsdAddonEntryName)) : nullptr;
#endif
        return entry ? entry(UsdAddonVersion) : nullptr;
    }();
    return importer;
}

class UsdImporterOfAddon final : public SceneImporter {
public:
    std::string name() const override { return "OpenUSD"; }
    std::vector<std::string> extensions() const override { return {"usd", "usda", "usdc", "usdz"}; }
    bool available() const override { return addon() != nullptr; }
    SceneImportResult import(const std::filesystem::path& path, const SceneImportOptions& options) const override {
        if (const SceneImporter* importer = addon()) {
            return importer->import(path, options);
        }
        SceneImportResult result;
        result.error = "USD files need the free USD add-on of this version: unpack YosuVFX-USD-Addon into the program folder and start the program again";
        return result;
    }
};

} // namespace

std::unique_ptr<const SceneImporter> createUsdImporter() { return std::make_unique<UsdImporterOfAddon>(); }
