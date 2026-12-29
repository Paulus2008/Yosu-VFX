#pragma once

#include "CoordinateConvention.h"

#include "backend/Scene3D/Model/Scene3D.h"

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

// What an import is told besides the file.
struct SceneImportOptions {
    // Convention of files without metadata (OBJ); formats that carry their
    // own (USD stage metadata, FBX axis system) ignore it unless
    // `overrideFileConvention` is set.
    CoordinateConvention assumed;
    bool overrideFileConvention = false;
    // Normals for meshes without them (else the renderer shades flat towards
    // the eye): smooth up to `normalCreaseDegrees`, hard edges beyond.
    bool computeMissingNormals = true;
    float normalCreaseDegrees = DefaultNormalCrease;
    int take = 0; // of a file with several (FBX), from 1; 0 = the active one
};

// What moves in a file: its scene at a time code. Sampled between the time
// samples too (motion vectors, retimed clips). Immutable and thread-safe.
class SceneAnimation {
public:
    virtual ~SceneAnimation() = default;
    // The time codes the samples cover; before and after it stands still.
    virtual double first() const noexcept = 0;
    virtual double last() const noexcept = 0;
    // The tables of the imported scene with the values of that time. Meshes
    // that keep their shape are the same objects at every time; the vertices of
    // the others correspond one to one between times.
    virtual Scene3D sceneAt(double timeCode) const = 0;
};

struct SceneImportResult {
    Scene3D scene;                    // internal convention, names unique
    std::shared_ptr<const SceneAnimation> animation; // null: nothing moves
    CoordinateConvention source;      // what the file used (diagnostics)
    std::vector<std::filesystem::path> files; // it was made of besides the file itself
    std::vector<std::string> warnings;
    std::string error;                // non-empty = failed, scene empty

    bool ok() const noexcept { return error.empty(); }
};

// One file format. Importers are stateless and thread-safe: the asset
// cache may import on a worker thread.
class SceneImporter {
public:
    virtual ~SceneImporter() = default;
    virtual std::string name() const = 0;
    // Lower-case extensions without dot ("obj").
    virtual std::vector<std::string> extensions() const = 0;
    // False if the format is known but this build cannot read it (library
    // not built in); import() then fails with the reason.
    virtual bool available() const { return true; }
    virtual SceneImportResult import(const std::filesystem::path& path,
                                     const SceneImportOptions& options) const = 0;
};

// All formats of this build, chosen by extension. Process-wide, immutable.
class SceneImporterRegistry final {
public:
    static const SceneImporterRegistry& instance();

    const SceneImporter* forPath(const std::filesystem::path& path) const;
    const std::vector<std::unique_ptr<const SceneImporter>>& importers() const noexcept {
        return importers_;
    }
    // Imports with the matching importer; an error result for unknown or
    // unavailable formats.
    SceneImportResult import(const std::filesystem::path& path,
                             const SceneImportOptions& options) const;

private:
    SceneImporterRegistry();
    std::vector<std::unique_ptr<const SceneImporter>> importers_;
};

// Factories of the format modules (each in its own source file).
std::unique_ptr<const SceneImporter> createObjImporter();
std::unique_ptr<const SceneImporter> createUsdImporter(); // OpenUSD, from its add-on (UsdAddon.cpp)
std::unique_ptr<const SceneImporter> createFbxImporter(); // FBX (FX_WITH_UFBX)
