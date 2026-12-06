#include "frecency.h"
#include "string_utils.h"

#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <cmath>
#include <ctime>
#include <fstream>
#include <sstream>

namespace fs_app {

std::wstring FrecencyStore::storagePath() {
    PWSTR pLocal = nullptr;
    std::wstring dir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &pLocal)) && pLocal) {
        dir = std::wstring(pLocal) + L"\\FastSearch";
        CoTaskMemFree(pLocal);
    } else {
        dir = L".";
    }
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir + L"\\frecency.tsv";
}

void FrecencyStore::load() {
    std::lock_guard<std::mutex> lock(mutex_);
    records_.clear();

    std::wstring path = storagePath();
    std::ifstream in(wideToUtf8(path));
    if (!in.is_open()) return;

    std::string line;
    while (std::getline(in, line)) {
        size_t t1 = line.find('\t');
        if (t1 == std::string::npos) continue;
        size_t t2 = line.find('\t', t1 + 1);
        if (t2 == std::string::npos) continue;

        std::wstring id = utf8ToWide(std::string_view(line).substr(0, t1));
        uint32_t count = static_cast<uint32_t>(std::strtoul(line.c_str() + t1 + 1, nullptr, 10));
        int64_t ts = std::strtoll(line.c_str() + t2 + 1, nullptr, 10);
        if (!id.empty() && count > 0) {
            records_[std::move(id)] = Record{count, ts};
        }
    }
}

void FrecencyStore::save() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::wstring path = storagePath();
    std::ofstream out(wideToUtf8(path), std::ios::trunc);
    if (!out.is_open()) return;

    for (const auto& [id, rec] : records_) {
        out << wideToUtf8(id) << '\t' << rec.count << '\t' << rec.lastUsedEpoch << '\n';
    }
}

void FrecencyStore::recordLaunch(const std::wstring& id) {
    if (id.empty()) return;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto& rec = records_[id];
        rec.count += 1;
        rec.lastUsedEpoch = static_cast<int64_t>(std::time(nullptr));
    }
    save();
}

double FrecencyStore::bonusScore(const std::wstring& id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = records_.find(id);
    if (it == records_.end()) return 0.0;

    int64_t now = static_cast<int64_t>(std::time(nullptr));
    double ageHours = std::max(0.0, static_cast<double>(now - it->second.lastUsedEpoch) / 3600.0);
    double recencyFactor = 1.0 / (1.0 + ageHours / 72.0); // Half-life ~3 days
    double freqBoost = std::log2(1.0 + static_cast<double>(it->second.count)) * 12.0;
    return std::min(48.0, freqBoost * (0.45 + 0.55 * recencyFactor));
}

std::vector<std::wstring> FrecencyStore::topRecentIds(size_t limit) const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<std::pair<std::wstring, double>> scored;
    scored.reserve(records_.size());

    int64_t now = static_cast<int64_t>(std::time(nullptr));
    for (const auto& [id, rec] : records_) {
        double ageHours = std::max(0.0, static_cast<double>(now - rec.lastUsedEpoch) / 3600.0);
        double s = std::log2(1.0 + static_cast<double>(rec.count)) / (1.0 + ageHours / 168.0);
        scored.emplace_back(id, s);
    }

    std::sort(scored.begin(), scored.end(),
              [](const auto& a, const auto& b) { return a.second > b.second; });

    std::vector<std::wstring> out;
    for (size_t i = 0; i < std::min(limit, scored.size()); ++i) {
        out.push_back(scored[i].first);
    }
    return out;
}

} // namespace fs_app
