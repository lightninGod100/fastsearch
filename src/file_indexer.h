#pragma once

#include "types.h"
#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace fs_app {

// Flat, cache-friendly file & folder index.
// - When running elevated (Admin), reads the NTFS Master File Table directly
//   via FSCTL_ENUM_USN_DATA (the same kernel mechanism Voidtools Everything uses).
// - When running as a normal user, performs a parallel multi-threaded fast walk
//   with FindFirstFileExW (FindExInfoBasic + FIND_FIRST_EX_LARGE_FETCH) across
//   user folders, non-system fixed drives, and Program Files.
// - Runs a background ReadDirectoryChangesW watcher on the user profile so newly
//   created/renamed files become searchable immediately.
class FlatFileIndex {
public:
    FlatFileIndex();
    ~FlatFileIndex();

    FlatFileIndex(const FlatFileIndex&) = delete;
    FlatFileIndex& operator=(const FlatFileIndex&) = delete;

    // Loads previously persisted flat binary snapshot (%LOCALAPPDATA%\FastSearch\index.bin)
    // in ~30-60ms for instant cold starts. Returns true if valid cache was loaded.
    bool loadCacheFromDisk();

    // Atomically persists the current flat index to %LOCALAPPDATA%\FastSearch\index.bin.
    bool saveCacheToDisk() const;

    // Builds the full index synchronously (call from background worker or CLI).
    void buildIndex();

    // Starts live ReadDirectoryChangesW monitoring on %USERPROFILE%.
    void startLiveWatcher();
    void stopLiveWatcher();

    // Ultra-fast flat scan of the contiguous filename arena.
    // Returns top matching files & folders scored against lowerQuery / queryTokens.
    void queryFiles(std::wstring_view lowerQuery,
                    const std::vector<std::wstring>& queryTokens,
                    bool wantFiles,
                    bool wantFolders,
                    size_t maxResults,
                    std::vector<SearchMatch>& outMatches) const;

    size_t fileCount() const { return fileCount_.load(std::memory_order_relaxed); }
    size_t folderCount() const { return folderCount_.load(std::memory_order_relaxed); }
    bool usedMft() const { return usedMft_.load(std::memory_order_relaxed); }
    bool isReady() const { return ready_.load(std::memory_order_relaxed); }
    double lastBuildMs() const { return lastBuildMs_.load(std::memory_order_relaxed); }

    struct AblationResult {
        size_t entryCount = 0;
        size_t flatBytes = 0;
        size_t naiveBytes = 0;
        std::vector<double> flatLatenciesMs;
        std::vector<double> naiveLatenciesMs;
    };

    // Benchmarks the flat contiguous arena against a naive heap-allocated
    // std::vector<std::wstring> holding the exact same indexed filenames.
    AblationResult benchmarkArenaVsNaive(const std::vector<std::wstring>& lowerQueries) const;

private:
    struct FlatEntry {
        uint32_t dirIdx;
        uint32_t nameOffset;
        uint16_t nameLen;
        uint16_t flags; // bit 0 = isDir, bit 1 = deleted
    };

    struct IndexData {
        std::vector<std::wstring> directories;
        std::vector<std::wstring> directoriesLower;
        std::vector<FlatEntry> entries;
        std::wstring nameArena;
        std::wstring nameLowerArena;
    };

    bool tryBuildFromNtfsMft(IndexData& data);
    void buildFromParallelWalk(IndexData& data);
    void watcherThreadLoop(std::wstring watchRoot);
    void upsertLiveEntry(const std::wstring& fullPath, bool isDir);
    void markLiveDeleted(const std::wstring& fullPath);

    static bool shouldSkipDirName(std::wstring_view lowerName);
    static bool shouldSkipPathLower(std::wstring_view lowerPath);

    mutable std::shared_mutex rwMutex_;
    IndexData data_;

    std::atomic<size_t> fileCount_{0};
    std::atomic<size_t> folderCount_{0};
    std::atomic<bool> usedMft_{false};
    std::atomic<bool> ready_{false};
    std::atomic<double> lastBuildMs_{0.0};

    std::atomic<bool> stopWatcher_{false};
    void* watcherStopEvent_ = nullptr;
    std::thread watcherThread_;
};

} // namespace fs_app
