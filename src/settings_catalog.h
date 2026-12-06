#pragma once

#include "types.h"
#include <vector>

namespace fs_app {

// Returns a curated catalog of Windows Settings (ms-settings:) and classic
// Windows Control Panel / Admin tools with rich search keywords.
std::vector<IndexedItem> buildSettingsCatalog();

} // namespace fs_app
