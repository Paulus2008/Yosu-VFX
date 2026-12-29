#pragma once

#include "OfxPlugin.h"
#include "backend/Effects/Catalog/EffectCatalog.h"

#include <memory>
#include <vector>

// The nodes of the plugins that can be used.
std::vector<std::unique_ptr<const EffectDefinition>> ofxNodes(const std::vector<OfxPluginInfo>& plugins);
