#include "search_engine.h"
#include "string_utils.h"

#include <windows.h>
#include <objbase.h>
#include <shlobj.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <numeric>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {

static std::string jsonEscape(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    return out;
}

static std::string jstr(std::wstring_view ws) {
    return "\"" + jsonEscape(fs_app::wideToUtf8(ws)) + "\"";
}

static const char* catName(fs_app::ItemCategory c) {
    switch (c) {
        case fs_app::ItemCategory::App: return "app";
        case fs_app::ItemCategory::Setting: return "setting";
        case fs_app::ItemCategory::File: return "file";
        case fs_app::ItemCategory::Folder: return "folder";
    }
    return "unknown";
}

static const char* appKindName(fs_app::AppKind k) {
    switch (k) {
        case fs_app::AppKind::GuiDesktop: return "gui";
        case fs_app::AppKind::MsixStore: return "msix";
        case fs_app::AppKind::ConsoleCli: return "cli";
        case fs_app::AppKind::SettingItem: return "setting";
        default: return "other";
    }
}

static std::vector<std::wstring> readLinesUtf8(const std::wstring& path) {
    std::vector<std::wstring> out;
    std::ifstream in(fs_app::wideToUtf8(path));
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        // Strip UTF-8 BOM if present
        if (out.empty() && line.size() >= 3 &&
            static_cast<unsigned char>(line[0]) == 0xEF &&
            static_cast<unsigned char>(line[1]) == 0xBB &&
            static_cast<unsigned char>(line[2]) == 0xBF) {
            line.erase(0, 3);
        }
        std::wstring w = fs_app::trimWide(fs_app::utf8ToWide(line));
        if (!w.empty()) out.push_back(std::move(w));
    }
    return out;
}

static double percentile(std::vector<double> vals, double p) {
    if (vals.empty()) return 0.0;
    std::sort(vals.begin(), vals.end());
    double idx = (p / 100.0) * static_cast<double>(vals.size() - 1);
    size_t lo = static_cast<size_t>(idx);
    size_t hi = std::min(lo + 1, vals.size() - 1);
    double frac = idx - static_cast<double>(lo);
    return vals[lo] * (1.0 - frac) + vals[hi] * frac;
}

static double meanOf(const std::vector<double>& vals) {
    if (vals.empty()) return 0.0;
    double sum = std::accumulate(vals.begin(), vals.end(), 0.0);
    return sum / static_cast<double>(vals.size());
}

static void printMatchArrayJson(const std::vector<fs_app::SearchMatch>& list) {
    std::printf("[");
    for (size_t i = 0; i < list.size(); ++i) {
        const auto& m = list[i];
        if (i > 0) std::printf(",");
        std::printf("{\"name\":%s,\"subtitle\":%s,\"target\":%s,\"badge\":%s,\"category\":\"%s\",\"appKind\":\"%s\",\"score\":%.2f}",
                    jstr(m.displayName).c_str(),
                    jstr(m.subtitle).c_str(),
                    jstr(m.launchTarget).c_str(),
                    jstr(m.badge).c_str(),
                    catName(m.category),
                    appKindName(m.appKind),
                    m.score);
    }
    std::printf("]");
}

