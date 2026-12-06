#include "file_indexer.h"
#include "string_utils.h"

#include <windows.h>
#include <winioctl.h>
#include <shlobj.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <unordered_map>
#include <unordered_set>

namespace fs_app {

namespace {

static constexpr uint16_t kFlagIsDir   = 1 << 0;
static constexpr uint16_t kFlagDeleted = 1 << 1;

static constexpr uint32_t kCacheMagic   = 0x58495346u; // "FSIX"
static constexpr uint32_t kCacheVersion = 1u;

static std::wstring cacheFilePath() {
    PWSTR pLocal = nullptr;
    std::wstring dir = L".";
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &pLocal)) && pLocal) {
        dir = std::wstring(pLocal) + L"\\FastSearch";
        CoTaskMemFree(pLocal);
    }
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir + L"\\index.bin";
}

static bool writeAll(HANDLE h, const void* ptr, size_t bytes) {
    const auto* p = static_cast<const uint8_t*>(ptr);
    size_t remaining = bytes;
    while (remaining > 0) {
        DWORD chunk = static_cast<DWORD>(std::min<size_t>(remaining, 32 * 1024 * 1024));
        DWORD written = 0;
        if (!WriteFile(h, p, chunk, &written, nullptr) || written == 0) return false;
        p += written;
        remaining -= written;
    }
    return true;
}

static bool readAll(HANDLE h, void* ptr, size_t bytes) {
    auto* p = static_cast<uint8_t*>(ptr);
    size_t remaining = bytes;
    while (remaining > 0) {
        DWORD chunk = static_cast<DWORD>(std::min<size_t>(remaining, 32 * 1024 * 1024));
        DWORD read = 0;
        if (!ReadFile(h, p, chunk, &read, nullptr) || read == 0) return false;
        p += read;
        remaining -= read;
    }
    return true;
}

static void appendToArena(std::wstring& arena, std::wstring& arenaLower,
                          std::wstring_view name, uint32_t& outOffset, uint16_t& outLen) {
    outOffset = static_cast<uint32_t>(arena.size());
    outLen = static_cast<uint16_t>(std::min<size_t>(name.size(), 65535));
    arena.append(name.data(), outLen);
    for (uint16_t i = 0; i < outLen; ++i) {
        wchar_t c = name[i];
        if (c >= L'A' && c <= L'Z') {
            arenaLower.push_back(static_cast<wchar_t>(c + 32));
        } else {
            arenaLower.push_back(c);
        }
    }
}

static bool isWordBoundaryChar(wchar_t c) {
    return c == L' ' || c == L'.' || c == L'_' || c == L'-' || c == L'\\' || c == L'/' || c == L'(' || c == L'[';
}

static double scoreFileNameMatch(std::wstring_view nameLower,
                                 std::wstring_view dirLower,
                                 std::wstring_view query,
                                 const std::vector<std::wstring>& tokens,
                                 bool isDir) {
    if (query.empty()) return 0.0;

    // Fast path: single-token query
    if (tokens.size() <= 1) {
        size_t pos = nameLower.find(query);
        if (pos == std::wstring_view::npos) {
            // Optional path match if query contains slash or is >= 4 chars
            if (query.find(L'\\') != std::wstring_view::npos || query.find(L'/') != std::wstring_view::npos) {
                std::wstring normQ(query);
                std::replace(normQ.begin(), normQ.end(), L'/', L'\\');
                if (dirLower.find(normQ) != std::wstring_view::npos) {
                    return 30.0;
                }
            }
            return 0.0;
        }

        double score = 0.0;
        // Exact stem or full filename match
        size_t dot = nameLower.rfind(L'.');
        std::wstring_view stem = (dot != std::wstring_view::npos && dot > 0) ? nameLower.substr(0, dot) : nameLower;

        if (nameLower == query || stem == query) {
            score = 135.0;
        } else if (pos == 0) {
            score = 108.0;
        } else if (isWordBoundaryChar(nameLower[pos - 1])) {
            score = 88.0;
        } else {
            score = 62.0;
        }

        // Prefer shorter, cleaner filenames & shallower user paths
        score -= std::min<double>(static_cast<double>(nameLower.size()) * 0.25, 18.0);
        if (isDir) score += 4.0;

        // Slight boost for user Desktop / Documents / Downloads / Projects over deep hidden caches
        if (dirLower.find(L"\\appdata\\") != std::wstring_view::npos) {
            score -= 18.0;
        } else if (dirLower.find(L"\\desktop") != std::wstring_view::npos ||
                   dirLower.find(L"\\documents") != std::wstring_view::npos ||
                   dirLower.find(L"\\downloads") != std::wstring_view::npos ||
                   dirLower.find(L"\\projects") != std::wstring_view::npos) {
            score += 8.0;
        }
        return std::max(score, 5.0);
    }

    // Multi-token query: all tokens must match either the filename or parent directory
    double total = 0.0;
    int nameHits = 0;
    for (const auto& tok : tokens) {
        size_t pos = nameLower.find(tok);
        if (pos != std::wstring_view::npos) {
            ++nameHits;
            if (pos == 0) total += 48.0;
            else if (isWordBoundaryChar(nameLower[pos - 1])) total += 38.0;
            else total += 26.0;
        } else if (dirLower.find(tok) != std::wstring_view::npos) {
            total += 16.0;
        } else {
            return 0.0;
        }
    }
    if (nameHits == 0) return 0.0; // Require at least one token in the filename itself
    if (isDir) total += 4.0;
    total -= std::min<double>(static_cast<double>(nameLower.size()) * 0.2, 15.0);
    return std::max(total, 5.0);
}

} // namespace

FlatFileIndex::FlatFileIndex() {
    watcherStopEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
}

