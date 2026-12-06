#pragma once

#include "file_indexer.h"
#include "frecency.h"
#include "types.h"

#include <atomic>
#include <functional>
#include <shared_mutex>
#include <string>
#include <thread>
#include <vector>

namespace fs_app {

struct SearchResponse {
    std::vector<SearchMatch> apps;
    std::vector<SearchMatch> settings;
    std::vector<SearchMatch> files;
    double elapsedMs = 0.0;
};

class SearchEngine {
public:
    SearchEngine();
    ~SearchEngine();

    // Fast synchronous build of Apps + Settings.
    void buildAppsAndSettings();

    // Loads previously persisted file index snapshot from disk (~30-60ms cold start).
    bool loadCachedFileIndex();

    // Saves current file index (including live additions) atomically to disk.
    bool saveFileIndexCache() const;

    // Builds the flat file index (MFT if admin, parallel walk otherwise) and starts live watcher.
    void buildFileIndex(bool startWatcher = true);

    // Starts live background watcher for newly installed/removed Start Menu & MSIX apps.
    void startAppInstallWatcher(std::function<void()> onAppsUpdated);
    void stopAppInstallWatcher();

    // Runs a deterministic local query (typically < 10ms).
    SearchResponse query(const std::wstring& rawQuery, FilterMode filter) const;

    // Exposes flat-arena vs naive vector ablation for benchmark harness.
    FlatFileIndex::AblationResult benchmarkArenaVsNaive(const std::vector<std::wstring>& lowerQueries) const {
        return fileIndex_.benchmarkArenaVsNaive(lowerQueries);
    }

    void recordLaunch(const SearchMatch& match);
    IndexStats stats() const;

private:
    static double scoreStructuredItem(const IndexedItem& item,
                                      std::wstring_view queryLower,
                                      const std::vector<std::wstring>& tokens,
                                      bool& outMatchedAlias);

    void appWatcherLoop(std::function<void()> onAppsUpdated);

    mutable std::shared_mutex itemsMutex_;
    std::vector<IndexedItem> apps_;
    std::vector<IndexedItem> settings_;
    double appIndexMs_ = 0.0;

    FlatFileIndex fileIndex_;
    FrecencyStore frecency_;

    std::atomic<bool> stopAppWatch_{false};
    void* appWatchStopEvent_ = nullptr;
    std::thread appWatchThread_;
};

} // namespace fs_app
