#include "app_indexer.h"
#include "pe_inspector.h"
#include "string_utils.h"

#include <windows.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <propsys.h>
#include <propkey.h>
#include <objbase.h>

#include <algorithm>
#include <fstream>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace fs_app {

namespace {

struct MsixAppInfo {
    std::wstring aumid;
    std::wstring packageName;       // e.g. "OpenAI.Codex"
    std::wstring packageFamilyName; // e.g. "OpenAI.Codex_2p2nqsd0c76g0"
    std::wstring packageFullName;
    std::wstring installLocation;
    std::wstring displayName;
    std::wstring publisher;
    std::wstring executable;
    std::wstring logoPath;
    bool hidden = false;
};

static std::string readFileUtf8(const std::wstring& path) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return {};
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart <= 0 || sz.QuadPart > 2 * 1024 * 1024) {
        CloseHandle(h);
        return {};
    }
    std::string data(static_cast<size_t>(sz.QuadPart), '\0');
    DWORD read = 0;
    if (!ReadFile(h, data.data(), static_cast<DWORD>(data.size()), &read, nullptr)) {
        CloseHandle(h);
        return {};
    }
    CloseHandle(h);
    data.resize(read);
    return data;
}

static std::string extractXmlAttr(std::string_view tag, std::string_view attrName) {
    std::string pattern = std::string(attrName) + "=\"";
    size_t pos = tag.find(pattern);
    if (pos == std::string_view::npos) {
        pattern = std::string(attrName) + "='";
        pos = tag.find(pattern);
        if (pos == std::string_view::npos) return {};
    }
    char quote = pattern.back();
    pos += pattern.size();
    size_t end = tag.find(quote, pos);
    if (end == std::string_view::npos) return {};
    return std::string(tag.substr(pos, end - pos));
}

static std::string extractXmlTagText(std::string_view xml, std::string_view tagName) {
    std::string openTag = "<" + std::string(tagName) + ">";
    std::string closeTag = "</" + std::string(tagName) + ">";
    size_t start = xml.find(openTag);
    if (start == std::string_view::npos) return {};
    start += openTag.size();
    size_t end = xml.find(closeTag, start);
    if (end == std::string_view::npos) return {};
    return std::string(xml.substr(start, end - start));
}

static std::wstring resolveIndirectResource(const std::wstring& packageFullName, const std::wstring& raw) {
    if (raw.empty()) return {};
    if (raw.rfind(L"ms-resource:", 0) != 0) return raw;

    std::wstring res = raw.substr(12); // after "ms-resource:"
    while (!res.empty() && res.front() == L'/') res.erase(res.begin());

    // Try standard MSIX indirect string form: @{PackageFullName?ms-resource://.../Resources/...}
    std::vector<std::wstring> candidates;
    if (res.find(L"Resources/") == 0 || res.find(L"resources/") == 0) {
        candidates.push_back(L"@{" + packageFullName + L"?ms-resource:///" + res + L"}");
    } else if (res.find(L'/') != std::wstring::npos) {
        candidates.push_back(L"@{" + packageFullName + L"?ms-resource://" + res + L"}");
        candidates.push_back(L"@{" + packageFullName + L"?ms-resource:///" + res + L"}");
    } else {
        candidates.push_back(L"@{" + packageFullName + L"?ms-resource:///Resources/" + res + L"}");
        candidates.push_back(L"@{" + packageFullName + L"?ms-resource://" + res + L"}");
    }

    wchar_t buf[512]{};
    for (const auto& c : candidates) {
        if (SUCCEEDED(SHLoadIndirectString(c.c_str(), buf, 512, nullptr)) && buf[0] != L'\0') {
            return std::wstring(buf);
        }
    }
    return {};
}

// Given PackageFullName like "OpenAI.Codex_26.1201.5006.0_x64__2p2nqsd0c76g0",
// extracts PackageName ("OpenAI.Codex") and PackageFamilyName ("OpenAI.Codex_2p2nqsd0c76g0").
static void parsePackageFullName(const std::wstring& fullName,
                                 std::wstring& outPkgName,
                                 std::wstring& outFamilyName) {
    size_t firstUnderscore = fullName.find(L'_');
    size_t lastUnderscore = fullName.rfind(L'_');
    if (firstUnderscore == std::wstring::npos || lastUnderscore == std::wstring::npos ||
        lastUnderscore <= firstUnderscore) {
        outPkgName = fullName;
        outFamilyName = fullName;
        return;
    }
    outPkgName = fullName.substr(0, firstUnderscore);
    std::wstring pubId = fullName.substr(lastUnderscore + 1);
    outFamilyName = outPkgName + L"_" + pubId;
}

