#include "search_engine.h"
#include "app_indexer.h"
#include "settings_catalog.h"
#include "string_utils.h"

#include <windows.h>
#include <shlobj.h>
#include <objbase.h>

#include <algorithm>
#include <chrono>
#include <unordered_map>

namespace fs_app {

namespace {

static bool isSep(wchar_t c) {
    return c == L' ' || c == L'.' || c == L'_' || c == L'-' || c == L'\\' || c == L'/' || c == L'(' || c == L':';
}

// Tight fuzzy subsequence matcher for short abbreviations/typos on display names only.
// Rejects loose matches scattered across long strings (no "codex" matching "microphone...mixer").
static double fuzzySubsequenceScore(std::wstring_view haystack, std::wstring_view needle) {
    if (needle.size() < 3 || needle.size() > haystack.size()) return 0.0;
    size_t h = 0;
    size_t firstMatch = std::wstring_view::npos;
    size_t lastMatch = 0;
    size_t consecutive = 0;
    size_t maxConsecutive = 0;
    size_t boundaryHits = 0;

    for (size_t n = 0; n < needle.size(); ++n) {
        wchar_t target = needle[n];
        bool found = false;
        while (h < haystack.size()) {
            if (haystack[h] == target) {
                found = true;
                if (firstMatch == std::wstring_view::npos) firstMatch = h;
                lastMatch = h;
                if (h == 0 || isSep(haystack[h - 1])) ++boundaryHits;
                break;
            }
            consecutive = 0;
            ++h;
        }
        if (!found) return 0.0;
        ++consecutive;
        if (consecutive > maxConsecutive) maxConsecutive = consecutive;
        ++h;
    }

    size_t span = (lastMatch - firstMatch) + 1;
    double tightness = static_cast<double>(needle.size()) / static_cast<double>(span);
    if (tightness < 0.50 && maxConsecutive < 3) return 0.0;
    if (span > needle.size() * 2 + 3) return 0.0;

    return 45.0 + static_cast<double>(maxConsecutive) * 7.0 + static_cast<double>(boundaryHits) * 8.0 + tightness * 22.0;
}

static double matchField(std::wstring_view field, std::wstring_view query, bool allowFuzzy) {
    if (field.empty() || query.empty()) return 0.0;

    if (field == query) return 200.0;

    size_t pos = field.find(query);
    if (pos != std::wstring_view::npos) {
        bool startBoundary = (pos == 0 || isSep(field[pos - 1]));
        bool endBoundary = (pos + query.size() == field.size() || isSep(field[pos + query.size()]));
        if (pos == 0 && endBoundary) return 188.0;
        if (pos == 0) return 165.0;
        if (startBoundary && endBoundary) return 172.0; // Exact token match (e.g. "codex" in "openai.codex")
        if (startBoundary) return 138.0;
        return 96.0;
    }

    // Acronym match (e.g. "vsc" -> "visual studio code", "tm" -> "task manager")
    if (query.size() >= 2 && query.size() <= 6) {
        std::wstring acr = extractAcronym(field);
        if (!acr.empty()) {
            if (acr == query) return 142.0;
            if (acr.rfind(query, 0) == 0 && query.size() >= 3) return 118.0;
        }
    }

    // Tight fuzzy fallback ONLY on primary display names, never on long keyword/description lists
    if (allowFuzzy && query.size() >= 3) {
        return fuzzySubsequenceScore(field, query);
    }

    return 0.0;
}

} // namespace

SearchEngine::SearchEngine() {
    appWatchStopEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    frecency_.load();
}

SearchEngine::~SearchEngine() {
    stopAppInstallWatcher();
    fileIndex_.stopLiveWatcher();
    if (appWatchStopEvent_) {
        CloseHandle(appWatchStopEvent_);
        appWatchStopEvent_ = nullptr;
    }
}

bool SearchEngine::loadCachedFileIndex() {
    return fileIndex_.loadCacheFromDisk();
}

bool SearchEngine::saveFileIndexCache() const {
    return fileIndex_.saveCacheToDisk();
}

void SearchEngine::buildAppsAndSettings() {
    auto t0 = std::chrono::steady_clock::now();
    auto apps = indexInstalledApps();
    auto settings = buildSettingsCatalog();
    auto t1 = std::chrono::steady_clock::now();

    std::unique_lock<std::shared_mutex> lock(itemsMutex_);
    apps_ = std::move(apps);
    settings_ = std::move(settings);
    appIndexMs_ = std::chrono::duration<double, std::milli>(t1 - t0).count();
}

void SearchEngine::buildFileIndex(bool startWatcher) {
    fileIndex_.buildIndex();
    if (startWatcher) {
        fileIndex_.startLiveWatcher();
    }
}

void SearchEngine::startAppInstallWatcher(std::function<void()> onAppsUpdated) {
    stopAppInstallWatcher();
    stopAppWatch_.store(false, std::memory_order_release);
    if (appWatchStopEvent_) ResetEvent(appWatchStopEvent_);
    appWatchThread_ = std::thread([this, cb = std::move(onAppsUpdated)]() mutable {
        appWatcherLoop(std::move(cb));
    });
}

void SearchEngine::stopAppInstallWatcher() {
    stopAppWatch_.store(true, std::memory_order_release);
    if (appWatchStopEvent_) SetEvent(appWatchStopEvent_);
    if (appWatchThread_.joinable()) {
        appWatchThread_.join();
    }
}

void SearchEngine::appWatcherLoop(std::function<void()> onAppsUpdated) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    std::vector<HANDLE> handles;
    handles.push_back(appWatchStopEvent_);

