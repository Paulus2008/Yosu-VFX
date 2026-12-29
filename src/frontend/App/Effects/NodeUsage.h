#pragma once

#include "backend/Effects/Catalog/NodeSearch.h"

// How often the user created each node (QSettings), for the order of the
// node search. Shared by the Effects page and the Composition window.
namespace NodeUsage {

NodeSearch::Usage load();
void count(const QString& effectId);

} // namespace NodeUsage