static bool isJunkShortcutName(const std::wstring& lowerName) {
    static const wchar_t* const kJunk[] = {
        L"uninstall", L"readme", L"release notes", L"license", L"website",
        L"documentation", L"manual", L"help", L"changelog", L"visit ", L"update "
    };
    for (const wchar_t* j : kJunk) {
        if (lowerName.find(j) != std::wstring::npos) return true;
    }
    return false;
}

static std::wstring readRegString(HKEY hKey, const wchar_t* valueName) {
    DWORD type = 0;
    DWORD size = 0;
    if (RegQueryValueExW(hKey, valueName, nullptr, &type, nullptr, &size) != ERROR_SUCCESS ||
        (type != REG_SZ && type != REG_EXPAND_SZ) || size < sizeof(wchar_t)) {
        return {};
    }
    std::wstring buf(size / sizeof(wchar_t), L'\0');
    if (RegQueryValueExW(hKey, valueName, nullptr, &type, reinterpret_cast<LPBYTE>(buf.data()), &size) != ERROR_SUCCESS) {
        return {};
    }
    while (!buf.empty() && buf.back() == L'\0') buf.pop_back();
    if (type == REG_EXPAND_SZ) {
        wchar_t expanded[MAX_PATH * 4]{};
        DWORD len = ExpandEnvironmentStringsW(buf.c_str(), expanded, static_cast<DWORD>(std::size(expanded)));
        if (len > 0 && len < std::size(expanded)) {
            return std::wstring(expanded);
        }
    }
    return buf;
}

static std::unordered_map<std::wstring, MsixAppInfo> scanMsixPackages() {
    std::unordered_map<std::wstring, MsixAppInfo> result;

    const wchar_t* regPath =
        L"Software\\Classes\\Local Settings\\Software\\Microsoft\\Windows\\CurrentVersion\\AppModel\\Repository\\Packages";
    HKEY hRoot = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, regPath, 0, KEY_READ, &hRoot) != ERROR_SUCCESS) {
        return result;
    }

    DWORD index = 0;
    wchar_t subName[512]{};
    DWORD subLen = 512;
    while (RegEnumKeyExW(hRoot, index++, subName, &subLen, nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS) {
        std::wstring fullName(subName, subLen);
        subLen = 512;

        HKEY hPkg = nullptr;
        if (RegOpenKeyExW(hRoot, fullName.c_str(), 0, KEY_READ, &hPkg) != ERROR_SUCCESS) {
            continue;
        }

        std::wstring rootFolder = readRegString(hPkg, L"PackageRootFolder");
        std::wstring regDisplay = readRegString(hPkg, L"DisplayName");
        RegCloseKey(hPkg);

        if (rootFolder.empty()) continue;

        std::wstring pkgName, familyName;
        parsePackageFullName(fullName, pkgName, familyName);

        std::wstring manifestPath = rootFolder + L"\\AppxManifest.xml";
        std::string xml = readFileUtf8(manifestPath);
        if (xml.empty()) continue;

        std::wstring propDisplay = utf8ToWide(extractXmlTagText(xml, "DisplayName"));
        std::wstring rawPublisher = utf8ToWide(extractXmlTagText(xml, "PublisherDisplayName"));
        std::wstring publisher = resolveIndirectResource(fullName, rawPublisher);
        if (publisher.rfind(L"ms-resource:", 0) == 0) publisher.clear();
        std::wstring propLogo = utf8ToWide(extractXmlTagText(xml, "Logo"));

        // Find <Application ...> blocks
        size_t pos = 0;
        while ((pos = xml.find("<Application ", pos)) != std::string::npos) {
            size_t tagEnd = xml.find('>', pos);
            if (tagEnd == std::string::npos) break;
            std::string_view appOpenTag(xml.data() + pos, tagEnd - pos + 1);

            size_t closePos = xml.find("</Application>", tagEnd);
            if (closePos == std::string::npos) closePos = xml.size();
            std::string_view appBlock(xml.data() + pos, closePos - pos);
            pos = closePos;

            std::string appIdUtf8 = extractXmlAttr(appOpenTag, "Id");
            std::string exeUtf8 = extractXmlAttr(appOpenTag, "Executable");
            if (appIdUtf8.empty()) continue;

            // Inspect VisualElements inside this Application block
            std::string veDisplay, veLogo, veAppListEntry;
            size_t vePos = appBlock.find("VisualElements");
            if (vePos != std::string_view::npos) {
                size_t veStart = appBlock.rfind('<', vePos);
                size_t veEnd = appBlock.find('>', vePos);
                if (veStart != std::string_view::npos && veEnd != std::string_view::npos) {
                    std::string_view veTag = appBlock.substr(veStart, veEnd - veStart + 1);
                    veDisplay = extractXmlAttr(veTag, "DisplayName");
                    veLogo = extractXmlAttr(veTag, "Square44x44Logo");
                    if (veLogo.empty()) veLogo = extractXmlAttr(veTag, "Square150x150Logo");
                    veAppListEntry = extractXmlAttr(veTag, "AppListEntry");
                }
            }

            if (veAppListEntry == "none") continue;
            // Skip headless helper applications without VisualElements
            if (vePos == std::string_view::npos) continue;

            MsixAppInfo info;
            info.packageFullName = fullName;
            info.packageName = pkgName;
            info.packageFamilyName = familyName;
            info.installLocation = rootFolder;
            info.aumid = familyName + L"!" + utf8ToWide(appIdUtf8);
            info.publisher = publisher;
            info.executable = utf8ToWide(exeUtf8);

            std::wstring rawDisp = utf8ToWide(veDisplay);
            if (rawDisp.empty()) rawDisp = propDisplay;
            if (rawDisp.empty()) rawDisp = regDisplay;

            std::wstring resolved = resolveIndirectResource(fullName, rawDisp);
            if (resolved.empty()) {
                // Fallback to clean segment of PackageName
                size_t dot = pkgName.rfind(L'.');
                resolved = (dot != std::wstring::npos && dot + 1 < pkgName.size()) ? pkgName.substr(dot + 1) : pkgName;
            }
            info.displayName = resolved;

            std::wstring logoRel = utf8ToWide(veLogo.empty() ? wideToUtf8(propLogo) : veLogo);
            if (!logoRel.empty()) {
                std::replace(logoRel.begin(), logoRel.end(), L'/', L'\\');
                info.logoPath = rootFolder + L"\\" + logoRel;
            }

            result[toLowerAsciiFast(info.aumid)] = std::move(info);
        }
    }

    RegCloseKey(hRoot);
    return result;
}

