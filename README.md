<p align="center">
  <img src="assets/icon.svg" width="76" height="76" alt="FastSearch icon">
</p>

<h1 align="center">FastSearch</h1>

<p align="center">
  <strong>A 1.48 MB native C++20 / Win32 local search launcher bringing Windows 7 speed and predictability back to Windows 11.</strong>
</p>

<p align="center">
  <img src="https://img.shields.io/badge/C%2B%2B-20-00599C?style=flat-square&logo=cplusplus" alt="C++20">
  <img src="https://img.shields.io/badge/Platform-Windows%2010%2F11%20Win32-0078D6?style=flat-square&logo=windows" alt="Windows Win32">
  <img src="https://img.shields.io/badge/Binary-1.48%20MB-2ea44f?style=flat-square" alt="1.48 MB">
  <img src="https://img.shields.io/badge/Network%20Calls-0%20(100%25%20Local)-brightgreen?style=flat-square" alt="100% Local">
  <img src="https://img.shields.io/badge/License-MIT-blue?style=flat-square" alt="MIT License">
</p>

---

## Why FastSearch?

Windows 10/11 Start Search replaced Windows 7's instant local launcher with a WebView2/Bing-backed interface and a sluggish background indexer (`WSearch`). In practice, that causes four daily failures:

1. **Missing MSIX / Store apps:** Windows Search only indexes `VisualElements.DisplayName`. For example, OpenAI's desktop app registers `PackageName = OpenAI.Codex` with `DisplayName = ChatGPT` — so typing `codex` misses the desktop app completely and launches a broken CLI `codex.exe` console shim instead.
2. **Sluggish, inconsistent latency:** Queries spike past 200–800 ms, and async Bing/cloud responses shift results right as you hit `Enter`.
3. **Slow file freshness:** Newly downloaded or renamed files take 10–20 seconds to appear in Windows Search — and files in folders like `AppData\Local\Programs` or dev repos often never appear at all.
4. **Heavy background overhead:** `SearchHost.exe` + `SearchIndexer.exe` consume ~139 MB+ of private RAM even before Edge WebView2 web search bursts.

**FastSearch** solves this directly using Win32 internals — zero Electron, zero browser runtime, zero network calls.

---

## Benchmarks (FastSearch vs. Windows 11 Search)

Measured apples-to-apples on real hardware (**AMD Ryzen 5 3550H**, 8 logical cores, 7.4 GB RAM, Windows 11 `10.0.26300`) across **207,792 indexed files & folders**, **281 apps**, and **50 settings/control panel items**.  
Full methodology, per-query tables, and raw JSON are in **[`BENCHMARKS.md`](BENCHMARKS.md)** and [`benchmarks/results.json`](benchmarks/results.json).

### 1. End-to-End Comparison