    auto addFolderWatch = [&](REFKNOWNFOLDERID rfid) -> HANDLE {
        PWSTR pPath = nullptr;
        if (FAILED(SHGetKnownFolderPath(rfid, 0, nullptr, &pPath)) || !pPath) return INVALID_HANDLE_VALUE;
        HANDLE h = FindFirstChangeNotificationW(
            pPath, TRUE, FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE);
        CoTaskMemFree(pPath);
        if (h != INVALID_HANDLE_VALUE && h != nullptr) {
            handles.push_back(h);
            return h;
        }
        return INVALID_HANDLE_VALUE;
    };

    HANDLE hUserStart = addFolderWatch(FOLDERID_Programs);
    HANDLE hCommonStart = addFolderWatch(FOLDERID_CommonPrograms);

    // Watch MSIX / Store package installs & updates via RegNotifyChangeKeyValue
    HKEY hMsixKey = nullptr;
    HANDLE hRegEvent = nullptr;
    const wchar_t* msixRegPath =
        L"Software\\Classes\\Local Settings\\Software\\Microsoft\\Windows\\CurrentVersion\\AppModel\\Repository\\Packages";
    if (RegOpenKeyExW(HKEY_CURRENT_USER, msixRegPath, 0, KEY_NOTIFY, &hMsixKey) == ERROR_SUCCESS) {
        hRegEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (hRegEvent) {
            if (RegNotifyChangeKeyValue(hMsixKey, FALSE, REG_NOTIFY_CHANGE_NAME, hRegEvent, TRUE) == ERROR_SUCCESS) {
                handles.push_back(hRegEvent);
            } else {
                CloseHandle(hRegEvent);
                hRegEvent = nullptr;
                RegCloseKey(hMsixKey);
                hMsixKey = nullptr;
            }
        }
    }

    while (!stopAppWatch_.load(std::memory_order_acquire) && handles.size() > 1) {
        DWORD wr = WaitForMultipleObjects(static_cast<DWORD>(handles.size()), handles.data(), FALSE, INFINITE);
        if (wr == WAIT_OBJECT_0 || wr == WAIT_FAILED || stopAppWatch_.load(std::memory_order_acquire)) {
            break;
        }

        DWORD idx = wr - WAIT_OBJECT_0;
        if (idx < handles.size()) {
            HANDLE signaled = handles[idx];
            if (signaled == hUserStart || signaled == hCommonStart) {
                FindNextChangeNotification(signaled);
            } else if (signaled == hRegEvent && hMsixKey) {
                RegNotifyChangeKeyValue(hMsixKey, FALSE, REG_NOTIFY_CHANGE_NAME, hRegEvent, TRUE);
            }
        }

        // Debounce 1.5s so multi-file installers finish writing shortcuts/manifests
        if (WaitForSingleObject(appWatchStopEvent_, 1500) == WAIT_OBJECT_0) {
            break;
        }

        buildAppsAndSettings();
        if (onAppsUpdated) {
            onAppsUpdated();
        }
    }

    if (hUserStart != INVALID_HANDLE_VALUE && hUserStart != nullptr) FindCloseChangeNotification(hUserStart);
    if (hCommonStart != INVALID_HANDLE_VALUE && hCommonStart != nullptr) FindCloseChangeNotification(hCommonStart);
    if (hRegEvent) CloseHandle(hRegEvent);
    if (hMsixKey) RegCloseKey(hMsixKey);

    CoUninitialize();
}