static std::wstring buildMsixAliases(const MsixAppInfo& m) {
    std::wstring a;
    auto add = [&](const std::wstring& s) {
        if (!s.empty()) {
            if (!a.empty()) a.push_back(L' ');
            a += s;
        }
    };

    add(m.packageName);
    // Split dotted package name so "OpenAI.Codex" yields "OpenAI" and "Codex" clearly
    std::wstring spacedPkg = m.packageName;
    std::replace(spacedPkg.begin(), spacedPkg.end(), L'.', L' ');
    add(spacedPkg);
    add(m.publisher);
    if (!m.executable.empty()) {
        add(fileStemFromPath(m.executable));
    }
    return toLowerAsciiFast(a);
}

static bool resolveShortcut(const std::wstring& lnkPath,
                            std::wstring& outTarget,
                            std::wstring& outArgs,
                            std::wstring& outWorkDir,
                            std::wstring& outDesc) {
    IShellLinkW* psl = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&psl));
    if (FAILED(hr) || !psl) return false;

    IPersistFile* ppf = nullptr;
    hr = psl->QueryInterface(IID_PPV_ARGS(&ppf));
    bool ok = false;
    if (SUCCEEDED(hr) && ppf) {
        if (SUCCEEDED(ppf->Load(lnkPath.c_str(), STGM_READ))) {
            wchar_t target[MAX_PATH * 2]{};
            wchar_t args[1024]{};
            wchar_t workDir[MAX_PATH * 2]{};
            wchar_t desc[512]{};

            WIN32_FIND_DATAW wfd{};
            if (SUCCEEDED(psl->GetPath(target, static_cast<int>(std::size(target)), &wfd, SLGP_RAWPATH))) {
                outTarget = target;
            }
            if (SUCCEEDED(psl->GetArguments(args, static_cast<int>(std::size(args))))) {
                outArgs = args;
            }
            if (SUCCEEDED(psl->GetWorkingDirectory(workDir, static_cast<int>(std::size(workDir))))) {
                outWorkDir = workDir;
            }
            if (SUCCEEDED(psl->GetDescription(desc, static_cast<int>(std::size(desc))))) {
                outDesc = desc;
            }
            ok = true;
        }
        ppf->Release();
    }
    psl->Release();
    return ok;
}

