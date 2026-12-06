#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace fs_app {

enum class ItemCategory : uint8_t {
    App = 0,
    Setting = 1,
    File = 2,
    Folder = 3
};

enum class AppKind : uint8_t {
    Unknown = 0,
    GuiDesktop = 1,   // PE GUI subsystem or Start Menu GUI shortcut
    MsixStore = 2,    // Packaged MSIX / Store desktop app (launched via AUMID)
    ConsoleCli = 3,   // PE CUI subsystem (CLI tool — e.g., codex.exe, node.exe)
    SettingItem = 4
};

enum class FilterMode : uint8_t {
    All = 0,
    Apps = 1,
    Settings = 2,
    Files = 3
};

struct IndexedItem {
    std::wstring id;               // Unique key for frecency & deduplication
    std::wstring displayName;      // Primary title shown in UI
    std::wstring subtitle;         // Secondary line (folder path, package name, setting description)
    std::wstring launchTarget;     // Path, shell:AppsFolder\AUMID, ms-settings:..., or control command
    std::wstring launchArgs;       // Optional arguments (from .lnk or settings)
    std::wstring workingDir;       // Optional working directory
    std::wstring iconPath;         // Path to exe/lnk/png or AUMID for icon extraction
    std::wstring badge;            // Short tag: "App", "MSIX", "CLI", "Setting", "Folder", ".pdf", etc.

    // Lowercased search fields for zero-allocation hot-path matching
    std::wstring nameLower;
    std::wstring aliasesLower;     // Package name, publisher, exe stem, keywords, synonyms
    std::wstring pathLower;        // Lowercased full path for path/folder queries

    ItemCategory category = ItemCategory::File;
    AppKind appKind = AppKind::Unknown;
    bool isAumidIcon = false;      // True if icon should be extracted via shell:AppsFolder\<AUMID>
    uint64_t fileSize = 0;
};

struct SearchMatch {
    ItemCategory category = ItemCategory::File;
    AppKind appKind = AppKind::Unknown;
    double score = 0.0;

    std::wstring id;
    std::wstring displayName;
    std::wstring subtitle;
    std::wstring launchTarget;
    std::wstring launchArgs;
    std::wstring workingDir;
    std::wstring iconPath;
    std::wstring badge;
    bool isAumidIcon = false;
    bool matchedViaAlias = false;  // True when matched via PackageName/keyword (e.g., "OpenAI.Codex")
    std::wstring matchedAliasHint; // Optional hint to display (e.g., "OpenAI.Codex")
};

struct IndexStats {
    size_t appCount = 0;
    size_t settingCount = 0;
    size_t fileCount = 0;
    size_t folderCount = 0;
    bool usedMft = false;
    bool fileIndexReady = false;
    double appIndexMs = 0.0;
    double fileIndexMs = 0.0;
};

} // namespace fs_app