| Metric | Windows 11 Search | **FastSearch** | Improvement |
|---|---:|---:|---:|
| **Query Latency — p50** *(200 queries)* | `107.3 ms` | **`6.5 ms`** | **16.6× faster** |
| **Query Latency — p95** | `218.0 ms` | **`18.4 ms`** | **11.9× faster** |
| **Query Latency — p99** | `811.2 ms` | **`19.7 ms`** | **41.2× faster** |
| **Unindexed Disk Walk** *(3 user folders only)* | `25,997 ms` (26.0 s) | **`6.5 ms`** | **~4,000× faster** |
| **New Download → Searchable (`Downloads\`)** | `11,168 ms` (11.2 s) | **`46.7 ms`** | **239× faster** |
| **File Rename → Updated (`Desktop\`)** | `19,563 ms` (19.6 s) | **`67.4 ms`** | **290× faster** |
| **File Delete → Removed (`Downloads\`)** | `5,025 ms` (5.0 s) | **`17.2 ms`** | **292× faster** |
| **Unindexed App Folder (`AppData\Local\Programs\`)** | Never indexed (`> 15 s`) | **`17.3 ms`** | **Tracked live** |
| **Cold Start (207,793 entries)** | Background `WSearch` | **`30.6 ms`** *(17.3 MB `index.bin`)* | **39.6× vs fresh scan** |
| **Private Memory Footprint** | `138.7 MB` *(SearchHost + Indexer)* | **`70.5 MB`** *(0.032% idle CPU)* | **49% less RAM** |
| **Top-1 Relevance** *(24 ground-truth queries)* | `10 / 24` (`41.7%`) | **`22 / 24` (`91.7%`)** | **+50.0 pts** |
| **Network Requests per Keystroke** | Bing + WebView2 | **`0`** | **100% local** |

### 2. Data-Structure Ablation: Contiguous Flat Arena vs. Naive `std::vector<std::wstring>`

To isolate the impact of our memory layout, we benchmarked the exact same **207,792 filenames**, **same scoring function**, and **same 200 queries** on both layouts inside `FastSearchCLI.exe`:

| Memory Layout | Index Heap RAM | Mean | p50 | p95 | p99 | Max |
|---|---:|---:|---:|---:|---:|---:|
| Naive `std::vector<NaiveFile>` *(per-file heap strings)* | `56.2 MB` | `11.80 ms` | `8.07 ms` | `25.53 ms` | `33.67 ms` | `59.53 ms` |
| **Flat Contiguous Arena (`FlatEntry[]` + `nameLowerArena`)** | **`34.2 MB`** | **`8.60 ms`** | **`6.24 ms`** | **`18.19 ms`** | **`19.45 ms`** | **`22.28 ms`** |
| **Improvement from layout alone** | **-39.2% RAM** | **-27.1%** | **-22.6%** | **-28.8%** | **-42.2%** | **-62.6%** |

### 3. Real Query Spot-Check ("The Codex Test")

| Query | Windows 11 Search Top-1 | **FastSearch Top-1** |
|---|---|---|
| `codex` | `OpenAI.Codex_2p2nqsd0c76g0` *(raw folder / CLI shim)* | **ChatGPT** `[App]` *(OpenAI.Codex · Desktop App)* · `7.8 ms` |
| `vsc` | `.vscode` *(hidden folder)* | **Visual Studio Code** `[App]` · `5.6 ms` |
| `env` | `api-ms-win-core-processenvironment...dll` | **Edit System Environment Variables** `[Control]` · `7.0 ms` |
| `display` | `display_priority.j2` *(random template file)* | **Display Settings** `[Setting]` · `6.2 ms` |
| `tm` | `aboutme.png` *(563 ms)* | **Task Manager** `[App]` · `6.4 ms` |
| `pe_inspector` | `(none)` | **`pe_inspector.h`** `[.h]` · `17.8 ms` |

> **Reproduce on your own machine:**
> ```powershell
> .\benchmarks\run_benchmarks.ps1
> ```

---

## Architecture & Windows Internals

```mermaid
flowchart LR
    subgraph Startup["Instant Startup (~31 ms)"]
        Cache["index.bin (17 MB binary snapshot)"] --> Arena
    end

    subgraph Indexers["Local Indexers & Live Watchers"]
        MSIX["shell:AppsFolder + AppxManifest.xml\n+ Start Menu .lnk + App Paths"] --> PE["PE Header Inspector\n(GUI vs CUI Subsystem)"]
        PE --> Engine
        Settings["Settings & Control Panel\n(ms-settings:, .cpl, .msc)"] --> Engine
        MFT["NTFS MFT (Admin)\nor Parallel FindFirstFileExW"] --> Arena["Flat Contiguous Arena\n(12B FlatEntry + nameLowerArena)"]
        RDC["ReadDirectoryChangesW\n(0.03% idle CPU)"] --> Arena
        AppWatch["Start Menu + MSIX Registry\nInstall Watcher"] --> MSIX
    end

    Arena --> Engine["Deterministic Scorer + Local Frecency\n(p50: 6.5 ms, 0 network calls)"]
    Engine --> UI["Win32 / GDI+ Double-Buffered Popup\n+ DWM Rounded Corners + System Tray"]
    UI --> Launch["Smart Launcher\n(AUMID / ShellExecuteEx / wt.exe CLI)"]
```

| Module | What it does under the hood |
|---|---|
| [`src/pe_inspector.cpp`](src/pe_inspector.cpp) | Parses raw Windows PE headers (`IMAGE_DOS_HEADER` → `IMAGE_NT_HEADERS` → `OptionalHeader.Subsystem`) in microseconds to separate GUI desktop apps (`Subsystem = 2`) from CLI executables (`Subsystem = 3`). |
| [`src/app_indexer.cpp`](src/app_indexer.cpp) | Combines `SHGetKnownFolderItem(FOLDERID_AppsFolder)` (`IShellItem2` + `PKEY_AppUserModel_ID`), MSIX `AppxManifest.xml` (`PackageName`, `Publisher`, `DisplayName`, `SHLoadIndirectString`), Start Menu `.lnk` (`IShellLinkW`), `App Paths`, and `%LOCALAPPDATA%\Programs`. |
| [`src/file_indexer.cpp`](src/file_indexer.cpp) | Stores all filenames in a contiguous flat arena (`FlatEntry` + `nameLowerArena`) for L2/L3 cache-friendly scans. Supports **NTFS MFT** (`FSCTL_ENUM_USN_DATA`) when elevated, parallel `FindFirstFileExW` (`FIND_FIRST_EX_LARGE_FETCH`) for standard users, atomic binary disk caching (`index.bin`), and live `ReadDirectoryChangesW` updates with tombstone deletes. |
| [`src/search_engine.cpp`](src/search_engine.cpp) & [`src/frecency.cpp`](src/frecency.cpp) | Deterministic local ranking (exact, prefix, token/package alias, acronym, tight fuzzy, GUI-over-CLI boost) + time-decayed local frecency persisted in `%LOCALAPPDATA%\FastSearch\frecency.tsv` + live Start Menu / MSIX install watcher (`RegNotifyChangeKeyValue`). |
| [`src/launcher.cpp`](src/launcher.cpp) | Launches MSIX apps via `shell:AppsFolder\<AUMID>`, runs CLI binaries inside a persistent Windows Terminal (`wt.exe`) / `cmd /k` window instead of flashing and closing, and supports Run as Admin, Open Containing Folder, and Copy Path. |
| [`src/ui_window.cpp`](src/ui_window.cpp) & [`src/icon_cache.cpp`](src/icon_cache.cpp) | DPI-aware double-buffered Win32/GDI+ popup with DWM rounded corners, custom embedded taskbar/tray icon (`AppUserModelID` + click-to-toggle with bounce guard), Start-aligned positioning (`TaskbarAl`), and native icon extraction (`IShellItemImageFactory` + `SHGetFileInfoW`). |

---

## Honest Scope & Trade-offs

FastSearch is intentionally scoped to the **95% launcher workflow** (apps, settings, and filenames):
- Unlike Windows Search (`WSearch`), FastSearch does **not** perform full-text content indexing inside PDFs/Word documents/emails or multi-user enterprise NTFS ACL trimming — that deliberate trade-off is what enables 6.5 ms latency, 30.6 ms cold starts, and a 1.48 MB binary.
- Our own 24-query benchmark also surfaced two real ranking edge cases (`uninstall` and `sound` ranked matching desktop apps slightly above the corresponding Settings items due to the flat GUI-app boost), documented candidly in [`BENCHMARKS.md`](BENCHMARKS.md).

---

## Controls & Taskbar Pinning

Pin `build\FastSearch.exe` to your Windows 11 Taskbar and drag it next to the **Start** button for one-click Start-like toggling (and automatic **`Win + 1`** if it's your 1st pinned icon).

| Shortcut | Action |
|---|---|
| **Pinned Taskbar Icon / `Win + 1`** | Toggle FastSearch open/close right above the Start button |
| **`Alt + Q`** | Global hotkey (switchable in Tray menu to `Alt+\``, `Win+\``, `Alt+Space`, `Ctrl+Space`, or `Ctrl+Alt+Space`) |
| **`Enter`** | Launch selected item (CLI binaries open in a persistent terminal) |
| **`Ctrl + Enter`** | Open containing folder in File Explorer |
| **`Shift + Enter`** | Run selected app as Administrator |
| **`Ctrl + C`** | Copy full path of selected item |
| **`Tab` / `Shift + Tab`** | Cycle filters (`All` / `Apps` / `Settings` / `Files`) |
| **`a:` / `s:` / `f:`** | Prefix filters (e.g., `f: resume`, `s: wifi`, `a: codex`) |
| **Right-click row** | Context menu (Open, Admin, Terminal, Open Folder, Copy Path) |
| **Right-click Tray icon** | Popup Position (`Match Start`, `Bottom-Left`, `Center`), Global Hotkey, Rebuild Index, Start with Windows, Exit |
| **`Esc`** | Clear query, or hide popup |

---

## Build from Source

Requires CMake 3.20+, Ninja (or Make/MSVC), and a C++20 compiler (tested with MinGW-W64 GCC 14.2).

```powershell
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

Run the desktop launcher:
```powershell
.\build\FastSearch.exe
```

Run the CLI query tester & benchmark harness:
```powershell
.\build\FastSearchCLI.exe codex env display fastsearch
.\benchmarks\run_benchmarks.ps1
```