static void walkStartMenuDir(const std::wstring& dir,
                             int depth,
                             std::vector<IndexedItem>& items,
                             std::unordered_map<std::wstring, size_t>& dedupByName,
                             std::unordered_map<std::wstring, size_t>& dedupByTarget) {
    if (depth > 4) return;
    std::wstring pattern = dir + L"\\*";
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) return;

    do {
        if (fd.cFileName[0] == L'.' &&
            (fd.cFileName[1] == L'\0' || (fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0'))) {
            continue;
        }
        std::wstring fullPath = dir + L"\\" + fd.cFileName;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            walkStartMenuDir(fullPath, depth + 1, items, dedupByName, dedupByTarget);
            continue;
        }

        if (!endsWithInsensitive(fd.cFileName, L".lnk")) continue;

        std::wstring name = fileStemFromPath(fd.cFileName);
        std::wstring nameLower = toLowerAsciiFast(name);
        if (nameLower.empty() || isJunkShortcutName(nameLower)) continue;

        std::wstring target, args, workDir, desc;
        resolveShortcut(fullPath, target, args, workDir, desc);

        // Expand env vars if present in raw path
        if (!target.empty() && target.find(L'%') != std::wstring::npos) {
            wchar_t expanded[MAX_PATH * 2]{};
            DWORD n = ExpandEnvironmentStringsW(target.c_str(), expanded, static_cast<DWORD>(std::size(expanded)));
            if (n > 0 && n < std::size(expanded)) target = expanded;
        }

        std::wstring targetLower = toLowerAsciiFast(target);
        if (!targetLower.empty() && targetLower.find(L"unins") != std::wstring::npos) continue;

        // Check deduplication against already-indexed shell:AppsFolder items
        auto itName = dedupByName.find(nameLower);
        if (itName != dedupByName.end()) {
            IndexedItem& existing = items[itName->second];
            if (!target.empty()) {
                std::wstring stem = toLowerAsciiFast(fileStemFromPath(target));
                if (!stem.empty() && existing.aliasesLower.find(stem) == std::wstring::npos) {
                    existing.aliasesLower += L" " + stem;
                }
            }
            continue;
        }
        if (!targetLower.empty()) {
            auto itTarget = dedupByTarget.find(targetLower);
            if (itTarget != dedupByTarget.end()) {
                IndexedItem& existing = items[itTarget->second];
                if (existing.aliasesLower.find(nameLower) == std::wstring::npos) {
                    existing.aliasesLower += L" " + nameLower;
                }
                continue;
            }
        }

        AppKind kind = AppKind::GuiDesktop;
        std::wstring badge = L"App";
        if (!target.empty() && endsWithInsensitive(target, L".exe")) {
            PeSubsystem sub = inspectPeSubsystem(target);
            if (sub == PeSubsystem::Console) {
                kind = AppKind::ConsoleCli;
                badge = L"CLI";
            }
        }

        IndexedItem item;
        item.id = L"lnk:" + toLowerAsciiFast(fullPath);
        item.displayName = name;
        item.subtitle = !target.empty() ? target : fullPath;
        item.launchTarget = fullPath; // Launch via .lnk preserves icon, args, AUMID, working dir
        item.workingDir = workDir;
        item.iconPath = !target.empty() ? target : fullPath;
        item.badge = badge;
        item.nameLower = nameLower;
        item.pathLower = !targetLower.empty() ? targetLower : toLowerAsciiFast(fullPath);
        item.category = ItemCategory::App;
        item.appKind = kind;

        std::wstring aliases;
        if (!target.empty()) aliases += toLowerAsciiFast(fileStemFromPath(target));
        item.aliasesLower = trimWide(aliases);

        size_t idx = items.size();
        dedupByName[nameLower] = idx;
        if (!targetLower.empty()) dedupByTarget[targetLower] = idx;
        items.push_back(std::move(item));
    } while (FindNextFileW(h, &fd));

    FindClose(h);
}

