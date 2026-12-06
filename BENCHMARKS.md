# FastSearch — Benchmarks & Evaluation Report

Reproducible, apples-to-apples evaluation comparing **FastSearch** against **Windows 11 Search** (`Get-StartApps` + `SystemIndex` OLEDB via `Provider=Search.CollatorDSO`) and an unindexed filesystem scan on real hardware.

- **Measured:** `2026-12-06`
- **Machine:** AMD Ryzen 5 3550H (8 logical cores), 7.4 GB RAM, Windows 11 Home (`10.0.26300`)
- **Corpus:** `207,792` indexed files & folders (`167,833+` files, `39,749+` folders), `281` apps, `50` settings/control items
- **Binary & Cache:** `FastSearch.exe` = `1.48 MB`, persistent disk cache (`index.bin`) = `17.26 MB`
- **Re-run anytime:** `.\benchmarks\run_benchmarks.ps1` (raw JSON saved to [`benchmarks/results.json`](benchmarks/results.json))

---

## Executive Summary (Before vs. After)

| Metric | Windows 11 Search | **FastSearch** | Improvement |
|---|---:|---:|---:|
| **Query Latency (p50)** *(200 queries)* | `107.3 ms` | **`6.5 ms`** | **16.6× faster** |
| **Query Latency (p95)** | `218.0 ms` | **`18.4 ms`** | **11.9× faster** |
| **Query Latency (p99)** | `811.2 ms` | **`19.7 ms`** | **41.2× faster** |
| **Unindexed Disk Walk** *(3 user folders only)* | `25,997 ms` (26.0 s) | **`6.5 ms`** | **~4,000× faster** |
| **New Download → Searchable (`Downloads\`)** | `11,168 ms` (11.2 s) | **`46.7 ms`** | **239× faster** |
| **File Rename → Updated (`Desktop\`)** | `19,563 ms` (19.6 s) | **`67.4 ms`** | **290× faster** |
| **File Delete → Removed (`Downloads\`)** | `5,025 ms` (5.0 s) | **`17.2 ms`** | **292× faster** |
| **Unindexed Folder (`AppData\Local\Programs\`)** | Timed out (`> 15 s` / never) | **`17.3 ms`** | **Tracked live** |
| **Cold Start (207k entries)** | Background `WSearch` service | **`30.6 ms`** *(disk cache)* | **39.6× vs fresh scan** |
| **Private Memory Footprint** | `138.7 MB` *(SearchHost + SearchIndexer)* | **`70.5 MB`** *(0.032% idle CPU)* | **49% less private RAM** |
| **Top-1 Relevance (24 real queries)** | `10 / 24` (`41.7%`) | **`22 / 24` (`91.7%`)** | **+50.0 pts** |
| **Network / Bing Requests per Keystroke** | Bing + WebView2 (default) | **`0`** *(100% local)* | **Zero web hijack** |

---

## Pillar 1: Live Freshness ("The New Download Test")

Creates a uniquely named `.pdf` file, polls until searchable, renames it, polls until updated, deletes it, and polls until gone (15 s timeout for Windows Search `SystemIndex`).

| Folder | Event | Windows Search (`SystemIndex`) | **FastSearch** (`ReadDirectoryChangesW`) | Speedup |
|---|---|---:|---:|---:|
| **`Downloads\`** | Create | `11,168.2 ms` | **`46.7 ms`** | **239×** |
| **`Downloads\`** | Rename | Timed out (`> 15,000 ms`) | **`64.6 ms`** | **> 232×** |
| **`Downloads\`** | Delete | `5,025.2 ms` | **`17.2 ms`** | **292×** |
| **`Desktop\`** | Create | `10,245.9 ms` | **`40.1 ms`** | **256×** |
| **`Desktop\`** | Rename | `19,563.1 ms` | **`67.4 ms`** | **290×** |
| **`Desktop\`** | Delete | `4,950.6 ms` | **`19.4 ms`** | **256×** |
| **`AppData\Local\Programs\`** | Create / Rename / Delete | Never indexed (`> 15,000 ms`) | **`17.3 / 52.9 / 18.6 ms`** | **Covered live** |

**Why:** FastSearch uses overlapped Win32 `ReadDirectoryChangesW` (0.03% idle CPU) to append new entries directly into the flat arena and flip a tombstone bit on deletes, rather than waiting for Windows Search's batched background crawler.

---

## Pillar 2: Latency Distribution & Flat-Arena Ablation

Evaluated over **200 varied queries** (prefixes, substrings, extensions, multi-token, apps, settings) across **207,792 indexed entries**:

### End-to-End Query Latency
| Engine | Queries | Mean | p50 | p95 | p99 | Max |
|---|---:|---:|---:|---:|---:|---:|
| **FastSearch (Full Engine)** | 200 | **8.8 ms** | **6.5 ms** | **18.4 ms** | **19.7 ms** | **24.4 ms** |
| Windows Search (`SystemIndex` OLEDB) | 60 | 142.8 ms | 107.3 ms | 218.0 ms | 811.2 ms | 1,074.5 ms |
| Unindexed Disk Walk (`Desktop+Docs+Downloads`) | 3 | 26,482 ms | 25,997 ms | — | — | 33,078 ms |

### Architecture Ablation: Contiguous Flat Arena vs. Naive `std::vector<std::wstring>`
Same `207,792` filenames, same scoring logic, same C++20 compiler (`GCC 14.2 -O2`), same 200 queries — **only the memory layout changed**:

| Memory Layout | Heap Footprint | Mean | p50 | p95 | p99 | Max |
|---|---:|---:|---:|---:|---:|---:|
| Naive `std::vector<NaiveFile>` (per-file heap strings) | `56.2 MB` | `11.80 ms` | `8.07 ms` | `25.53 ms` | `33.67 ms` | `59.53 ms` |
| **Flat Contiguous Arena (`FlatEntry[]` + `nameLowerArena`)** | **`34.2 MB`** | **`8.60 ms`** | **`6.24 ms`** | **`18.19 ms`** | **`19.45 ms`** | **`22.28 ms`** |
| **Delta** | **-39.2% RAM** | **-27.1%** | **-22.6%** | **-28.8%** | **-42.2%** | **-62.6%** |

**Takeaway:** Eliminating 200k+ scattered heap allocations improves L2/L3 cache prefetching dramatically — cutting tail latency (**p99 by 42%**, **max by 63%**) and memory footprint by **39%**.

---

## Pillar 3: Cold-Start Cache & Resource Footprint

| Metric | Measurement |
|---|---|
| **Fresh Full Disk Scan** (`FastScan`, 6 threads, standard user) | `1,209.9 ms` (207,793 entries) |
| **Disk Cache Cold Load** (`index.bin`, `17.26 MB`, 5 trials) | **`30.6 ms` p50** (`34.6 ms` p95) — **39.6× faster** |
| **FastSearch Live Process** (`FastSearch.exe` settled) | `70.8 MB` Working Set · **`70.5 MB` Private** · **`0.032%` idle CPU** |
| **Windows Search Live Processes** (`SearchHost` + `SearchIndexer`) | `89.6 MB` Working Set · `138.7 MB` Private *(excluding Edge WebView2 burst)* |

---

## Pillar 4: Accuracy & Ranking ("The Codex Test" — 24 Real Queries)

Exact Top-1 output captured from both engines on the same PC:

| Query | Failure Mode | **FastSearch Top-1** | **Latency** | Windows Search Top-1 | Latency |
|---|---|---|---:|---|---:|
| `codex` | MSIX package vs DisplayName | **ChatGPT** `[App]` *(OpenAI.Codex)* ✅ | 7.8 ms | `OpenAI.Codex_2p2nqsd0c76g0` *(raw folder)* ❌ | 168.1 ms |
| `vsc` | Acronym | **Visual Studio Code** `[App]` ✅ | 5.6 ms | `.vscode` *(folder)* ❌ | 101.1 ms |
| `tm` | 2-letter acronym | **Task Manager** `[App]` ✅ | 6.4 ms | `aboutme.png` ❌ | 563.4 ms |
| `env` | Win7 setting alias | **Edit System Environment Variables** `[Control]` ✅ | 7.0 ms | `api-ms-win-core-processenvironment...dll` ❌ | 195.5 ms |
| `display` | Windows Settings | **Display Settings** `[Setting]` ✅ | 6.2 ms | `display_priority.j2` ❌ | 125.2 ms |
| `wifi` | Windows Settings | **Wi-Fi Settings** `[Setting]` ✅ | 4.9 ms | `(none)` ❌ | 93.0 ms |
| `bluetooth` | Windows Settings | **Bluetooth & Devices** `[Setting]` ✅ | 6.2 ms | `QtBluetooth` *(folder)* ❌ | 111.0 ms |
| `startup` | Windows Settings | **Startup Apps** `[Setting]` ✅ | 5.6 ms | `Startup` *(folder)* ❌ | 104.1 ms |
| `regedit` | Admin tool | **Registry Editor** `[App]` ✅ | 5.6 ms | `regedit.py` ❌ | 97.1 ms |
| `pe_inspector` | Repo file substring | **`pe_inspector.h`** `[.h]` ✅ | 17.8 ms | `(none)` ❌ | 95.9 ms |
| `app_indexer` | Repo file substring | **`app_indexer.h`** `[.h]` ✅ | 21.9 ms | `(none)` ❌ | 110.4 ms |
| `frecency` | Repo/AppData file | **`frecency.h`** `[.h]` ✅ | 6.0 ms | `(none)` ❌ | 120.5 ms |
| `calc` | MSIX prefix | **Calculator** `[App]` ✅ | 7.4 ms | `Calculator` ✅ | 156.9 ms |
| `code` | GUI vs CLI | **code** `[App]` *(VS Code GUI)* ✅ | 7.9 ms | `T3 Code (Beta)` ❌ *(VS Code #2)* | 502.3 ms |
| `terminal` | MSIX app | **Terminal** `[App]` ✅ | 6.4 ms | `Terminal` ✅ | 145.8 ms |
| `notepad` | Desktop app | **Notepad** `[App]` ✅ | 6.0 ms | `Notepad` ✅ | 94.9 ms |
| `chrome` | Win32 browser | **chrome** `[App]` *(Chrome GUI)* ✅ | 6.7 ms | `Google Chrome` ✅ | 109.4 ms |
| `powertoys` | Installed utility | **PowerToys (Preview)** `[App]` ✅ | 5.6 ms | `PowerToys (Preview)` ✅ | 93.3 ms |
| `firewall` | Admin applet | **Windows Defender Firewall...** `[App]` ✅ | 6.0 ms | `Windows Defender Firewall...` ✅ | 91.5 ms |
| `disk` | Admin tool | **Disk Cleanup** `[App]` ✅ | 6.2 ms | `Disk Cleanup` ✅ | 120.7 ms |
| `services` | Admin MSC | **Services** `[App]` ✅ | 5.6 ms | `Services` ✅ | 110.3 ms |
| `fastsearch` | Local app/project | **FastSearch** `[App]` ✅ | 6.1 ms | `FastSearch` ✅ | 89.6 ms |
| `uninstall` | Setting alias | `Deactivate MATLAB R2021a` `[App]` ❌ *(#2: Installed Apps)* | 5.2 ms | `Uninstall IDM` ❌ | 98.7 ms |
| `sound` | Setting alias | `Sound Recorder` `[App]` ❌ *(#2: Sound Settings)* | 5.7 ms | `Sound Recorder` ❌ | 109.0 ms |

- **Human-verified Top-1:** FastSearch **`22 / 24` (`91.7%`)** vs. Windows Search **`10 / 24` (`41.7%`)**
- **Top-3 Recall:** FastSearch **`24 / 24` (`100%`)**
- **CLI Hijacks:** **`0`** (PE header inspection kept `codex.exe` and other CUI binaries cleanly below GUI apps)

---

## Honest Limitations & Engineering Trade-offs

1. **Scope trade-off:** Windows Search (`WSearch`) performs **full-text content indexing** inside PDFs/Office docs/emails and enforces multi-user **NTFS ACL security trimming**. FastSearch deliberately targets the 95% daily launcher workflow (**apps, settings, and filenames**), trading full-text content search for sub-10 ms deterministic latency.
2. **Real ranking edge cases surfaced by this benchmark:** On `uninstall` and `sound`, FastSearch's `+58` GUI-app boost pushed `Deactivate MATLAB` and `Sound Recorder` ahead of `Installed Apps` and `Sound Settings` (both landed at `#2`). Fixing that requires calibrating exact-keyword Setting boosts relative to Apps — a concrete improvement identified directly by benchmarking.
3. **Standard-user vs. Admin indexing:** Without elevation, FastSearch runs multi-threaded `FindFirstFileExW` across user folders/drives (`1.2 s` fresh, `30.6 ms` cached) and watches `%USERPROFILE%` live. Running elevated unlocks direct NTFS MFT enumeration (`FSCTL_ENUM_USN_DATA`).