static int runBenchQueries(const std::wstring& queryFile) {
    auto queries = readLinesUtf8(queryFile);
    fs_app::SearchEngine engine;
    engine.buildAppsAndSettings();
    if (!engine.loadCachedFileIndex()) {
        engine.buildFileIndex(false);
    }
    auto st = engine.stats();

    std::printf("{\"stats\":{\"apps\":%zu,\"settings\":%zu,\"files\":%zu,\"folders\":%zu,\"usedMft\":%s,\"appIndexMs\":%.2f,\"fileIndexMs\":%.2f},\"results\":[",
                st.appCount, st.settingCount, st.fileCount, st.folderCount,
                st.usedMft ? "true" : "false", st.appIndexMs, st.fileIndexMs);

    for (size_t i = 0; i < queries.size(); ++i) {
        auto resp = engine.query(queries[i], fs_app::FilterMode::All);
        // Also compute overall winner across groups (matching UI dynamic ordering!)
        std::vector<fs_app::SearchMatch> merged;
        for (const auto& m : resp.apps) merged.push_back(m);
        for (const auto& m : resp.settings) merged.push_back(m);
        for (const auto& m : resp.files) merged.push_back(m);
        std::sort(merged.begin(), merged.end(),
                  [](const auto& a, const auto& b) { return a.score > b.score; });
        if (merged.size() > 10) merged.resize(10);

        if (i > 0) std::printf(",");
        std::printf("{\"query\":%s,\"elapsedMs\":%.3f,\"topMerged\":", jstr(queries[i]).c_str(), resp.elapsedMs);
        printMatchArrayJson(merged);
        std::printf(",\"apps\":");
        printMatchArrayJson(resp.apps);
        std::printf(",\"settings\":");
        printMatchArrayJson(resp.settings);
        std::printf(",\"files\":");
        printMatchArrayJson(resp.files);
        std::printf("}");
    }
    std::printf("]}\n");
    return 0;
}

static int runBenchLatency(const std::wstring& queryFile) {
    auto queries = readLinesUtf8(queryFile);
    std::vector<std::wstring> lowerQueries;
    lowerQueries.reserve(queries.size());
    for (const auto& q : queries) lowerQueries.push_back(fs_app::toLowerAsciiFast(q));

    fs_app::SearchEngine engine;
    engine.buildAppsAndSettings();
    if (!engine.loadCachedFileIndex()) {
        engine.buildFileIndex(false);
    }
    auto st = engine.stats();

    // Warmup
    for (size_t i = 0; i < std::min<size_t>(10, queries.size()); ++i) {
        (void)engine.query(queries[i], fs_app::FilterMode::All);
    }

    // 1. Full engine latency (Apps + Settings + Files)
    std::vector<double> fullMs;
    fullMs.reserve(queries.size());
    for (const auto& q : queries) {
        auto resp = engine.query(q, fs_app::FilterMode::All);
        fullMs.push_back(resp.elapsedMs);
    }

    // 2. Data-structure ablation: Flat Contiguous Arena vs Naive std::vector<std::wstring>
    auto abl = engine.benchmarkArenaVsNaive(lowerQueries);

    auto printStats = [](const std::vector<double>& v) {
        std::printf("{\"count\":%zu,\"meanMs\":%.3f,\"p50Ms\":%.3f,\"p95Ms\":%.3f,\"p99Ms\":%.3f,\"maxMs\":%.3f}",
                    v.size(),
                    meanOf(v),
                    percentile(v, 50.0),
                    percentile(v, 95.0),
                    percentile(v, 99.0),
                    percentile(v, 100.0));
    };

    std::printf("{\"entryCount\":%zu,\"appCount\":%zu,\"settingCount\":%zu,\"fullEngine\":",
                st.fileCount + st.folderCount, st.appCount, st.settingCount);
    printStats(fullMs);
    std::printf(",\"ablation\":{\"entryCount\":%zu,\"flatBytes\":%zu,\"naiveBytes\":%zu,\"flatArena\":",
                abl.entryCount, abl.flatBytes, abl.naiveBytes);
    printStats(abl.flatLatenciesMs);
    std::printf(",\"naiveVector\":");
    printStats(abl.naiveLatenciesMs);
    std::printf("}}\n");
    return 0;
}