static void scanLocalProgramsDir(const std::wstring& dir,
                                 int depth,
                                 std::vector<IndexedItem>& items,
                                 std::unordered_map<std::wstring, size_t>& dedupByTarget) {
    if (depth > 3) return;
    std::wstring pattern = dir + L"\\*";
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) return;

    do {
        if (fd.cFileName[0] == L'.') continue;
        std::wstring fullPath = dir + L"\\" + fd.cFileName;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            std::wstring dl = toLowerAsciiFast(fd.cFileName);
            if (dl == L"node_modules" || dl == L"locales" || dl == L"resources" ||
                dl == L"cache" || dl == L"temp" || dl == L"__pycache__" || dl == L"lib" || dl == L"include") {
                continue;
            }
            scanLocalProgramsDir(fullPath, depth + 1, items, dedupByTarget);
            continue;
        }

        if (!endsWithInsensitive(fd.cFileName, L".exe")) continue;

        std::wstring stem = fileStemFromPath(fd.cFileName);
        std::wstring stemLower = toLowerAsciiFast(stem);
        if (stemLower.empty() || isJunkShortcutName(stemLower) ||
            stemLower.find(L"unins") != std::wstring::npos ||
            stemLower.find(L"crash") != std::wstring::npos ||
            stemLower.find(L"helper") != std::wstring::npos ||
            stemLower.find(L"elevat") != std::wstring::npos ||
            stemLower.find(L"native-host") != std::wstring::npos ||
            stemLower.find(L"update") != std::wstring::npos) {
            continue;
        }

        std::wstring targetLower = toLowerAsciiFast(fullPath);
        if (dedupByTarget.count(targetLower)) continue;

        PeSubsystem sub = inspectPeSubsystem(fullPath);
        if (sub == PeSubsystem::Unknown || sub == PeSubsystem::Other) continue;

        IndexedItem item;
        item.id = L"exe:" + targetLower;
        item.displayName = stem;
        if (sub == PeSubsystem::Console) {
            item.displayName += L".exe";
            item.appKind = AppKind::ConsoleCli;
            item.badge = L"CLI";
        } else {
            item.appKind = AppKind::GuiDesktop;
            item.badge = L"App";
        }
        item.subtitle = fullPath;
        item.launchTarget = fullPath;
        item.workingDir = parentDirFromPath(fullPath);
        item.iconPath = fullPath;
        item.nameLower = toLowerAsciiFast(item.displayName);
        item.aliasesLower = stemLower + L" " + toLowerAsciiFast(fileNameFromPath(parentDirFromPath(fullPath)));
        item.pathLower = targetLower;
        item.category = ItemCategory::App;

        dedupByTarget[targetLower] = items.size();
        items.push_back(std::move(item));
    } while (FindNextFileW(h, &fd));

    FindClose(h);
}

