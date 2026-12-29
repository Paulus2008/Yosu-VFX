#include "MaterialLibrary.h"

#include "TextNumbers.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iterator>

namespace {

struct Picture {
    std::string path;
    float relief = 1.0F;  // -bm
    int channel = -1;     // -imfchan
};

int valuesOf(const std::string& option) { // of the options before a picture's name
    static const std::unordered_map<std::string, int> known{{"-s", 3}, {"-o", 3}, {"-t", 3}, {"-mm", 2}, {"-bm", 1}, {"-blendu", 1}, {"-blendv", 1},
                                                            {"-clamp", 1}, {"-cc", 1}, {"-boost", 1}, {"-texres", 1}, {"-imfchan", 1}, {"-type", 1}};
    const auto found = known.find(option);
    return found == known.end() ? -1 : found->second;
}

bool isNumber(const Cursor& at) {
    Cursor c = at;
    const auto token = c.token();
    const char* p = token.first;
    float value = 0.0F;
    return parseFloat(p, token.second, &value) && p == token.second;
}

Picture pictureOf(Cursor line, const std::filesystem::path& folder) {
    Picture out;
    for (;;) {
        Cursor ahead = line;
        const auto token = ahead.token();
        const std::string option(token.first, token.second);
        const int count = valuesOf(option);
        if (count < 0) {
            break;
        }
        line = ahead;
        for (int i = 0; i < count; ++i) {
            if (count == 3 && i > 0 && !isNumber(line)) { // -s, -o, -t take one to three
                break;
            }
            const auto text = line.token();
            const char* p = text.first;
            if (option == "-bm") {
                parseFloat(p, text.second, &out.relief);
            } else if (option == "-imfchan" && p < text.second) {
                const char* channels = "rgb";
                const char* found = std::strchr(channels, *p);
                out.channel = found && *found ? static_cast<int>(found - channels) : -1;
            }
        }
    }
    std::string name = line.rest(); // may hold spaces
    if (!name.empty()) {
        std::replace(name.begin(), name.end(), '\\', '/');
        const std::filesystem::path path = std::filesystem::u8path(name);
        out.path = (path.is_absolute() ? path : folder / path).lexically_normal().u8string();
    }
    return out;
}

} // namespace

const SurfaceMaterial* MaterialLibrary::find(const std::string& name) const {
    const auto found = materials_.find(name);
    return found == materials_.end() ? nullptr : &found->second;
}

bool MaterialLibrary::read(const std::filesystem::path& path, Scene3D* scene) {
    files_.push_back(path); // watched too if it only comes later
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return false;
    }
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const std::filesystem::path folder = path.parent_path();
    SurfaceMaterial* material = nullptr;
    std::string opacity; // map_d of the material that is read
    float opacityValue = 1.0F;
    const auto finish = [&] {
        if (!material) {
            return;
        }
        if (!opacity.empty()) {
            const std::int32_t base = material->texture(TextureSlot::BaseColor);
            if (base != -1) {
                scene->files[static_cast<std::size_t>(rowOfFile(base))].alpha = opacity;
            } else { // the colour comes from the value
                SceneFile only;
                only.alpha = opacity;
                material->texture(TextureSlot::BaseColor) = scene->addFile(std::move(only));
            }
        }
        if (opacityValue < 1.0F || !opacity.empty()) {
            material->alpha = SurfaceAlpha::Blend;
        }
        material->opacity = opacityValue;
        opacity.clear();
        opacityValue = 1.0F;
    };
    const auto wear = [&](Cursor line, TextureSlot slot, bool data, bool bump) {
        Picture picture = pictureOf(line, folder);
        if (picture.path.empty()) {
            return false;
        }
        files_.push_back(std::filesystem::u8path(picture.path));
        SceneFile file;
        file.path = std::move(picture.path);
        file.data = data;
        file.normals = slot == TextureSlot::Normal;
        file.channel = picture.channel;
        file.relief = bump ? picture.relief : 0.0F;
        material->texture(slot) = scene->addFile(std::move(file));
        return true;
    };
    const char* p = text.data();
    const char* const end = p + text.size();
    while (p < end) {
        const char* lineEnd = static_cast<const char*>(std::memchr(p, '\n', static_cast<std::size_t>(end - p)));
        lineEnd = lineEnd ? lineEnd : end;
        Cursor line{p, lineEnd};
        p = lineEnd + 1;
        const auto token = line.token();
        std::string key(token.first, token.second);
        std::transform(key.begin(), key.end(), key.begin(), [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; });
        if (key == "newmtl") {
            finish();
            material = &materials_[line.rest()];
            *material = SurfaceMaterial();
            continue;
        }
        if (!material) {
            continue;
        }
        std::array<float, 3> v{0.0F, 0.0F, 0.0F};
        int count = 0;
        for (Cursor numbers = line; count < 3; ++count) {
            numbers.skipSpaces();
            if (!parseFloat(numbers.p, numbers.end, &v[static_cast<std::size_t>(count)])) {
                break;
            }
        }
        const std::array<float, 3> color = count == 3 ? v : std::array<float, 3>{v[0], v[0], v[0]};
        if (key == "kd" && count > 0) {
            if (material->texture(TextureSlot::BaseColor) == -1) {
                material->baseColor = color;
            }
        } else if (key == "ke" && count > 0) {
            if (material->texture(TextureSlot::Emission) == -1) {
                material->emission = color;
            }
        } else if (key == "ns" && count > 0) { // Blinn-Phong exponent
            material->roughness = std::clamp(std::pow(2.0F / (std::max(v[0], 0.0F) + 2.0F), 0.25F), 0.0F, 1.0F);
        } else if (key == "pr" && count > 0) {
            material->roughness = std::clamp(v[0], 0.0F, 1.0F);
        } else if (key == "pm" && count > 0) {
            material->metallic = std::clamp(v[0], 0.0F, 1.0F);
        } else if (key == "d" && count > 0) {
            opacityValue = std::clamp(v[0], 0.0F, 1.0F);
        } else if (key == "tr" && count > 0) {
            opacityValue = std::clamp(1.0F - v[0], 0.0F, 1.0F);
        } else if (key == "map_kd") {
            if (wear(line, TextureSlot::BaseColor, false, false)) {
                material->baseColor = {1.0F, 1.0F, 1.0F};
            }
        } else if (key == "map_ke") {
            if (wear(line, TextureSlot::Emission, false, false)) {
                material->emission = {1.0F, 1.0F, 1.0F};
            }
        } else if (key == "map_pr") {
            material->roughness = wear(line, TextureSlot::Roughness, true, false) ? 1.0F : material->roughness;
        } else if (key == "map_pm") {
            material->metallic = wear(line, TextureSlot::Metallic, true, false) ? 1.0F : material->metallic;
        } else if (key == "norm" || key == "map_kn") {
            wear(line, TextureSlot::Normal, true, false);
        } else if (key == "bump" || key == "map_bump") {
            if (material->texture(TextureSlot::Normal) == -1) {
                wear(line, TextureSlot::Normal, true, true);
            }
        } else if (key == "map_d") {
            opacity = pictureOf(line, folder).path;
            if (!opacity.empty()) {
                files_.push_back(std::filesystem::u8path(opacity));
            }
        }
    }
    finish();
    return true;
}
