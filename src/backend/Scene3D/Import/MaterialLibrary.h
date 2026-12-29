#pragma once

#include "backend/Scene3D/Model/Scene3D.h"

#include <filesystem>
#include <string>
#include <unordered_map>
#include <vector>

// The materials of Wavefront files (.mtl): colours, the PBR extension (Pr, Pm, norm) and
// what comes closest to it of the older values (Ns, d / Tr, map_Bump). A picture takes
// the place of the value it belongs to.
class MaterialLibrary final {
public:
    // Reads `path` on top of what is there; its pictures are looked for beside it and
    // added to `scene`. False: it cannot be read.
    bool read(const std::filesystem::path& path, Scene3D* scene);
    // Null: not known.
    const SurfaceMaterial* find(const std::string& name) const;
    // Every file that was read or is named.
    const std::vector<std::filesystem::path>& files() const noexcept { return files_; }

private:
    std::unordered_map<std::string, SurfaceMaterial> materials_;
    std::vector<std::filesystem::path> files_;
};
