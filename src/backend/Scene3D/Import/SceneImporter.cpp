#include "SceneImporter.h"

#include <algorithm>
#include <cctype>

namespace {

std::string lowerExtension(const std::filesystem::path& path) {
    std::string extension = path.extension().u8string();
    if (!extension.empty() && extension.front() == '.') {
        extension.erase(extension.begin());
    }
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return extension;
}

} // namespace

const SceneImporterRegistry& SceneImporterRegistry::instance() {
    static const SceneImporterRegistry registry;
    return registry;
}

SceneImporterRegistry::SceneImporterRegistry() {
    importers_.push_back(createObjImporter());
    importers_.push_back(createUsdImporter());
    importers_.push_back(createFbxImporter());
}

const SceneImporter* SceneImporterRegistry::forPath(const std::filesystem::path& path) const {
    const std::string extension = lowerExtension(path);
    for (const auto& importer : importers_) {
        const auto extensions = importer->extensions();
        if (std::find(extensions.begin(), extensions.end(), extension) != extensions.end()) {
            return importer.get();
        }
    }
    return nullptr;
}

SceneImportResult SceneImporterRegistry::import(const std::filesystem::path& path,
                                                const SceneImportOptions& options) const {
    const SceneImporter* importer = forPath(path);
    if (!importer) {
        SceneImportResult result;
        result.error = "no 3D importer for '" + path.extension().u8string() + "' files";
        return result;
    }
    return importer->import(path, options);
}