FlatFileIndex::~FlatFileIndex() {
    stopLiveWatcher();
    if (watcherStopEvent_) {
        CloseHandle(watcherStopEvent_);
        watcherStopEvent_ = nullptr;
    }
}

bool FlatFileIndex::shouldSkipDirName(std::wstring_view lowerName) {
    static const std::unordered_set<std::wstring_view> kSkip = {
        L"node_modules", L".git", L".hg", L".svn", L"__pycache__", L".pytest_cache",
        L".mypy_cache", L".venv", L"venv", L".cache", L"cache", L"code cache",
        L"gpucache", L"shadercache", L"dawncache", L"grshadercache", L"crashpad",
        L"temp", L"tmp", L"$recycle.bin", L"system volume information", L"winsxs",
        L"servicing", L"installer", L"assembly", L"catroot", L"catroot2",
        L"driverstore", L"softwaredistribution", L"prefetch", L"logs",
        L".npm", L".pnpm-store", L".yarn", L".nuget", L".gradle", L".m2", L".cargo",
        L"site-packages", L"dist-packages", L"obj", L".vs", L".idea",
        L"packages", L"windowsapps", L"edgeupdate", L"service worker",
        L"tzdata", L"pkgs", L"typeshed-fallback", L"bundled"
    };
    return kSkip.count(lowerName) > 0;
}

bool FlatFileIndex::shouldSkipPathLower(std::wstring_view lowerPath) {
    if (lowerPath.find(L"\\windows\\winsxs") != std::wstring_view::npos) return true;
    if (lowerPath.find(L"\\$recycle.bin") != std::wstring_view::npos) return true;
    if (lowerPath.find(L"\\appdata\\local\\temp") != std::wstring_view::npos) return true;
    if (lowerPath.find(L"\\appdata\\local\\google\\chrome\\user data") != std::wstring_view::npos) return true;
    if (lowerPath.find(L"\\appdata\\local\\microsoft\\edge\\user data") != std::wstring_view::npos) return true;
    if (lowerPath.find(L"\\appdata\\local\\packages") != std::wstring_view::npos) return true;
    if (lowerPath.find(L"\\appdata\\roaming\\code\\cache") != std::wstring_view::npos) return true;
    if (lowerPath.find(L"\\appdata\\roaming\\code\\cached") != std::wstring_view::npos) return true;
    if (lowerPath.find(L"\\.vscode\\extensions") != std::wstring_view::npos) return true;
    if (lowerPath.find(L"\\node_modules\\") != std::wstring_view::npos) return true;
    if (lowerPath.find(L"\\.git\\") != std::wstring_view::npos) return true;
    return false;
}