double SearchEngine::scoreStructuredItem(const IndexedItem& item,
                                         std::wstring_view queryLower,
                                         const std::vector<std::wstring>& tokens,
                                         bool& outMatchedAlias) {
    outMatchedAlias = false;

    double best = 0.0;
    if (tokens.size() <= 1) {
        double nameScore = matchField(item.nameLower, queryLower, true);
        double aliasScore = matchField(item.aliasesLower, queryLower, false) * 0.96;

        if (aliasScore > nameScore) {
            best = aliasScore;
            outMatchedAlias = true;
        } else {
            best = nameScore;
        }
    } else {
        // Multi-token query: every token must match name or aliases
        double sum = 0.0;
        bool anyAliasOnly = false;
        for (const auto& tok : tokens) {
            double ns = matchField(item.nameLower, tok, true);
            double as = matchField(item.aliasesLower, tok, false) * 0.92;
            double ts = std::max(ns, as);
            if (ts <= 0.0) return 0.0;
            if (as > ns) anyAliasOnly = true;
            sum += ts;
        }
        best = sum / static_cast<double>(tokens.size()) + 12.0;
        outMatchedAlias = anyAliasOnly;
    }

    if (best <= 0.0) return 0.0;

    // Crucial Windows-7-smarter-than-Win11 ranking rule:
    // Real GUI desktop / MSIX apps ALWAYS rank cleanly above console CLI binaries!
    if (item.category == ItemCategory::App) {
        if (item.appKind == AppKind::GuiDesktop || item.appKind == AppKind::MsixStore) {
            best += 58.0;
        } else if (item.appKind == AppKind::ConsoleCli) {
            best -= 42.0;
        }
    }

    // Gentle preference for shorter, cleaner display names
    best -= std::min<double>(static_cast<double>(item.displayName.size()) * 0.15, 8.0);
    return std::max(best, 1.0);
}

