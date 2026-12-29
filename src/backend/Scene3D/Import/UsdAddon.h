#pragma once

class SceneImporter;

// What the program and its USD add-on agree on (UsdAddon.cpp, src/addons/usd).
// Both are built with the same compiler and share its runtime. Raise the
// version when SceneImporter, SceneImportResult or the types in them change:
// the add-on answers null to another one.
constexpr int UsdAddonVersion = 1;
constexpr const char* UsdAddonEntryName = "yosuUsdImporter";
using UsdAddonEntry = const SceneImporter* (*)(int version);
