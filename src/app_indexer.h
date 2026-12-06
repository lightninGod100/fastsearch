#pragma once

#include "types.h"
#include <vector>

namespace fs_app {

// Discovers all installed apps across:
//   1. MSIX / Store packages (AppxManifest.xml: PackageName, FamilyName, Publisher, DisplayName, Exe)
//   2. shell:AppsFolder (all registered Windows Start & UWP apps with real AUMIDs)
//   3. User & Common Start Menu .lnk shortcuts (with PE GUI vs CLI inspection)
//   4. App Paths registry & %LOCALAPPDATA%\Programs portable binaries (PE GUI vs CLI)
// Returns deduplicated, rich IndexedItems where real desktop apps outrank CLI shims.
std::vector<IndexedItem> indexInstalledApps();

} // namespace fs_app