SearchResponse SearchEngine::query(const std::wstring& rawQuery, FilterMode filter) const {
    auto t0 = std::chrono::steady_clock::now();
    SearchResponse resp;

    std::wstring trimmed = trimWide(rawQuery);
    std::wstring lower = toLowerAsciiFast(trimmed);

    // Support quick Windows-power-user prefixes: "a: ...", "s: ...", "f: ..."
    FilterMode effectiveFilter = filter;
    if (lower.size() >= 2 && lower[1] == L':') {
        if (lower[0] == L'a') {
            effectiveFilter = FilterMode::Apps;
            lower = trimWide(std::wstring_view(lower).substr(2));
        } else if (lower[0] == L's') {
            effectiveFilter = FilterMode::Settings;
            lower = trimWide(std::wstring_view(lower).substr(2));
        } else if (lower[0] == L'f') {
            effectiveFilter = FilterMode::Files;
            lower = trimWide(std::wstring_view(lower).substr(2));
        }
    }

    auto tokens = splitTokens(lower);

    // Empty query: show Windows 7-style pinned/frequent apps & quick settings!
    if (lower.empty()) {
        std::shared_lock<std::shared_mutex> lock(itemsMutex_);
        auto recentIds = frecency_.topRecentIds(8);
        std::unordered_map<std::wstring, size_t> appById;
        for (size_t i = 0; i < apps_.size(); ++i) appById[apps_[i].id] = i;

        auto pushApp = [&](const IndexedItem& item, double score) {
            SearchMatch m;
            m.category = item.category;
            m.appKind = item.appKind;
            m.score = score;
            m.id = item.id;
            m.displayName = item.displayName;
            m.subtitle = item.subtitle;
            m.launchTarget = item.launchTarget;
            m.launchArgs = item.launchArgs;
            m.workingDir = item.workingDir;
            m.iconPath = item.iconPath;
            m.badge = item.badge;
            m.isAumidIcon = item.isAumidIcon;
            resp.apps.push_back(std::move(m));
        };

        if (effectiveFilter == FilterMode::All || effectiveFilter == FilterMode::Apps) {
            for (const auto& rid : recentIds) {
                auto it = appById.find(rid);
                if (it != appById.end()) {
                    pushApp(apps_[it->second], 100.0 + frecency_.bonusScore(rid));
                }
            }
            // Fill up to 6 clean GUI apps if user hasn't launched many yet
            for (const auto& a : apps_) {
                if (resp.apps.size() >= (effectiveFilter == FilterMode::Apps ? 14u : 6u)) break;
                if (a.appKind == AppKind::ConsoleCli) continue;
                bool already = std::any_of(resp.apps.begin(), resp.apps.end(),
                                           [&](const SearchMatch& m) { return m.id == a.id; });
                if (!already) pushApp(a, 50.0);
            }
        }

        if (effectiveFilter == FilterMode::All || effectiveFilter == FilterMode::Settings) {
            size_t maxS = (effectiveFilter == FilterMode::Settings) ? 14u : 4u;
            for (size_t i = 0; i < std::min(maxS, settings_.size()); ++i) {
                const auto& s = settings_[i];
                SearchMatch m;
                m.category = s.category;
                m.appKind = s.appKind;
                m.score = 40.0;
                m.id = s.id;
                m.displayName = s.displayName;
                m.subtitle = s.subtitle;
                m.launchTarget = s.launchTarget;
                m.launchArgs = s.launchArgs;
                m.iconPath = s.iconPath;
                m.badge = s.badge;
                resp.settings.push_back(std::move(m));
            }
        }

        auto t1 = std::chrono::steady_clock::now();
        resp.elapsedMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
        return resp;
    }

    const size_t maxApps = (effectiveFilter == FilterMode::Apps) ? 24 : 6;
    const size_t maxSettings = (effectiveFilter == FilterMode::Settings) ? 24 : 4;
    const size_t maxFiles = (effectiveFilter == FilterMode::Files) ? 30 : 8;

    {
        std::shared_lock<std::shared_mutex> lock(itemsMutex_);

        if (effectiveFilter == FilterMode::All || effectiveFilter == FilterMode::Apps) {
            for (const auto& item : apps_) {
                bool aliasHit = false;
                double s = scoreStructuredItem(item, lower, tokens, aliasHit);
                if (s <= 0.0) continue;
                s += frecency_.bonusScore(item.id);

                SearchMatch m;
                m.category = item.category;
                m.appKind = item.appKind;
                m.score = s;
                m.id = item.id;
                m.displayName = item.displayName;
                m.subtitle = item.subtitle;
                m.launchTarget = item.launchTarget;
                m.launchArgs = item.launchArgs;
                m.workingDir = item.workingDir;
                m.iconPath = item.iconPath;
                m.badge = item.badge;
                m.isAumidIcon = item.isAumidIcon;
                m.matchedViaAlias = aliasHit;
                resp.apps.push_back(std::move(m));
            }
            std::sort(resp.apps.begin(), resp.apps.end(),
                      [](const SearchMatch& a, const SearchMatch& b) { return a.score > b.score; });
            if (resp.apps.size() > maxApps) resp.apps.resize(maxApps);
        }

        if (effectiveFilter == FilterMode::All || effectiveFilter == FilterMode::Settings) {
            for (const auto& item : settings_) {
                bool aliasHit = false;
                double s = scoreStructuredItem(item, lower, tokens, aliasHit);
                if (s <= 0.0) continue;
                s += frecency_.bonusScore(item.id);

                SearchMatch m;
                m.category = item.category;
                m.appKind = item.appKind;
                m.score = s;
                m.id = item.id;
                m.displayName = item.displayName;
                m.subtitle = item.subtitle;
                m.launchTarget = item.launchTarget;
                m.launchArgs = item.launchArgs;
                m.iconPath = item.iconPath;
                m.badge = item.badge;
                m.matchedViaAlias = aliasHit;
                resp.settings.push_back(std::move(m));
            }
            std::sort(resp.settings.begin(), resp.settings.end(),
                      [](const SearchMatch& a, const SearchMatch& b) { return a.score > b.score; });
            if (resp.settings.size() > maxSettings) resp.settings.resize(maxSettings);
        }
    }

    if (effectiveFilter == FilterMode::All || effectiveFilter == FilterMode::Files) {
        if (lower.size() >= 2) {
            fileIndex_.queryFiles(lower, tokens, true, true, maxFiles, resp.files);
            for (auto& f : resp.files) {
                f.score += frecency_.bonusScore(f.id);
            }
            std::sort(resp.files.begin(), resp.files.end(),
                      [](const SearchMatch& a, const SearchMatch& b) { return a.score > b.score; });
        }
    }

    auto t1 = std::chrono::steady_clock::now();
    resp.elapsedMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
    return resp;
}

void SearchEngine::recordLaunch(const SearchMatch& match) {
    frecency_.recordLaunch(match.id);
}

IndexStats SearchEngine::stats() const {
    IndexStats st;
    {
        std::shared_lock<std::shared_mutex> lock(itemsMutex_);
        st.appCount = apps_.size();
        st.settingCount = settings_.size();
        st.appIndexMs = appIndexMs_;
    }
    st.fileCount = fileIndex_.fileCount();
    st.folderCount = fileIndex_.folderCount();
    st.usedMft = fileIndex_.usedMft();
    st.fileIndexReady = fileIndex_.isReady();
    st.fileIndexMs = fileIndex_.lastBuildMs();
    return st;
}

} // namespace fs_app