static int runBenchColdLoad(int trials) {
    // First ensure a fresh cache exists and record full build time
    fs_app::SearchEngine fresh;
    fresh.buildFileIndex(false);
    auto fst = fresh.stats();

    std::vector<double> coldMs;
    size_t loadedEntries = 0;
    for (int i = 0; i < trials; ++i) {
        fs_app::SearchEngine cold;
        auto t0 = std::chrono::steady_clock::now();
        bool ok = cold.loadCachedFileIndex();
        auto t1 = std::chrono::steady_clock::now();
        if (ok) {
            coldMs.push_back(std::chrono::duration<double, std::milli>(t1 - t0).count());
            auto cst = cold.stats();
            loadedEntries = cst.fileCount + cst.folderCount;
        }
    }

    std::printf("{\"freshBuildMs\":%.2f,\"entries\":%zu,\"usedMft\":%s,\"trials\":%d,\"coldP50Ms\":%.2f,\"coldP95Ms\":%.2f,\"coldMeanMs\":%.2f,\"samples\":[",
                fst.fileIndexMs, loadedEntries, fst.usedMft ? "true" : "false", trials,
                percentile(coldMs, 50.0), percentile(coldMs, 95.0), meanOf(coldMs));
    for (size_t i = 0; i < coldMs.size(); ++i) {
        if (i > 0) std::printf(",");
        std::printf("%.2f", coldMs[i]);
    }
    std::printf("]}\n");
    return 0;
}

static int runBenchFreshness() {
    fs_app::SearchEngine engine;
    if (!engine.loadCachedFileIndex()) {
        engine.buildFileIndex(false);
    }
    // Start live watcher explicitly by rebuilding? Better: buildFileIndex(true) ensures watcher is armed cleanly!
    engine.buildFileIndex(true);
    Sleep(300); // Allow ReadDirectoryChangesW overlapped request to arm

    struct TargetFolder {
        std::wstring label;
        std::wstring path;
    };
    std::vector<TargetFolder> targets;

    auto addKnown = [&](const wchar_t* label, REFKNOWNFOLDERID rfid, const wchar_t* suffix = nullptr) {
        PWSTR p = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(rfid, 0, nullptr, &p)) && p) {
            std::wstring dir(p);
            CoTaskMemFree(p);
            if (suffix) dir += suffix;
            if (GetFileAttributesW(dir.c_str()) != INVALID_FILE_ATTRIBUTES) {
                targets.push_back({label, dir});
            }
        }
    };

    addKnown(L"Downloads", FOLDERID_Downloads);
    addKnown(L"Desktop", FOLDERID_Desktop);
    addKnown(L"AppData\\Local\\Programs", FOLDERID_LocalAppData, L"\\Programs");

    auto hasFileHit = [&](const std::wstring& needleLower) -> bool {
        auto resp = engine.query(needleLower, fs_app::FilterMode::Files);
        for (const auto& f : resp.files) {
            if (fs_app::toLowerAsciiFast(f.displayName).find(needleLower) != std::wstring::npos) {
                return true;
            }
        }
        return false;
    };

    std::printf("{\"folders\":[");
    DWORD tickSeed = GetTickCount();

    for (size_t i = 0; i < targets.size(); ++i) {
        const auto& tf = targets[i];
        std::wstring baseStem = L"fsbench_" + std::to_wstring(tickSeed + i * 17);
        std::wstring renamedStem = baseStem + L"_ren";
        std::wstring file1 = tf.path + L"\\" + baseStem + L".pdf";
        std::wstring file2 = tf.path + L"\\" + renamedStem + L".pdf";

        double createMs = -1.0;
        double renameMs = -1.0;
        double deleteMs = -1.0;

        // 1. Create
        auto tCreate = std::chrono::steady_clock::now();
        HANDLE h = CreateFileW(file1.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            const char msg[] = "FastSearch freshness benchmark file";
            DWORD wr = 0;
            WriteFile(h, msg, sizeof(msg) - 1, &wr, nullptr);
            CloseHandle(h);

            for (int step = 0; step < 500; ++step) {
                if (hasFileHit(baseStem)) {
                    createMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tCreate).count();
                    break;
                }
                Sleep(2);
            }

            // 2. Rename
            auto tRename = std::chrono::steady_clock::now();
            if (MoveFileW(file1.c_str(), file2.c_str())) {
                for (int step = 0; step < 500; ++step) {
                    if (hasFileHit(renamedStem) && !hasFileHit(baseStem + L".pdf")) {
                        renameMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tRename).count();
                        break;
                    }
                    Sleep(2);
                }
            }

            // 3. Delete
            auto tDelete = std::chrono::steady_clock::now();
            DeleteFileW(file2.c_str());
            DeleteFileW(file1.c_str());
            for (int step = 0; step < 500; ++step) {
                if (!hasFileHit(renamedStem)) {
                    deleteMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tDelete).count();
                    break;
                }
                Sleep(2);
            }
        }

        // Guaranteed cleanup
        DeleteFileW(file1.c_str());
        DeleteFileW(file2.c_str());

        if (i > 0) std::printf(",");
        std::printf("{\"folder\":%s,\"path\":%s,\"createMs\":%.2f,\"renameMs\":%.2f,\"deleteMs\":%.2f}",
                    jstr(tf.label).c_str(), jstr(tf.path).c_str(), createMs, renameMs, deleteMs);
    }
    std::printf("]}\n");
    return 0;
}

} // namespace