static void scanAppPathsRegistry(HKEY rootKey,
                                 std::vector<IndexedItem>& items,
                                 std::unordered_map<std::wstring, size_t>& dedupByTarget) {
    HKEY hAppPaths = nullptr;
    if (RegOpenKeyExW(rootKey, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\App Paths", 0, KEY_READ, &hAppPaths) != ERROR_SUCCESS) {
        return;
    }

    DWORD idx = 0;
    wchar_t subName[256]{};
    DWORD subLen = 256;
    while (RegEnumKeyExW(hAppPaths, idx++, subName, &subLen, nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS) {
        std::wstring keyName(subName, subLen);
        subLen = 256;

        HKEY hSub = nullptr;
        if (RegOpenKeyExW(hAppPaths, keyName.c_str(), 0, KEY_READ, &hSub) != ERROR_SUCCESS) continue;
        std::wstring exePath = readRegString(hSub, L"");
        RegCloseKey(hSub);

        if (exePath.size() >= 2 && exePath.front() == L'"' && exePath.back() == L'"') {
            exePath = exePath.substr(1, exePath.size() - 2);
        }
        if (exePath.empty() || !endsWithInsensitive(exePath, L".exe")) continue;
        if (GetFileAttributesW(exePath.c_str()) == INVALID_FILE_ATTRIBUTES) continue;

        std::wstring targetLower = toLowerAsciiFast(exePath);
        if (dedupByTarget.count(targetLower)) continue;

        PeSubsystem sub = inspectPeSubsystem(exePath);
        if (sub == PeSubsystem::Unknown || sub == PeSubsystem::Other) continue;

        std::wstring stem = fileStemFromPath(keyName);
        std::wstring stemLower = toLowerAsciiFast(stem);
        if (isJunkShortcutName(stemLower)) continue;

        IndexedItem item;
        item.id = L"apppath:" + targetLower;
        item.displayName = stem;
        item.subtitle = exePath;
        item.launchTarget = exePath;
        item.workingDir = parentDirFromPath(exePath);
        item.iconPath = exePath;
        item.category = ItemCategory::App;
        item.appKind = (sub == PeSubsystem::Console) ? AppKind::ConsoleCli : AppKind::GuiDesktop;
        item.badge = (sub == PeSubsystem::Console) ? L"CLI" : L"App";
        item.nameLower = stemLower;
        item.aliasesLower = toLowerAsciiFast(fileStemFromPath(exePath)) + L" " + toLowerAsciiFast(keyName);
        item.pathLower = targetLower;

        dedupByTarget[targetLower] = items.size();
        items.push_back(std::move(item));
    }

    RegCloseKey(hAppPaths);
}

} // namespace

std::vector<IndexedItem> indexInstalledApps() {
    std::vector<IndexedItem> items;
    items.reserve(256);

    std::unordered_map<std::wstring, size_t> dedupByName;
    std::unordered_map<std::wstring, size_t> dedupByTarget;
    std::unordered_set<std::wstring> seenAumids;

    // 1. Pre-scan all MSIX manifests for PackageName / Publisher / Executable metadata.
    //    This is what lets "codex" find OpenAI.Codex even when its DisplayName is "ChatGPT"!
    auto msixMap = scanMsixPackages();

    // 2. Enumerate shell:AppsFolder (canonical Windows list of all Start + MSIX + Store apps).
    IShellItem* pAppsFolder = nullptr;
    if (SUCCEEDED(SHGetKnownFolderItem(FOLDERID_AppsFolder, KF_FLAG_DEFAULT, nullptr, IID_PPV_ARGS(&pAppsFolder))) && pAppsFolder) {
        IEnumShellItems* pEnum = nullptr;
        if (SUCCEEDED(pAppsFolder->BindToHandler(nullptr, BHID_EnumItems, IID_PPV_ARGS(&pEnum))) && pEnum) {
            IShellItem* pChild = nullptr;
            while (pEnum->Next(1, &pChild, nullptr) == S_OK && pChild) {
                PWSTR pName = nullptr;
                std::wstring dispName;
                if (SUCCEEDED(pChild->GetDisplayName(SIGDN_NORMALDISPLAY, &pName)) && pName) {
                    dispName = pName;
                    CoTaskMemFree(pName);
                }

                std::wstring aumid;
                IShellItem2* pItem2 = nullptr;
                if (SUCCEEDED(pChild->QueryInterface(IID_PPV_ARGS(&pItem2))) && pItem2) {
                    PWSTR pAumid = nullptr;
                    if (SUCCEEDED(pItem2->GetString(PKEY_AppUserModel_ID, &pAumid)) && pAumid) {
                        aumid = pAumid;
                        CoTaskMemFree(pAumid);
                    }
                    pItem2->Release();
                }

                std::wstring fsPath;
                PWSTR pFsPath = nullptr;
                if (SUCCEEDED(pChild->GetDisplayName(SIGDN_FILESYSPATH, &pFsPath)) && pFsPath) {
                    fsPath = pFsPath;
                    CoTaskMemFree(pFsPath);
                }

                pChild->Release();

                if (dispName.empty() || aumid.empty()) continue;
                std::wstring nameLower = toLowerAsciiFast(dispName);
                if (isJunkShortcutName(nameLower)) continue;

                std::wstring aumidLower = toLowerAsciiFast(aumid);
                if (seenAumids.count(aumidLower)) continue;
                seenAumids.insert(aumidLower);

                IndexedItem item;
                item.id = L"aumid:" + aumidLower;
                item.displayName = dispName;
                item.launchTarget = L"shell:AppsFolder\\" + aumid;
                item.iconPath = aumid;
                item.isAumidIcon = true;
                item.category = ItemCategory::App;
                item.nameLower = nameLower;

                auto itMsix = msixMap.find(aumidLower);
                if (itMsix != msixMap.end()) {
                    const MsixAppInfo& m = itMsix->second;
                    item.appKind = AppKind::MsixStore;
                    item.badge = L"App";
                    item.aliasesLower = buildMsixAliases(m);

                    // Build informative subtitle showing PackageName when it differs from DisplayName
                    std::wstring pkgLower = toLowerAsciiFast(m.packageName);
                    if (!m.packageName.empty() && pkgLower.find(nameLower) == std::wstring::npos) {
                        item.subtitle = m.packageName;
                        if (!m.publisher.empty()) item.subtitle += L" · " + m.publisher;
                        item.subtitle += L" · Desktop App";
                    } else if (!m.publisher.empty()) {
                        item.subtitle = m.publisher + L" · Desktop App";
                    } else {
                        item.subtitle = L"Installed App · " + m.packageName;
                    }
                    item.pathLower = toLowerAsciiFast(m.installLocation);
                } else {
                    // Win32 app registered in AppsFolder
                    item.appKind = AppKind::GuiDesktop;
                    item.badge = L"App";

                    if (!fsPath.empty() && endsWithInsensitive(fsPath, L".exe")) {
                        PeSubsystem sub = inspectPeSubsystem(fsPath);
                        if (sub == PeSubsystem::Console) {
                            item.appKind = AppKind::ConsoleCli;
                            item.badge = L"CLI";
                        }
                        item.subtitle = fsPath;
                        item.pathLower = toLowerAsciiFast(fsPath);
                        item.aliasesLower = toLowerAsciiFast(fileStemFromPath(fsPath));
                        dedupByTarget[item.pathLower] = items.size();
                    } else {
                        // AUMID itself often contains exe/folder info
                        item.subtitle = L"Installed App";
                        item.aliasesLower = aumidLower;
                        item.pathLower = aumidLower;
                    }
                }

                size_t idx = items.size();
                if (!dedupByName.count(nameLower)) dedupByName[nameLower] = idx;
                items.push_back(std::move(item));
            }
            pEnum->Release();
        }
        pAppsFolder->Release();
    }

    // 3. Add any visible MSIX packages that shell:AppsFolder might have missed.
    for (const auto& [aumidLower, m] : msixMap) {
        if (seenAumids.count(aumidLower)) continue;
        if (m.displayName.empty()) continue;

        IndexedItem item;
        item.id = L"aumid:" + aumidLower;
        item.displayName = m.displayName;
        item.subtitle = m.packageName + (m.publisher.empty() ? L"" : L" · " + m.publisher) + L" · Desktop App";
        item.launchTarget = L"shell:AppsFolder\\" + m.aumid;
        item.iconPath = m.aumid;
        item.isAumidIcon = true;
        item.category = ItemCategory::App;
        item.appKind = AppKind::MsixStore;
        item.badge = L"App";
        item.nameLower = toLowerAsciiFast(m.displayName);
        item.aliasesLower = buildMsixAliases(m);
        item.pathLower = toLowerAsciiFast(m.installLocation);

        seenAumids.insert(aumidLower);
        if (!dedupByName.count(item.nameLower)) dedupByName[item.nameLower] = items.size();
        items.push_back(std::move(item));
    }

    // 4. Scan User & Common Start Menu .lnk shortcuts to pick up anything not in AppsFolder
    //    and enrich aliases for existing entries.
    auto walkKnownFolder = [&](REFKNOWNFOLDERID rfid) {
        PWSTR pPath = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(rfid, 0, nullptr, &pPath)) && pPath) {
            walkStartMenuDir(pPath, 0, items, dedupByName, dedupByTarget);
            CoTaskMemFree(pPath);
        }
    };
    walkKnownFolder(FOLDERID_Programs);
    walkKnownFolder(FOLDERID_CommonPrograms);

    // 5. Scan App Paths registry (catches apps like winword, excel, pwsh, wt, chrome, etc.)
    scanAppPathsRegistry(HKEY_LOCAL_MACHINE, items, dedupByTarget);
    scanAppPathsRegistry(HKEY_CURRENT_USER, items, dedupByTarget);

    // 6. Scan %LOCALAPPDATA%\Programs for portable GUI apps & developer CLIs
    //    (PE inspector ensures GUI apps get "App" and CLI binaries like codex.exe get "CLI").
    PWSTR pLocalAppData = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &pLocalAppData)) && pLocalAppData) {
        std::wstring localPrograms = std::wstring(pLocalAppData) + L"\\Programs";
        CoTaskMemFree(pLocalAppData);
        if (GetFileAttributesW(localPrograms.c_str()) != INVALID_FILE_ATTRIBUTES) {
            scanLocalProgramsDir(localPrograms, 0, items, dedupByTarget);
        }
    }

    return items;
}

} // namespace fs_app
