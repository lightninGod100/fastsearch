#pragma once

#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace fs_app {

// Tracks local launch counts + recency in %LOCALAPPDATA%\FastSearch\frecency.tsv.
class FrecencyStore {
public:
    void load();
    void save() const;

    void recordLaunch(const std::wstring& id);
    double bonusScore(const std::wstring& id) const;
    std::vector<std::wstring> topRecentIds(size_t limit) const;

private:
    struct Record {
        uint32_t count = 0;
        int64_t lastUsedEpoch = 0;
    };

    static std::wstring storagePath();

    mutable std::mutex mutex_;
    std::unordered_map<std::wstring, Record> records_;
};

} // namespace fs_app
