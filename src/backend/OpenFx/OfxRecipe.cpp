#include "OfxRecipe.h"

#include "backend/Scene3D/Model/Hash64.h"

void OfxRecipe::finalize() {
    Hasher64 hasher;
    hasher.addArray(std::vector<char>(plugin->id.begin(), plugin->id.end()));
    hasher.add(plugin->major);
    hasher.add(plugin->minor);
    hasher.addArray(values);
    for (const std::string& text : texts) {
        hasher.addArray(std::vector<char>(text.begin(), text.end()));
    }
    for (const ScenePictureSource& picture : pictures) {
        hasher.add(picture.identity);
    }
    hasher.addArray(clips);
    for (const OfxFrameInput& other : others) {
        hasher.add(other.clip);
        hasher.add(other.offset);
        hasher.add(other.row);
    }
    for (const double number : {frame, first, frames, rate, width, height}) {
        hasher.add(number);
    }
    hash = hasher.value();
}
