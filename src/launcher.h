#pragma once

#include "types.h"

namespace fs_app {

// Smart launcher:
// - MSIX apps via shell:AppsFolder\<AUMID>
// - GUI apps, shortcuts, settings, files, folders via ShellExecuteExW
// - CLI binaries cleanly launched in Windows Terminal (or cmd /k) so they never flash & die
bool launchSearchMatch(const SearchMatch& match, bool runAsAdmin = false, bool forceTerminal = false);

// Opens Windows File Explorer highlighting the target file/folder.
bool openContainingFolder(const SearchMatch& match);

// Copies the launch target / path to the Windows clipboard.
bool copyPathToClipboard(const SearchMatch& match);

} // namespace fs_app