int wmain(int argc, wchar_t* argv[]) {
    SetConsoleOutputCP(CP_UTF8);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    int exitCode = 0;
    if (argc >= 3 && wcscmp(argv[1], L"--bench-queries") == 0) {
        exitCode = runBenchQueries(argv[2]);
    } else if (argc >= 3 && wcscmp(argv[1], L"--bench-latency") == 0) {
        exitCode = runBenchLatency(argv[2]);
    } else if (argc >= 2 && wcscmp(argv[1], L"--bench-coldload") == 0) {
        int trials = (argc >= 3) ? std::max(1, _wtoi(argv[2])) : 5;
        exitCode = runBenchColdLoad(trials);
    } else if (argc >= 2 && wcscmp(argv[1], L"--bench-freshness") == 0) {
        exitCode = runBenchFreshness();
    } else {
        fs_app::SearchEngine engine;
        engine.buildAppsAndSettings();
        engine.buildFileIndex(false);

        auto st = engine.stats();
        std::printf("=== FastSearch Index Stats ===\n");
        std::printf("Apps:     %zu (%.1f ms)\n", st.appCount, st.appIndexMs);
        std::printf("Settings: %zu\n", st.settingCount);
        std::printf("Files:    %zu  |  Folders: %zu  (%.1f ms, mode=%s)\n",
                    st.fileCount, st.folderCount, st.fileIndexMs,
                    st.usedMft ? "NTFS_MFT" : "FastScan");

        {
            fs_app::SearchEngine coldEngine;
            auto t0 = std::chrono::steady_clock::now();
            bool loaded = coldEngine.loadCachedFileIndex();
            auto t1 = std::chrono::steady_clock::now();
            double coldMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
            auto cst = coldEngine.stats();
            std::printf("Disk Cache Cold Load: %s (%zu files, %zu folders in %.1f ms)\n\n",
                        loaded ? "OK" : "FAILED", cst.fileCount, cst.folderCount, coldMs);
        }

        auto runQuery = [&](const std::wstring& q) {
            auto resp = engine.query(q, fs_app::FilterMode::All);
            std::printf("--- Query: \"%s\"  (%.2f ms) ---\n", fs_app::wideToUtf8(q).c_str(), resp.elapsedMs);

            auto printGroup = [](const char* title, const std::vector<fs_app::SearchMatch>& list) {
                if (list.empty()) return;
                std::printf("  [%s]\n", title);
                for (size_t i = 0; i < list.size(); ++i) {
                    const auto& m = list[i];
                    std::printf("    %zu. %-32s [%s] (score=%.1f)  %s\n",
                                i + 1,
                                fs_app::wideToUtf8(m.displayName).c_str(),
                                fs_app::wideToUtf8(m.badge).c_str(),
                                m.score,
                                fs_app::wideToUtf8(m.subtitle).c_str());
                }
            };

            printGroup("PROGRAMS & APPS", resp.apps);
            printGroup("CONTROL PANEL & SETTINGS", resp.settings);
            printGroup("FILES & FOLDERS", resp.files);
            std::printf("\n");
        };

        if (argc > 1) {
            for (int i = 1; i < argc; ++i) {
                runQuery(argv[i]);
            }
        } else {
            runQuery(L"codex");
            runQuery(L"env");
            runQuery(L"fastsearch");
            runQuery(L"calc");
        }
    }

    CoUninitialize();
    return exitCode;
}