bool FlatFileIndex::tryBuildFromNtfsMft(IndexData& data) {
    // Enumerate fixed NTFS volumes. Opening \\.\X: requires Administrator privileges.
    wchar_t drivesBuf[256]{};
    DWORD len = GetLogicalDriveStringsW(static_cast<DWORD>(std::size(drivesBuf) - 1), drivesBuf);
    if (len == 0) return false;

    bool anySuccess = false;

    for (const wchar_t* p = drivesBuf; *p; p += wcslen(p) + 1) {
        if (GetDriveTypeW(p) != DRIVE_FIXED) continue;

        wchar_t fsName[32]{};
        if (!GetVolumeInformationW(p, nullptr, 0, nullptr, nullptr, nullptr, fsName, 32)) continue;
        if (_wcsicmp(fsName, L"NTFS") != 0) continue;

        wchar_t driveLetter = p[0];
        std::wstring volPath = L"\\\\.\\";
        volPath.push_back(driveLetter);
        volPath.push_back(L':');

        HANDLE hVol = CreateFileW(volPath.c_str(), GENERIC_READ,
                                  FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                  nullptr, OPEN_EXISTING, 0, nullptr);
        if (hVol == INVALID_HANDLE_VALUE) {
            continue; // Not elevated — will cleanly fall back to fast parallel walk.
        }

        USN_JOURNAL_DATA journalData{};
        DWORD bytesReturned = 0;
        if (!DeviceIoControl(hVol, FSCTL_QUERY_USN_JOURNAL, nullptr, 0,
                             &journalData, sizeof(journalData), &bytesReturned, nullptr)) {
            CloseHandle(hVol);
            continue;
        }

        struct RawRec {
            uint64_t frn;
            uint64_t parentFrn;
            std::wstring name;
            bool isDir;
        };

        std::unordered_map<uint64_t, RawRec> dirMap;
        dirMap.reserve(65536);
        std::vector<RawRec> files;
        files.reserve(250000);

        MFT_ENUM_DATA enumData{};
        enumData.StartFileReferenceNumber = 0;
        enumData.LowUsn = 0;
        enumData.HighUsn = journalData.NextUsn;

        std::vector<uint8_t> buffer(256 * 1024);

        while (DeviceIoControl(hVol, FSCTL_ENUM_USN_DATA, &enumData, sizeof(enumData),
                               buffer.data(), static_cast<DWORD>(buffer.size()), &bytesReturned, nullptr)) {
            if (bytesReturned <= sizeof(USN)) break;

            DWORD offset = sizeof(USN);
            while (offset < bytesReturned) {
                auto* rec = reinterpret_cast<USN_RECORD*>(buffer.data() + offset);
                if (rec->RecordLength == 0) break;

                if (rec->FileNameLength > 0) {
                    std::wstring_view fname(
                        reinterpret_cast<const wchar_t*>(reinterpret_cast<const uint8_t*>(rec) + rec->FileNameOffset),
                        rec->FileNameLength / sizeof(wchar_t));
                    bool isDir = (rec->FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;

                    if (isDir) {
                        dirMap.emplace(rec->FileReferenceNumber,
                                       RawRec{rec->FileReferenceNumber, rec->ParentFileReferenceNumber, std::wstring(fname), true});
                    } else {
                        files.push_back(RawRec{rec->FileReferenceNumber, rec->ParentFileReferenceNumber, std::wstring(fname), false});
                    }
                }
                offset += rec->RecordLength;
            }
            enumData.StartFileReferenceNumber = *reinterpret_cast<DWORDLONG*>(buffer.data());
        }

        CloseHandle(hVol);
        anySuccess = true;

        // Reconstruct directory paths iteratively with memoization
        std::wstring rootStr;
        rootStr.push_back(driveLetter);
        rootStr += L":";

        std::unordered_map<uint64_t, int32_t> resolvedDirIdx; // -1 = skipped
        resolvedDirIdx.reserve(dirMap.size());

        std::function<int32_t(uint64_t, int)> resolveDir = [&](uint64_t frn, int depth) -> int32_t {
            if (depth > 64) return -1;
            auto it = resolvedDirIdx.find(frn);
            if (it != resolvedDirIdx.end()) return it->second;

            auto dit = dirMap.find(frn);
            if (dit == dirMap.end()) {
                // Root directory FRN (typically 5)
                uint32_t idx = static_cast<uint32_t>(data.directories.size());
                data.directories.push_back(rootStr);
                data.directoriesLower.push_back(toLowerAsciiFast(rootStr));
                resolvedDirIdx[frn] = static_cast<int32_t>(idx);
                return static_cast<int32_t>(idx);
            }

            std::wstring nameLower = toLowerAsciiFast(dit->second.name);
            if (shouldSkipDirName(nameLower)) {
                resolvedDirIdx[frn] = -1;
                return -1;
            }

            int32_t parentIdx = resolveDir(dit->second.parentFrn, depth + 1);
            if (parentIdx < 0) {
                resolvedDirIdx[frn] = -1;
                return -1;
            }

            std::wstring fullPath = data.directories[parentIdx] + L"\\" + dit->second.name;
            std::wstring fullLower = toLowerAsciiFast(fullPath);
            if (shouldSkipPathLower(fullLower)) {
                resolvedDirIdx[frn] = -1;
                return -1;
            }

            uint32_t idx = static_cast<uint32_t>(data.directories.size());
            data.directories.push_back(std::move(fullPath));
            data.directoriesLower.push_back(std::move(fullLower));
            resolvedDirIdx[frn] = static_cast<int32_t>(idx);

            // Also index the folder itself as searchable!
            FlatEntry fe{};
            fe.dirIdx = static_cast<uint32_t>(parentIdx);
            fe.flags = kFlagIsDir;
            appendToArena(data.nameArena, data.nameLowerArena, dit->second.name, fe.nameOffset, fe.nameLen);
            data.entries.push_back(fe);
            return static_cast<int32_t>(idx);
        };

        for (const auto& [frn, rec] : dirMap) {
            resolveDir(frn, 0);
        }

        for (const auto& f : files) {
            auto pit = resolvedDirIdx.find(f.parentFrn);
            if (pit == resolvedDirIdx.end() || pit->second < 0) continue;
            FlatEntry fe{};
            fe.dirIdx = static_cast<uint32_t>(pit->second);
            fe.flags = 0;
            appendToArena(data.nameArena, data.nameLowerArena, f.name, fe.nameOffset, fe.nameLen);
            data.entries.push_back(fe);
        }
    }

    return anySuccess;
}

void FlatFileIndex::buildFromParallelWalk(IndexData& data) {
    struct WalkTask {
        std::wstring path;
        int maxDepth;
    };

    std::deque<WalkTask> queue;
    std::unordered_set<std::wstring> queuedLower;

    auto addRoot = [&](const std::wstring& path, int maxDepth) {
        if (path.empty()) return;
        std::wstring clean = path;
        while (clean.size() > 3 && (clean.back() == L'\\' || clean.back() == L'/')) clean.pop_back();
        if (GetFileAttributesW(clean.c_str()) == INVALID_FILE_ATTRIBUTES) return;
        std::wstring low = toLowerAsciiFast(clean);
        if (queuedLower.insert(low).second) {
            queue.push_back({clean, maxDepth});
        }
    };

    // 1. User profile (Desktop, Documents, Downloads, Projects, etc.)
    PWSTR pProfile = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Profile, 0, nullptr, &pProfile)) && pProfile) {
        addRoot(pProfile, 14);
        CoTaskMemFree(pProfile);
    }

    // 2. Non-system fixed drives (e.g. D:\, E:\)
    wchar_t drivesBuf[256]{};
    if (GetLogicalDriveStringsW(static_cast<DWORD>(std::size(drivesBuf) - 1), drivesBuf) > 0) {
        wchar_t sysDrive = L'C';
        wchar_t winDir[MAX_PATH]{};
        if (GetWindowsDirectoryW(winDir, MAX_PATH) > 0) sysDrive = winDir[0];

        for (const wchar_t* p = drivesBuf; *p; p += wcslen(p) + 1) {
            if (GetDriveTypeW(p) != DRIVE_FIXED) continue;
            if (towupper(p[0]) != towupper(sysDrive)) {
                std::wstring root(p, 2); // e.g. "D:"
                addRoot(root, 12);
            }
        }
    }

    // 3. Common root-level user/dev folders on C:\ (e.g., C:\Projects, C:\Dev, C:\Tools, C:\Program Files)
    wchar_t winDir[MAX_PATH]{};
    std::wstring sysRoot = L"C:";
    if (GetWindowsDirectoryW(winDir, MAX_PATH) >= 2) {
        sysRoot = std::wstring(1, winDir[0]) + L":";
    }
    WIN32_FIND_DATAW rfd{};
    HANDLE rh = FindFirstFileExW((sysRoot + L"\\*").c_str(), FindExInfoBasic, &rfd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (rh != INVALID_HANDLE_VALUE) {
        do {
            if (!(rfd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
            if (rfd.cFileName[0] == L'.') continue;
            if (rfd.dwFileAttributes & (FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_REPARSE_POINT)) continue;
            std::wstring low = toLowerAsciiFast(rfd.cFileName);
            if (low == L"windows" || low == L"users" || low == L"programdata" ||
                low == L"recovery" || low == L"perflogs" || shouldSkipDirName(low)) {
                continue;
            }
            int depth = (low == L"program files" || low == L"program files (x86)") ? 3 : 10;
            addRoot(sysRoot + L"\\" + rfd.cFileName, depth);
        } while (FindNextFileW(rh, &rfd));
        FindClose(rh);
    }

    // Multi-threaded work queue
    std::mutex qMutex;
    std::condition_variable qCv;
    std::atomic<int> activeWorkers{0};
    bool finished = false;

    struct ThreadChunk {
        std::vector<std::wstring> dirs;
        std::vector<std::wstring> dirsLower;
        std::vector<FlatEntry> entries;
        std::wstring nameArena;
        std::wstring nameLowerArena;
    };

    const unsigned int hw = std::thread::hardware_concurrency();
    const unsigned int numThreads = std::clamp(hw > 0 ? hw : 4u, 2u, 6u);
    std::vector<ThreadChunk> chunks(numThreads);
    std::vector<std::thread> workers;
    workers.reserve(numThreads);

    constexpr size_t kMaxEntriesPerThread = 90000;

    for (unsigned int tid = 0; tid < numThreads; ++tid) {
        workers.emplace_back([&, tid]() {
            ThreadChunk& chunk = chunks[tid];
            chunk.dirs.reserve(4096);
            chunk.dirsLower.reserve(4096);
            chunk.entries.reserve(32768);
            chunk.nameArena.reserve(512 * 1024);
            chunk.nameLowerArena.reserve(512 * 1024);

            while (true) {
                WalkTask task;
                {
                    std::unique_lock<std::mutex> lock(qMutex);
                    qCv.wait(lock, [&]() { return !queue.empty() || finished; });
                    if (finished && queue.empty()) break;
                    if (queue.empty()) continue;
                    task = std::move(queue.front());
                    queue.pop_front();
                    activeWorkers.fetch_add(1, std::memory_order_relaxed);
                }

                if (chunk.entries.size() < kMaxEntriesPerThread) {
                    std::wstring dirLower = toLowerAsciiFast(task.path);
                    if (!shouldSkipPathLower(dirLower)) {
                        uint32_t localDirIdx = static_cast<uint32_t>(chunk.dirs.size());
                        chunk.dirs.push_back(task.path);
                        chunk.dirsLower.push_back(std::move(dirLower));

                        std::wstring pattern = task.path + L"\\*";
                        WIN32_FIND_DATAW fd{};
                        HANDLE h = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &fd,
                                                    FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
                        if (h != INVALID_HANDLE_VALUE) {
                            std::vector<WalkTask> subTasks;
                            do {
                                if (fd.cFileName[0] == L'.' &&
                                    (fd.cFileName[1] == L'\0' || (fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0'))) {
                                    continue;
                                }
                                bool isDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
                                bool isReparse = (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;

                                if (isDir) {
                                    std::wstring subLower = toLowerAsciiFast(fd.cFileName);
                                    if (shouldSkipDirName(subLower)) continue;

                                    FlatEntry fe{};
                                    fe.dirIdx = localDirIdx;
                                    fe.flags = kFlagIsDir;
                                    appendToArena(chunk.nameArena, chunk.nameLowerArena, fd.cFileName, fe.nameOffset, fe.nameLen);
                                    chunk.entries.push_back(fe);

                                    if (!isReparse && task.maxDepth > 0) {
                                        subTasks.push_back({task.path + L"\\" + fd.cFileName, task.maxDepth - 1});
                                    }
                                } else {
                                    FlatEntry fe{};
                                    fe.dirIdx = localDirIdx;
                                    fe.flags = 0;
                                    appendToArena(chunk.nameArena, chunk.nameLowerArena, fd.cFileName, fe.nameOffset, fe.nameLen);
                                    chunk.entries.push_back(fe);
                                }
                            } while (FindNextFileW(h, &fd) && chunk.entries.size() < kMaxEntriesPerThread);
                            FindClose(h);

                            if (!subTasks.empty()) {
                                std::lock_guard<std::mutex> lock(qMutex);
                                for (auto& st : subTasks) {
                                    queue.push_back(std::move(st));
                                }
                                qCv.notify_all();
                            }
                        }
                    }
                }

                {
                    std::lock_guard<std::mutex> lock(qMutex);
                    int rem = activeWorkers.fetch_sub(1, std::memory_order_relaxed) - 1;
                    if (rem == 0 && queue.empty()) {
                        finished = true;
                        qCv.notify_all();
                    }
                }
            }
        });
    }

    for (auto& t : workers) t.join();

    // Merge thread-local arenas into one contiguous flat buffer
    size_t totalDirs = 0, totalEntries = 0, totalChars = 0;
    for (const auto& c : chunks) {
        totalDirs += c.dirs.size();
        totalEntries += c.entries.size();
        totalChars += c.nameArena.size();
    }

    data.directories.reserve(totalDirs);
    data.directoriesLower.reserve(totalDirs);
    data.entries.reserve(totalEntries);
    data.nameArena.reserve(totalChars);
    data.nameLowerArena.reserve(totalChars);

    for (auto& c : chunks) {
        uint32_t dirBase = static_cast<uint32_t>(data.directories.size());
        uint32_t charBase = static_cast<uint32_t>(data.nameArena.size());

        for (auto& d : c.dirs) data.directories.push_back(std::move(d));
        for (auto& dl : c.dirsLower) data.directoriesLower.push_back(std::move(dl));
        data.nameArena.append(c.nameArena);
        data.nameLowerArena.append(c.nameLowerArena);

        for (auto fe : c.entries) {
            fe.dirIdx += dirBase;
            fe.nameOffset += charBase;
            data.entries.push_back(fe);
        }
    }
}

bool FlatFileIndex::saveCacheToDisk() const {
    // Take a clean snapshot of active (non-deleted) entries under shared read lock
    std::vector<std::wstring> dirs;
    std::vector<FlatEntry> activeEntries;
    std::wstring arena;
    bool mft = usedMft_.load(std::memory_order_relaxed);

    {
        std::shared_lock<std::shared_mutex> lock(rwMutex_);
        if (data_.entries.empty()) return false;

        dirs = data_.directories;
        activeEntries.reserve(data_.entries.size());
        arena.reserve(data_.nameArena.size());

        for (const auto& fe : data_.entries) {
            if (fe.flags & kFlagDeleted) continue;
            if (fe.dirIdx >= dirs.size()) continue;
            if (static_cast<size_t>(fe.nameOffset) + fe.nameLen > data_.nameArena.size()) continue;

            FlatEntry compact{};
            compact.dirIdx = fe.dirIdx;
            compact.nameOffset = static_cast<uint32_t>(arena.size());
            compact.nameLen = fe.nameLen;
            compact.flags = static_cast<uint16_t>(fe.flags & kFlagIsDir);
            arena.append(data_.nameArena.data() + fe.nameOffset, fe.nameLen);
            activeEntries.push_back(compact);
        }
    }

    if (activeEntries.empty()) return false;

    // Pack all directory strings into one contiguous buffer + length table for 1-shot I/O
    std::vector<uint32_t> dirLens;
    dirLens.reserve(dirs.size());
    size_t totalDirChars = 0;
    for (const auto& d : dirs) {
        dirLens.push_back(static_cast<uint32_t>(d.size()));
        totalDirChars += d.size();
    }
    std::wstring dirBlob;
    dirBlob.reserve(totalDirChars);
    for (const auto& d : dirs) dirBlob.append(d);

    struct CacheHeader {
        uint32_t magic;
        uint32_t version;
        uint32_t usedMft;
        uint32_t dirCount;
        uint64_t dirBlobChars;
        uint32_t entryCount;
        uint32_t reserved;
        uint64_t arenaChars;
    };

    CacheHeader hdr{};
    hdr.magic = kCacheMagic;
    hdr.version = kCacheVersion;
    hdr.usedMft = mft ? 1u : 0u;
    hdr.dirCount = static_cast<uint32_t>(dirs.size());
    hdr.dirBlobChars = dirBlob.size();
    hdr.entryCount = static_cast<uint32_t>(activeEntries.size());
    hdr.arenaChars = arena.size();

    std::wstring finalPath = cacheFilePath();
    std::wstring tmpPath = finalPath + L".tmp";

    HANDLE h = CreateFileW(tmpPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;

    bool ok = writeAll(h, &hdr, sizeof(hdr)) &&
              writeAll(h, dirLens.data(), dirLens.size() * sizeof(uint32_t)) &&
              writeAll(h, dirBlob.data(), dirBlob.size() * sizeof(wchar_t)) &&
              writeAll(h, activeEntries.data(), activeEntries.size() * sizeof(FlatEntry)) &&
              writeAll(h, arena.data(), arena.size() * sizeof(wchar_t));
    CloseHandle(h);

    if (!ok) {
        DeleteFileW(tmpPath.c_str());
        return false;
    }

    if (!MoveFileExW(tmpPath.c_str(), finalPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmpPath.c_str());
        return false;
    }
    return true;
}

bool FlatFileIndex::loadCacheFromDisk() {
    auto t0 = std::chrono::steady_clock::now();

    std::wstring path = cacheFilePath();
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                           FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;

    struct CacheHeader {
        uint32_t magic;
        uint32_t version;
        uint32_t usedMft;
        uint32_t dirCount;
        uint64_t dirBlobChars;
        uint32_t entryCount;
        uint32_t reserved;
        uint64_t arenaChars;
    };

    CacheHeader hdr{};
    if (!readAll(h, &hdr, sizeof(hdr)) ||
        hdr.magic != kCacheMagic ||
        hdr.version != kCacheVersion ||
        hdr.dirCount == 0 ||
        hdr.entryCount == 0 ||
        hdr.dirCount > 5'000'000u ||
        hdr.entryCount > 20'000'000u ||
        hdr.dirBlobChars > 500'000'000ull ||
        hdr.arenaChars > 500'000'000ull) {
        CloseHandle(h);
        return false;
    }

    std::vector<uint32_t> dirLens(hdr.dirCount);
    std::wstring dirBlob(static_cast<size_t>(hdr.dirBlobChars), L'\0');
    IndexData loaded;
    loaded.entries.resize(hdr.entryCount);
    loaded.nameArena.resize(static_cast<size_t>(hdr.arenaChars));

    bool ok = readAll(h, dirLens.data(), dirLens.size() * sizeof(uint32_t)) &&
              readAll(h, dirBlob.data(), dirBlob.size() * sizeof(wchar_t)) &&
              readAll(h, loaded.entries.data(), loaded.entries.size() * sizeof(FlatEntry)) &&
              readAll(h, loaded.nameArena.data(), loaded.nameArena.size() * sizeof(wchar_t));
    CloseHandle(h);
    if (!ok) return false;

    // Reconstruct directory vectors + lowercased copies in linear cache-friendly passes
    loaded.directories.reserve(hdr.dirCount);
    loaded.directoriesLower.reserve(hdr.dirCount);
    size_t off = 0;
    for (uint32_t len : dirLens) {
        if (off + len > dirBlob.size()) return false;
        std::wstring d(dirBlob.data() + off, len);
        loaded.directoriesLower.push_back(toLowerAsciiFast(d));
        loaded.directories.push_back(std::move(d));
        off += len;
    }

    // Build nameLowerArena in one tight ASCII-fast pass
    loaded.nameLowerArena.resize(loaded.nameArena.size());
    const wchar_t* src = loaded.nameArena.data();
    wchar_t* dst = loaded.nameLowerArena.data();
    const size_t nChars = loaded.nameArena.size();
    for (size_t i = 0; i < nChars; ++i) {
        wchar_t c = src[i];
        dst[i] = (c >= L'A' && c <= L'Z') ? static_cast<wchar_t>(c + 32) : c;
    }

    size_t files = 0, folders = 0;
    for (const auto& e : loaded.entries) {
        if (e.dirIdx >= loaded.directories.size() ||
            static_cast<size_t>(e.nameOffset) + e.nameLen > loaded.nameArena.size()) {
            return false;
        }
        if (e.flags & kFlagIsDir) ++folders;
        else ++files;
    }

    {
        std::unique_lock<std::shared_mutex> lock(rwMutex_);
        data_ = std::move(loaded);
    }

    auto t1 = std::chrono::steady_clock::now();
    double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();

    usedMft_.store(hdr.usedMft != 0, std::memory_order_relaxed);
    fileCount_.store(files, std::memory_order_relaxed);
    folderCount_.store(folders, std::memory_order_relaxed);
    lastBuildMs_.store(ms, std::memory_order_relaxed);
    ready_.store(true, std::memory_order_release);
    return true;
}

void FlatFileIndex::buildIndex() {
    auto t0 = std::chrono::steady_clock::now();

    IndexData nextData;
    bool mft = tryBuildFromNtfsMft(nextData);
    if (!mft) {
        buildFromParallelWalk(nextData);
    }

    size_t files = 0, folders = 0;
    for (const auto& e : nextData.entries) {
        if (e.flags & kFlagIsDir) ++folders;
        else ++files;
    }

    {
        std::unique_lock<std::shared_mutex> lock(rwMutex_);
        data_ = std::move(nextData);
    }

    auto t1 = std::chrono::steady_clock::now();
    double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();

    usedMft_.store(mft, std::memory_order_relaxed);
    fileCount_.store(files, std::memory_order_relaxed);
    folderCount_.store(folders, std::memory_order_relaxed);
    lastBuildMs_.store(ms, std::memory_order_relaxed);
    ready_.store(true, std::memory_order_release);

    // Persist fresh snapshot atomically for instant future cold starts
    saveCacheToDisk();
}

void FlatFileIndex::startLiveWatcher() {
    stopLiveWatcher();

    PWSTR pProfile = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_Profile, 0, nullptr, &pProfile)) || !pProfile) {
        return;
    }
    std::wstring watchRoot(pProfile);
    CoTaskMemFree(pProfile);

    stopWatcher_.store(false, std::memory_order_release);
    if (watcherStopEvent_) ResetEvent(watcherStopEvent_);

    watcherThread_ = std::thread([this, root = std::move(watchRoot)]() {
        watcherThreadLoop(root);
    });
}

void FlatFileIndex::stopLiveWatcher() {
    stopWatcher_.store(true, std::memory_order_release);
    if (watcherStopEvent_) SetEvent(watcherStopEvent_);
    if (watcherThread_.joinable()) {
        watcherThread_.join();
    }
}

void FlatFileIndex::upsertLiveEntry(const std::wstring& fullPath, bool isDir) {
    std::wstring parent = parentDirFromPath(fullPath);
    std::wstring name = fileNameFromPath(fullPath);
    if (parent.empty() || name.empty()) return;

    std::wstring parentLower = toLowerAsciiFast(parent);
    if (shouldSkipPathLower(parentLower)) return;
    if (isDir && shouldSkipDirName(toLowerAsciiFast(name))) return;

    std::unique_lock<std::shared_mutex> lock(rwMutex_);
    uint32_t dirIdx = UINT32_MAX;
    for (size_t i = 0; i < data_.directoriesLower.size(); ++i) {
        if (data_.directoriesLower[i] == parentLower) {
            dirIdx = static_cast<uint32_t>(i);
            break;
        }
    }
    if (dirIdx == UINT32_MAX) {
        dirIdx = static_cast<uint32_t>(data_.directories.size());
        data_.directories.push_back(parent);
        data_.directoriesLower.push_back(parentLower);
    }

    FlatEntry fe{};
    fe.dirIdx = dirIdx;
    fe.flags = isDir ? kFlagIsDir : 0;
    appendToArena(data_.nameArena, data_.nameLowerArena, name, fe.nameOffset, fe.nameLen);
    data_.entries.push_back(fe);

    if (isDir) folderCount_.fetch_add(1, std::memory_order_relaxed);
    else fileCount_.fetch_add(1, std::memory_order_relaxed);
}

void FlatFileIndex::markLiveDeleted(const std::wstring& fullPath) {
    std::wstring parentLower = toLowerAsciiFast(parentDirFromPath(fullPath));
    std::wstring nameLower = toLowerAsciiFast(fileNameFromPath(fullPath));
    if (parentLower.empty() || nameLower.empty()) return;

    std::unique_lock<std::shared_mutex> lock(rwMutex_);
    for (auto& fe : data_.entries) {
        if (fe.flags & kFlagDeleted) continue;
        if (fe.nameLen != nameLower.size()) continue;
        if (data_.directoriesLower[fe.dirIdx] != parentLower) continue;
        std::wstring_view cand(data_.nameLowerArena.data() + fe.nameOffset, fe.nameLen);
        if (cand == nameLower) {
            fe.flags |= kFlagDeleted;
            break;
        }
    }
}

void FlatFileIndex::watcherThreadLoop(std::wstring watchRoot) {
    HANDLE hDir = CreateFileW(
        watchRoot.c_str(),
        FILE_LIST_DIRECTORY,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED,
        nullptr);

    if (hDir == INVALID_HANDLE_VALUE) return;

    HANDLE ioEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!ioEvent) {
        CloseHandle(hDir);
        return;
    }

    std::vector<uint8_t> buf(64 * 1024);

    while (!stopWatcher_.load(std::memory_order_acquire)) {
        OVERLAPPED ov{};
        ov.hEvent = ioEvent;
        ResetEvent(ioEvent);

        DWORD bytes = 0;
        BOOL ok = ReadDirectoryChangesW(
            hDir,
            buf.data(),
            static_cast<DWORD>(buf.size()),
            TRUE,
            FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME,
            &bytes,
            &ov,
            nullptr);

        if (!ok && GetLastError() != ERROR_IO_PENDING) break;

        HANDLE waits[2] = {watcherStopEvent_, ioEvent};
        DWORD wr = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
        if (wr == WAIT_OBJECT_0 || stopWatcher_.load(std::memory_order_acquire)) {
            CancelIo(hDir);
            break;
        }

        if (wr == WAIT_OBJECT_0 + 1 && GetOverlappedResult(hDir, &ov, &bytes, FALSE) && bytes > 0) {
            const uint8_t* ptr = buf.data();
            while (true) {
                const auto* fni = reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(ptr);
                std::wstring rel(fni->FileName, fni->FileNameLength / sizeof(wchar_t));
                std::wstring full = watchRoot + L"\\" + rel;

                if (fni->Action == FILE_ACTION_ADDED || fni->Action == FILE_ACTION_RENAMED_NEW_NAME) {
                    DWORD attrs = GetFileAttributesW(full.c_str());
                    if (attrs != INVALID_FILE_ATTRIBUTES) {
                        upsertLiveEntry(full, (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0);
                    }
                } else if (fni->Action == FILE_ACTION_REMOVED || fni->Action == FILE_ACTION_RENAMED_OLD_NAME) {
                    markLiveDeleted(full);
                }

                if (fni->NextEntryOffset == 0) break;
                ptr += fni->NextEntryOffset;
            }
        }
    }

    CloseHandle(ioEvent);
    CloseHandle(hDir);
}

void FlatFileIndex::queryFiles(std::wstring_view lowerQuery,
                               const std::vector<std::wstring>& queryTokens,
                               bool wantFiles,
                               bool wantFolders,
                               size_t maxResults,
                               std::vector<SearchMatch>& outMatches) const {
    if (lowerQuery.empty() || maxResults == 0) return;

    std::shared_lock<std::shared_mutex> lock(rwMutex_);
    if (data_.entries.empty()) return;

    struct Candidate {
        double score;
        uint32_t entryIdx;
    };

    // Keep a bounded top-K list during the linear arena scan
    std::vector<Candidate> top;
    top.reserve(maxResults * 2 + 16);
    double minTopScore = 0.0;

    const auto* entries = data_.entries.data();
    const size_t n = data_.entries.size();
    const wchar_t* lowerBase = data_.nameLowerArena.data();

    // Pre-extract first token for ultra-fast rejection
    std::wstring_view fastNeedle = queryTokens.empty() ? lowerQuery : std::wstring_view(queryTokens[0]);

    for (uint32_t i = 0; i < n; ++i) {
        const FlatEntry& fe = entries[i];
        if (fe.flags & kFlagDeleted) continue;

        bool isDir = (fe.flags & kFlagIsDir) != 0;
        if (isDir && !wantFolders) continue;
        if (!isDir && !wantFiles) continue;

        std::wstring_view nameLower(lowerBase + fe.nameOffset, fe.nameLen);

        // Quick rejection for single-token queries without path separators
        if (queryTokens.size() <= 1 && lowerQuery.find(L'\\') == std::wstring_view::npos &&
            lowerQuery.find(L'/') == std::wstring_view::npos) {
            if (nameLower.find(fastNeedle) == std::wstring_view::npos) continue;
        }

        const std::wstring& dirLower = data_.directoriesLower[fe.dirIdx];
        double s = scoreFileNameMatch(nameLower, dirLower, lowerQuery, queryTokens, isDir);
        if (s <= 0.0) continue;

        if (top.size() < maxResults || s > minTopScore) {
            top.push_back({s, i});
            if (top.size() >= maxResults * 2) {
                std::partial_sort(top.begin(), top.begin() + static_cast<ptrdiff_t>(maxResults), top.end(),
                                  [](const Candidate& a, const Candidate& b) { return a.score > b.score; });
                top.resize(maxResults);
                minTopScore = top.back().score;
            }
        }
    }

    if (top.size() > maxResults) {
        std::partial_sort(top.begin(), top.begin() + static_cast<ptrdiff_t>(maxResults), top.end(),
                          [](const Candidate& a, const Candidate& b) { return a.score > b.score; });
        top.resize(maxResults);
    } else {
        std::sort(top.begin(), top.end(),
                  [](const Candidate& a, const Candidate& b) { return a.score > b.score; });
    }

    // Materialize SearchMatch structs only for the tiny top-K winners
    for (const auto& c : top) {
        const FlatEntry& fe = data_.entries[c.entryIdx];
        bool isDir = (fe.flags & kFlagIsDir) != 0;
        std::wstring name(data_.nameArena.data() + fe.nameOffset, fe.nameLen);
        const std::wstring& dir = data_.directories[fe.dirIdx];
        std::wstring fullPath = dir + L"\\" + name;

        SearchMatch m;
        m.category = isDir ? ItemCategory::Folder : ItemCategory::File;
        m.appKind = AppKind::Unknown;
        m.score = c.score;
        m.id = (isDir ? L"dir:" : L"file:") + toLowerAsciiFast(fullPath);
        m.displayName = std::move(name);
        m.subtitle = dir;
        m.launchTarget = fullPath;
        m.workingDir = isDir ? fullPath : dir;
        m.iconPath = fullPath;
        if (isDir) {
            m.badge = L"Folder";
        } else {
            std::wstring ext = fileExtLowerFromPath(m.displayName);
            m.badge = ext.empty() ? L"File" : ext;
        }
        outMatches.push_back(std::move(m));
    }
}

FlatFileIndex::AblationResult FlatFileIndex::benchmarkArenaVsNaive(const std::vector<std::wstring>& lowerQueries) const {
    AblationResult res;
    std::shared_lock<std::shared_mutex> lock(rwMutex_);
    if (data_.entries.empty()) return res;

    // 1. Compute flat arena memory footprint
    res.entryCount = data_.entries.size();
    res.flatBytes = data_.entries.capacity() * sizeof(FlatEntry) +
                    data_.nameArena.capacity() * sizeof(wchar_t) +
                    data_.nameLowerArena.capacity() * sizeof(wchar_t) +
                    data_.directories.capacity() * sizeof(std::wstring) +
                    data_.directoriesLower.capacity() * sizeof(std::wstring);
    for (const auto& d : data_.directories) res.flatBytes += d.capacity() * sizeof(wchar_t);
    for (const auto& d : data_.directoriesLower) res.flatBytes += d.capacity() * sizeof(wchar_t);

    // 2. Construct naive baseline: each file owns heap-allocated std::wstring name + full path
    struct NaiveFile {
        std::wstring nameLower;
        std::wstring dirLower;
        bool isDir;
    };
    std::vector<NaiveFile> naive;
    naive.reserve(data_.entries.size());
    size_t naiveHeap = naive.capacity() * sizeof(NaiveFile);

    for (const auto& fe : data_.entries) {
        if (fe.flags & kFlagDeleted) continue;
        NaiveFile nf;
        nf.nameLower.assign(data_.nameLowerArena.data() + fe.nameOffset, fe.nameLen);
        nf.dirLower = data_.directoriesLower[fe.dirIdx];
        nf.isDir = (fe.flags & kFlagIsDir) != 0;
        // Count per-object heap allocations beyond SSO (~15 wchar_t on libstdc++)
        if (nf.nameLower.capacity() > 7) naiveHeap += (nf.nameLower.capacity() + 1) * sizeof(wchar_t) + 16;
        if (nf.dirLower.capacity() > 7) naiveHeap += (nf.dirLower.capacity() + 1) * sizeof(wchar_t) + 16;
        naive.push_back(std::move(nf));
    }
    res.naiveBytes = naiveHeap;

    // Prevent dead-code elimination
    volatile size_t sink = 0;

    res.flatLatenciesMs.reserve(lowerQueries.size());
    res.naiveLatenciesMs.reserve(lowerQueries.size());

    // Warmup both
    for (size_t w = 0; w < std::min<size_t>(5, lowerQueries.size()); ++w) {
        auto toks = splitTokens(lowerQueries[w]);
        std::vector<SearchMatch> tmp;
        queryFiles(lowerQueries[w], toks, true, true, 8, tmp);
        sink += tmp.size();
    }

    // Measure Flat Arena (using exact queryFiles path)
    for (const auto& q : lowerQueries) {
        auto toks = splitTokens(q);
        std::vector<SearchMatch> matches;
        auto t0 = std::chrono::steady_clock::now();
        queryFiles(q, toks, true, true, 8, matches);
        auto t1 = std::chrono::steady_clock::now();
        sink += matches.size();
        res.flatLatenciesMs.push_back(std::chrono::duration<double, std::milli>(t1 - t0).count());
    }

    // Measure Naive std::vector<NaiveFile> using the exact same scoring function
    for (const auto& q : lowerQueries) {
        auto toks = splitTokens(q);
        std::wstring_view fastNeedle = toks.empty() ? std::wstring_view(q) : std::wstring_view(toks[0]);
        bool singleNoSlash = (toks.size() <= 1 && q.find(L'\\') == std::wstring::npos && q.find(L'/') == std::wstring::npos);

        auto t0 = std::chrono::steady_clock::now();
        std::vector<std::pair<double, size_t>> top;
        top.reserve(24);
        double minTop = 0.0;
        for (size_t i = 0; i < naive.size(); ++i) {
            const auto& nf = naive[i];
            if (singleNoSlash && nf.nameLower.find(fastNeedle) == std::wstring::npos) continue;
            double s = scoreFileNameMatch(nf.nameLower, nf.dirLower, q, toks, nf.isDir);
            if (s <= 0.0) continue;
            if (top.size() < 8 || s > minTop) {
                top.emplace_back(s, i);
                if (top.size() >= 16) {
                    std::partial_sort(top.begin(), top.begin() + 8, top.end(),
                                      [](const auto& a, const auto& b) { return a.first > b.first; });
                    top.resize(8);
                    minTop = top.back().first;
                }
            }
        }
        auto t1 = std::chrono::steady_clock::now();
        sink += top.size();
        res.naiveLatenciesMs.push_back(std::chrono::duration<double, std::milli>(t1 - t0).count());
    }

    (void)sink;
    return res;
}

} // namespace fs_app
