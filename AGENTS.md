# AGENTS.md — FastSearch

## Overview
Native C++20 / Win32 Windows 7-style instant local search launcher (Apps, Settings/Control Panel, and Files). Zero web/Bing calls, zero browser/Electron runtime.

## Build & Verify
```powershell
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
.\build\FastSearchCLI.exe codex env display fastsearch
```
- Built with MinGW-W64 GCC 14.2 (`CMake` + `Ninja`). Keep builds warning-free and compatible with both MinGW and MSVC.
- Test engine changes via `FastSearchCLI.exe` before touching UI.
- Do not assume GUI hotkeys can be tested from an isolated background/headless agent desktop; the user should launch `build\FastSearch.exe` on their interactive desktop to verify global hotkeys.

## Key Invariants
- **100% local & deterministic:** Never add network/web calls or async result shifting.
- **MSIX & App discovery (`src/app_indexer.cpp`):** Index `shell:AppsFolder` + MSIX `AppxManifest.xml` (`PackageName`, `Publisher`, `DisplayName`, executable) + Start Menu `.lnk` + `App Paths` + `%LOCALAPPDATA%\Programs`.
- **GUI vs CLI separation (`src/pe_inspector.cpp`, `src/launcher.cpp`):** Always rank GUI desktop / MSIX apps above console CLI binaries; badge CLI tools and launch them inside a persistent terminal (`wt.exe` / `cmd /k`).
- **Fast flat file index (`src/file_indexer.cpp`):** Keep filename storage in contiguous flat arenas; preserve NTFS MFT path (elevated) + parallel `FindFirstFileExW` fallback (standard user) + `ReadDirectoryChangesW` watcher.
- **User preferences:** Persist hotkey & anchor preferences in `%LOCALAPPDATA%\FastSearch\config.ini` and frecency in `frecency.tsv`.
