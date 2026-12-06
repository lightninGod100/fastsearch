#include "launcher.h"
#include "string_utils.h"

#include <windows.h>
#include <shellapi.h>

namespace fs_app {

namespace {

static bool hasWindowsTerminal() {
    wchar_t buf[MAX_PATH]{};
    DWORD n = SearchPathW(nullptr, L"wt.exe", nullptr, MAX_PATH, buf, nullptr);
    return n > 0 && n < MAX_PATH;
}

} // namespace

bool launchSearchMatch(const SearchMatch& match, bool runAsAdmin, bool forceTerminal) {
    if (match.launchTarget.empty()) return false;

    // 1. MSIX / Store Apps (shell:AppsFolder\<AUMID>)
    if (match.launchTarget.rfind(L"shell:AppsFolder\\", 0) == 0) {
        SHELLEXECUTEINFOW sei{};
        sei.cbSize = sizeof(sei);
        sei.lpVerb = L"open";
        sei.lpFile = L"explorer.exe";
        sei.lpParameters = match.launchTarget.c_str();
        sei.nShow = SW_SHOWNORMAL;
        return ShellExecuteExW(&sei) == TRUE;
    }

    // 2. CLI binaries or explicit "Open in Terminal": open inside persistent Windows Terminal / cmd /k
    if (forceTerminal || match.appKind == AppKind::ConsoleCli) {
        std::wstring workDir = match.workingDir;
        if (workDir.empty()) {
            workDir = (match.category == ItemCategory::Folder) ? match.launchTarget : parentDirFromPath(match.launchTarget);
        }

        if (match.category == ItemCategory::Folder) {
            std::wstring args = L"-d \"" + workDir + L"\"";
            if (hasWindowsTerminal()) {
                SHELLEXECUTEINFOW sei{};
                sei.cbSize = sizeof(sei);
                sei.lpVerb = runAsAdmin ? L"runas" : L"open";
                sei.lpFile = L"wt.exe";
                sei.lpParameters = args.c_str();
                sei.nShow = SW_SHOWNORMAL;
                return ShellExecuteExW(&sei) == TRUE;
            }
            SHELLEXECUTEINFOW sei{};
            sei.cbSize = sizeof(sei);
            sei.lpVerb = runAsAdmin ? L"runas" : L"open";
            sei.lpFile = L"cmd.exe";
            sei.lpDirectory = workDir.c_str();
            sei.nShow = SW_SHOWNORMAL;
            return ShellExecuteExW(&sei) == TRUE;
        }

        // Launch CLI tool inside persistent shell so output stays visible instead of flashing closed
        if (hasWindowsTerminal()) {
            std::wstring params;
            if (!workDir.empty()) params += L"-d \"" + workDir + L"\" ";
            params += L"cmd /k \"\"" + match.launchTarget + L"\"\"";
            SHELLEXECUTEINFOW sei{};
            sei.cbSize = sizeof(sei);
            sei.lpVerb = runAsAdmin ? L"runas" : L"open";
            sei.lpFile = L"wt.exe";
            sei.lpParameters = params.c_str();
            sei.nShow = SW_SHOWNORMAL;
            return ShellExecuteExW(&sei) == TRUE;
        } else {
            std::wstring params = L"/k \"\"" + match.launchTarget + L"\"\"";
            SHELLEXECUTEINFOW sei{};
            sei.cbSize = sizeof(sei);
            sei.lpVerb = runAsAdmin ? L"runas" : L"open";
            sei.lpFile = L"cmd.exe";
            sei.lpParameters = params.c_str();
            sei.lpDirectory = workDir.empty() ? nullptr : workDir.c_str();
            sei.nShow = SW_SHOWNORMAL;
            return ShellExecuteExW(&sei) == TRUE;
        }
    }

    // 3. Standard GUI apps, .lnk shortcuts, Settings URIs, Control Panel applets, Files & Folders
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.lpVerb = runAsAdmin ? L"runas" : L"open";
    sei.lpFile = match.launchTarget.c_str();
    sei.lpParameters = match.launchArgs.empty() ? nullptr : match.launchArgs.c_str();
    sei.lpDirectory = match.workingDir.empty() ? nullptr : match.workingDir.c_str();
    sei.nShow = SW_SHOWNORMAL;
    return ShellExecuteExW(&sei) == TRUE;
}

bool openContainingFolder(const SearchMatch& match) {
    if (match.launchTarget.empty()) return false;
    if (match.launchTarget.rfind(L"shell:", 0) == 0 ||
        match.launchTarget.rfind(L"ms-settings:", 0) == 0) {
        return false;
    }

    std::wstring param = L"/select,\"" + match.launchTarget + L"\"";
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.lpVerb = L"open";
    sei.lpFile = L"explorer.exe";
    sei.lpParameters = param.c_str();
    sei.nShow = SW_SHOWNORMAL;
    return ShellExecuteExW(&sei) == TRUE;
}

bool copyPathToClipboard(const SearchMatch& match) {
    if (match.launchTarget.empty()) return false;
    if (!OpenClipboard(nullptr)) return false;
    EmptyClipboard();

    size_t bytes = (match.launchTarget.size() + 1) * sizeof(wchar_t);
    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (hMem) {
        void* dst = GlobalLock(hMem);
        if (dst) {
            memcpy(dst, match.launchTarget.c_str(), bytes);
            GlobalUnlock(hMem);
            SetClipboardData(CF_UNICODETEXT, hMem);
        } else {
            GlobalFree(hMem);
        }
    }
    CloseClipboard();
    return hMem != nullptr;
}

} // namespace fs_app
