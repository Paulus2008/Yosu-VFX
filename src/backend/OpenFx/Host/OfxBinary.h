#pragma once

#include "third_party/openfx/ofxCore.h"

#include <QString>

#include <memory>
#include <vector>

// The library of a plugin, loaded once for the program and kept to its end: many do
// not survive being unloaded.
class OfxBinary final {
public:
    // Null with `error`. Any thread.
    static std::shared_ptr<OfxBinary> load(const QString& file, QString* error);

    const std::vector<OfxPlugin*>& plugins() const noexcept { return plugins_; }
    // The one with this name, set up and told to load.
    OfxPlugin* start(const std::string& id, int major, QString* error);

private:
    std::vector<OfxPlugin*> plugins_;
    std::vector<OfxPlugin*> started_;
};
