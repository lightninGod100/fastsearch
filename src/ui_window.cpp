#include "ui_window.h"
#include "launcher.h"
#include "string_utils.h"

#include <dwmapi.h>
#include <shlobj.h>
#include <windowsx.h>
#include <objidl.h>
#include <gdiplus.h>

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <thread>

namespace fs_app {

namespace {

static constexpr int kHotkeyId = 1;
static constexpr UINT kTrayCmdOpen = 1001;
static constexpr UINT kTrayCmdRebuild = 1003;
static constexpr UINT kTrayCmdStartup = 1004;
static constexpr UINT kTrayCmdExit = 1005;
static constexpr UINT kTrayCmdHotkeyBase = 1100;
static constexpr UINT kTrayCmdAnchorBase = 1200; // 1200=MatchStart, 1201=BottomLeft, 1202=CenterScreen

struct HotkeyPreset {
    UINT mods;
    UINT vk;
    const wchar_t* label;
};

static constexpr HotkeyPreset kHotkeyPresets[] = {
    {MOD_ALT | MOD_NOREPEAT, 'Q', L"Alt+Q"},
    {MOD_ALT | MOD_NOREPEAT, VK_OEM_3, L"Alt+`"},
    {MOD_WIN | MOD_NOREPEAT, VK_OEM_3, L"Win+`"},
    {MOD_ALT | MOD_NOREPEAT, VK_SPACE, L"Alt+Space"},
    {MOD_CONTROL | MOD_NOREPEAT, VK_SPACE, L"Ctrl+Space"},
    {MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, VK_SPACE, L"Ctrl+Alt+Space"},
};

static constexpr UINT kCtxCmdOpen = 2001;
static constexpr UINT kCtxCmdAdmin = 2002;
static constexpr UINT kCtxCmdTerminal = 2003;
static constexpr UINT kCtxCmdFolder = 2004;
static constexpr UINT kCtxCmdCopy = 2005;

static constexpr DWORD kDwmaCornerPref = 33; // DWMWA_WINDOW_CORNER_PREFERENCE
static constexpr DWORD kDwmaUseDarkMode = 20;
static constexpr DWORD kDwmaBorderColor = 34;

static void addRoundedRectPath(Gdiplus::GraphicsPath& path, float x, float y, float w, float h, float r) {
    float d = r * 2.0f;
    path.AddArc(x, y, d, d, 180.0f, 90.0f);
    path.AddArc(x + w - d, y, d, d, 270.0f, 90.0f);
    path.AddArc(x + w - d, y + h - d, d, d, 0.0f, 90.0f);
    path.AddArc(x, y + h - d, d, d, 90.0f, 90.0f);
    path.CloseFigure();
}

static std::wstring formatNumberCommas(size_t n) {
    std::wstring s = std::to_wstring(n);
    int insertPos = static_cast<int>(s.length()) - 3;
    while (insertPos > 0) {
        s.insert(static_cast<size_t>(insertPos), 1, L',');
        insertPos -= 3;
    }
    return s;
}

} // namespace

SearchWindow::SearchWindow(SearchEngine& engine) : engine_(engine) {}

SearchWindow::~SearchWindow() {
    removeTrayIcon();
    if (hwnd_) {
        UnregisterHotKey(hwnd_, kHotkeyId);
    }
    if (hEditFont_) DeleteObject(hEditFont_);
    if (hEditBrush_) DeleteObject(hEditBrush_);
    if (hAppIcon_) DestroyIcon(hAppIcon_);
    if (hTrayIcon_) DestroyIcon(hTrayIcon_);
}

bool SearchWindow::create(HINSTANCE hInstance) {
    hInstance_ = hInstance;

    hAppIcon_ = static_cast<HICON>(LoadImageW(
        hInstance, MAKEINTRESOURCEW(IDI_FASTSEARCH_APPICON), IMAGE_ICON,
        GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), LR_DEFAULTCOLOR));
    hTrayIcon_ = static_cast<HICON>(LoadImageW(
        hInstance, MAKEINTRESOURCEW(IDI_FASTSEARCH_APPICON), IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR));

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW | CS_DROPSHADOW;
    wc.lpfnWndProc = wndProcThunk;
    wc.hInstance = hInstance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = hAppIcon_ ? hAppIcon_ : LoadIconW(nullptr, IDI_APPLICATION);
    wc.hIconSm = hTrayIcon_ ? hTrayIcon_ : wc.hIcon;
    wc.lpszClassName = L"FastSearchPopupClass";
    if (!RegisterClassExW(&wc)) {
        return false;
    }

    // Compute DPI scale on primary monitor
    HDC hdcScreen = GetDC(nullptr);
    int dpi = GetDeviceCaps(hdcScreen, LOGPIXELSX);
    ReleaseDC(nullptr, hdcScreen);
    dpiScale_ = std::max(1.0f, static_cast<float>(dpi) / 96.0f);

    auto sc = [this](int px) { return static_cast<int>(px * dpiScale_); };
    winW_ = sc(680);
    winH_ = sc(560);
    searchBarH_ = sc(58);
    filterBarH_ = sc(36);
    footerH_ = sc(32);
    rowH_ = sc(48);
    headerH_ = sc(26);

    hwnd_ = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
        L"FastSearchPopupClass",
        L"FastSearch",
        WS_POPUP | WS_CLIPCHILDREN,
        0, 0, winW_, winH_,
        nullptr, nullptr, hInstance, this);

    if (!hwnd_) return false;

    // Enable Windows 11 dark mode, native rounded corners, and crisp border
    BOOL dark = TRUE;
    DwmSetWindowAttribute(hwnd_, kDwmaUseDarkMode, &dark, sizeof(dark));
    DWORD cornerPref = 2; // DWMWCP_ROUND
    DwmSetWindowAttribute(hwnd_, kDwmaCornerPref, &cornerPref, sizeof(cornerPref));
    COLORREF borderCol = RGB(58, 66, 82);
    DwmSetWindowAttribute(hwnd_, kDwmaBorderColor, &borderCol, sizeof(borderCol));

    // Create dark seamless search input edit box
    hEditBrush_ = CreateSolidBrush(RGB(22, 26, 33));
    hEditFont_ = CreateFontW(
        -sc(17), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");

    int editLeft = sc(48);
    int editTop = sc(16);
    int editW = winW_ - sc(92);
    int editH = sc(28);

    hEdit_ = CreateWindowExW(
        0, L"EDIT", L"",
        WS_CHILD | WS_VISIBLE | ES_LEFT | ES_AUTOHSCROLL,
        editLeft, editTop, editW, editH,
        hwnd_, reinterpret_cast<HMENU>(101), hInstance, nullptr);

    SendMessageW(hEdit_, WM_SETFONT, reinterpret_cast<WPARAM>(hEditFont_), TRUE);
    SetWindowLongPtrW(hEdit_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
    origEditProc_ = reinterpret_cast<WNDPROC>(
        SetWindowLongPtrW(hEdit_, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(editSubclassProc)));

    // Load persisted user preferences (hotkey preset & Win7 bottom-left anchor)
    loadConfig();

    // Register preferred hotkey (default: Alt+Q — clean 2-key combo with zero conflicts)
    int preferred = hotkeyPreset_;
    activeHotkeyLabel_ = L"None";
    hotkeyPreset_ = -1;
    if (preferred < 0 || preferred >= static_cast<int>(std::size(kHotkeyPresets)) ||
        !tryRegisterHotkeyPreset(preferred)) {
        for (int i = 0; i < static_cast<int>(std::size(kHotkeyPresets)); ++i) {
            if (tryRegisterHotkeyPreset(i)) {
                break;
            }
        }
    }

    setupTrayIcon();
    onQueryChanged();
    return true;
}

static std::wstring configFilePath() {
    PWSTR pLocal = nullptr;
    std::wstring dir = L".";
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &pLocal)) && pLocal) {
        dir = std::wstring(pLocal) + L"\\FastSearch";
        CoTaskMemFree(pLocal);
    }
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir + L"\\config.ini";
}

void SearchWindow::loadConfig() {
    std::ifstream in(wideToUtf8(configFilePath()));
    if (!in.is_open()) return;
    std::string line;
    while (std::getline(in, line)) {
        if (line.rfind("hotkey=", 0) == 0) {
            hotkeyPreset_ = std::atoi(line.c_str() + 7);
        } else if (line.rfind("anchorMode=", 0) == 0) {
            int m = std::atoi(line.c_str() + 11);
            if (m >= 0 && m <= 2) anchorMode_ = static_cast<AnchorMode>(m);
        } else if (line.rfind("anchorBottomLeft=", 0) == 0) {
            anchorMode_ = (std::atoi(line.c_str() + 17) != 0) ? AnchorMode::BottomLeft : AnchorMode::CenterScreen;
        }
    }
}

void SearchWindow::saveConfig() const {
    std::ofstream out(wideToUtf8(configFilePath()), std::ios::trunc);
    if (!out.is_open()) return;
    out << "hotkey=" << hotkeyPreset_ << "\n";
    out << "anchorMode=" << static_cast<int>(anchorMode_) << "\n";
}

bool SearchWindow::tryRegisterHotkeyPreset(int presetIdx) {
    if (presetIdx < 0 || presetIdx >= static_cast<int>(std::size(kHotkeyPresets))) return false;
    const auto& p = kHotkeyPresets[presetIdx];
    UnregisterHotKey(hwnd_, kHotkeyId);
    if (RegisterHotKey(hwnd_, kHotkeyId, p.mods, p.vk)) {
        hotkeyPreset_ = presetIdx;
        activeHotkeyLabel_ = p.label;
        if (trayAdded_) {
            std::wstring tip = L"FastSearch — Instant Local Search (" + activeHotkeyLabel_ + L")";
            wcsncpy_s(nid_.szTip, tip.c_str(), _TRUNCATE);
            Shell_NotifyIconW(NIM_MODIFY, &nid_);
        }
        InvalidateRect(hwnd_, nullptr, FALSE);
        return true;
    }
    // Re-register previous preset if switch failed
    if (hotkeyPreset_ >= 0 && hotkeyPreset_ < static_cast<int>(std::size(kHotkeyPresets))) {
        const auto& prev = kHotkeyPresets[hotkeyPreset_];
        RegisterHotKey(hwnd_, kHotkeyId, prev.mods, prev.vk);
    }
    return false;
}

void SearchWindow::setupTrayIcon() {
    nid_.cbSize = sizeof(nid_);
    nid_.hWnd = hwnd_;
    nid_.uID = 1;
    nid_.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    nid_.uCallbackMessage = WM_FASTSEARCH_TRAY;
    nid_.hIcon = hTrayIcon_ ? hTrayIcon_ : LoadIconW(nullptr, IDI_APPLICATION);
    std::wstring tip = L"FastSearch — Instant Local Search (" + activeHotkeyLabel_ + L")";
    wcsncpy_s(nid_.szTip, tip.c_str(), _TRUNCATE);
    trayAdded_ = Shell_NotifyIconW(NIM_ADD, &nid_) == TRUE;
}

void SearchWindow::removeTrayIcon() {
    if (trayAdded_) {
        Shell_NotifyIconW(NIM_DELETE, &nid_);
        trayAdded_ = false;
    }
}

static bool isWindowsTaskbarCentered() {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced",
                      0, KEY_READ, &hKey) != ERROR_SUCCESS) {
        return false;
    }
    DWORD val = 1; // Windows 11 defaults to centered when key is absent
    DWORD sz = sizeof(val);
    DWORD type = 0;
    if (RegQueryValueExW(hKey, L"TaskbarAl", nullptr, &type, reinterpret_cast<LPBYTE>(&val), &sz) != ERROR_SUCCESS) {
        val = 1;
    }
    RegCloseKey(hKey);
    return val != 0;
}

void SearchWindow::positionWindow() {
    POINT pt{};
    GetCursorPos(&pt);
    HMONITOR hMon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(hMon, &mi);

    RECT wa = mi.rcWork;
    int margin = static_cast<int>(12 * dpiScale_);
    int x = 0, y = 0;

    if (anchorMode_ == AnchorMode::MatchStart) {
        y = wa.bottom - winH_ - margin;
        if (isWindowsTaskbarCentered()) {
            x = wa.left + ((wa.right - wa.left) - winW_) / 2;
        } else {
            x = wa.left + margin;
        }
    } else if (anchorMode_ == AnchorMode::BottomLeft) {
        // Classic Windows 7 Start-panel placement: bottom-left right above the taskbar
        x = wa.left + margin;
        y = wa.bottom - winH_ - margin;
    } else {
        // Spotlight / centered upper-third placement
        x = wa.left + ((wa.right - wa.left) - winW_) / 2;
        y = wa.top + ((wa.bottom - wa.top) - winH_) / 3;
    }

    SetWindowPos(hwnd_, HWND_TOPMOST, x, y, winW_, winH_, SWP_NOACTIVATE);
}

void SearchWindow::showPopup() {
    lastShowTick_ = GetTickCount64();
    positionWindow();

    // Reliably bring popup to foreground on Windows 10/11 even when invoked from another app
    HWND hFg = GetForegroundWindow();
    DWORD fgThread = hFg ? GetWindowThreadProcessId(hFg, nullptr) : 0;
    DWORD curThread = GetCurrentThreadId();
    bool attached = (fgThread != 0 && fgThread != curThread) &&
                    (AttachThreadInput(curThread, fgThread, TRUE) != FALSE);

    ShowWindow(hwnd_, SW_SHOW);
    SetWindowPos(hwnd_, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
    BringWindowToTop(hwnd_);
    SetForegroundWindow(hwnd_);
    SetActiveWindow(hwnd_);
    SetFocus(hEdit_);

    if (attached) {
        AttachThreadInput(curThread, fgThread, FALSE);
    }

    SendMessageW(hEdit_, EM_SETSEL, 0, -1); // Select previous query so typing replaces immediately
    visible_ = true;
    onQueryChanged();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void SearchWindow::hidePopup() {
    ShowWindow(hwnd_, SW_HIDE);
    visible_ = false;
    lastHideTick_ = GetTickCount64();
}

void SearchWindow::togglePopup() {
    if (visible_ && IsWindowVisible(hwnd_)) {
        hidePopup();
    } else if (GetTickCount64() - lastHideTick_ < 350) {
        // Prevent double-bounce when clicking the pinned taskbar icon while already open
        return;
    } else {
        showPopup();
    }
}

void SearchWindow::notifyIndexReady() {
    if (hwnd_) {
        PostMessageW(hwnd_, WM_FASTSEARCH_INDEX_READY, 0, 0);
    }
}

void SearchWindow::onQueryChanged() {
    int len = GetWindowTextLengthW(hEdit_);
    std::wstring q(static_cast<size_t>(len), L'\0');
    if (len > 0) {
        GetWindowTextW(hEdit_, q.data(), len + 1);
    }
    currentQuery_ = std::move(q);
    lastResponse_ = engine_.query(currentQuery_, filterMode_);
    rebuildDisplayRows();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void SearchWindow::rebuildDisplayRows() {
    rows_.clear();
    scrollOffsetPx_ = 0;

    auto addSection = [&](const wchar_t* title, const std::vector<SearchMatch>& items) {
        if (items.empty()) return;
        DisplayRow hdr;
        hdr.isHeader = true;
        hdr.headerTitle = title;
        rows_.push_back(std::move(hdr));
        for (const auto& m : items) {
            DisplayRow r;
            r.isHeader = false;
            r.match = m;
            rows_.push_back(std::move(r));
        }
    };

    if (currentQuery_.empty()) {
        addSection(L"FREQUENT & INSTALLED APPS", lastResponse_.apps);
        addSection(L"QUICK SETTINGS & CONTROL PANEL", lastResponse_.settings);
    } else {
        // Order sections dynamically so the strongest match is ALWAYS #1 on Enter
        // (e.g., "display" puts Display Settings first, "codex" puts OpenAI.Codex App first,
        // "fastsearch" puts Files & Folders first!)
        struct GroupRef {
            const wchar_t* title;
            const std::vector<SearchMatch>* items;
            double topScore;
        };
        std::vector<GroupRef> groups;
        if (!lastResponse_.apps.empty()) {
            groups.push_back({L"PROGRAMS & APPS", &lastResponse_.apps, lastResponse_.apps[0].score});
        }
        if (!lastResponse_.settings.empty()) {
            groups.push_back({L"CONTROL PANEL & SETTINGS", &lastResponse_.settings, lastResponse_.settings[0].score});
        }
        if (!lastResponse_.files.empty()) {
            groups.push_back({L"FILES & FOLDERS", &lastResponse_.files, lastResponse_.files[0].score});
        }
        std::stable_sort(groups.begin(), groups.end(),
                         [](const GroupRef& a, const GroupRef& b) { return a.topScore > b.topScore; });
        for (const auto& g : groups) {
            addSection(g.title, *g.items);
        }
    }

    selectedRow_ = -1;
    for (int i = 0; i < static_cast<int>(rows_.size()); ++i) {
        if (!rows_[i].isHeader) {
            selectedRow_ = i;
            break;
        }
    }

    int totalContentH = 0;
    for (const auto& r : rows_) {
        totalContentH += r.isHeader ? headerH_ : rowH_;
    }
    int listViewportH = winH_ - searchBarH_ - filterBarH_ - footerH_;
    maxScrollPx_ = std::max(0, totalContentH - listViewportH);
}

void SearchWindow::ensureSelectionVisible() {
    if (selectedRow_ < 0 || selectedRow_ >= static_cast<int>(rows_.size())) return;
    int y = 0;
    for (int i = 0; i < selectedRow_; ++i) {
        y += rows_[i].isHeader ? headerH_ : rowH_;
    }
    int itemH = rows_[selectedRow_].isHeader ? headerH_ : rowH_;
    int listViewportH = winH_ - searchBarH_ - filterBarH_ - footerH_;

    if (y < scrollOffsetPx_) {
        scrollOffsetPx_ = std::max(0, y - headerH_);
    } else if (y + itemH > scrollOffsetPx_ + listViewportH) {
        scrollOffsetPx_ = std::min(maxScrollPx_, y + itemH - listViewportH);
    }
}

void SearchWindow::selectNext(int delta) {
    if (rows_.empty()) return;
    int idx = selectedRow_;
    int n = static_cast<int>(rows_.size());
    for (int step = 0; step < n; ++step) {
        idx = (idx + delta + n) % n;
        if (!rows_[idx].isHeader) {
            selectedRow_ = idx;
            ensureSelectionVisible();
            InvalidateRect(hwnd_, nullptr, FALSE);
            return;
        }
    }
}

void SearchWindow::cycleFilter(int delta) {
    int f = (static_cast<int>(filterMode_) + delta + 4) % 4;
    filterMode_ = static_cast<FilterMode>(f);
    onQueryChanged();
}

void SearchWindow::activateSelected(bool runAsAdmin, bool forceTerminal) {
    if (selectedRow_ < 0 || selectedRow_ >= static_cast<int>(rows_.size())) return;
    if (rows_[selectedRow_].isHeader) return;

    SearchMatch m = rows_[selectedRow_].match;
    engine_.recordLaunch(m);
    hidePopup();
    launchSearchMatch(m, runAsAdmin, forceTerminal);
}

int SearchWindow::hitTestFilterPill(int x, int y) const {
    POINT pt{x, y};
    for (int i = 0; i < 4; ++i) {
        if (PtInRect(&pillRects_[i], pt)) return i;
    }
    return -1;
}

int SearchWindow::hitTestRow(int x, int y) const {
    int listTop = searchBarH_ + filterBarH_;
    int listBottom = winH_ - footerH_;
    if (y < listTop || y >= listBottom || x < 0 || x >= winW_) return -1;

    int curY = listTop - scrollOffsetPx_;
    for (int i = 0; i < static_cast<int>(rows_.size()); ++i) {
        int h = rows_[i].isHeader ? headerH_ : rowH_;
        if (y >= curY && y < curY + h) {
            return rows_[i].isHeader ? -1 : i;
        }
        curY += h;
    }
    return -1;
}

void SearchWindow::showRowContextMenu(int screenX, int screenY) {
    if (selectedRow_ < 0 || selectedRow_ >= static_cast<int>(rows_.size()) || rows_[selectedRow_].isHeader) return;
    const SearchMatch& m = rows_[selectedRow_].match;

    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, kCtxCmdOpen,
                m.appKind == AppKind::ConsoleCli ? L"Open in Terminal\tEnter" : L"Open\tEnter");
    if (m.category == ItemCategory::App && m.appKind != AppKind::MsixStore) {
        AppendMenuW(menu, MF_STRING, kCtxCmdAdmin, L"Run as Administrator\tShift+Enter");
    }
    if (m.category == ItemCategory::Folder || m.appKind == AppKind::ConsoleCli) {
        AppendMenuW(menu, MF_STRING, kCtxCmdTerminal, L"Open in Terminal");
    }
    if (m.launchTarget.rfind(L"shell:", 0) != 0 && m.launchTarget.rfind(L"ms-settings:", 0) != 0) {
        AppendMenuW(menu, MF_STRING, kCtxCmdFolder, L"Open File Location\tCtrl+Enter");
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kCtxCmdCopy, L"Copy Path\tCtrl+C");

    inContextMenu_ = true;
    UINT cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, screenX, screenY, 0, hwnd_, nullptr);
    inContextMenu_ = false;
    DestroyMenu(menu);

    switch (cmd) {
        case kCtxCmdOpen: activateSelected(false, false); break;
        case kCtxCmdAdmin: activateSelected(true, false); break;
        case kCtxCmdTerminal: activateSelected(false, true); break;
        case kCtxCmdFolder:
            hidePopup();
            openContainingFolder(m);
            break;
        case kCtxCmdCopy:
            copyPathToClipboard(m);
            break;
        default: break;
    }
}

bool SearchWindow::isStartWithWindowsEnabled() const {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0, KEY_READ, &hKey) != ERROR_SUCCESS) {
        return false;
    }
    DWORD type = 0, size = 0;
    bool exists = (RegQueryValueExW(hKey, L"FastSearch", nullptr, &type, nullptr, &size) == ERROR_SUCCESS);
    RegCloseKey(hKey);
    return exists;
}

void SearchWindow::toggleStartWithWindows() {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0, KEY_SET_VALUE, &hKey) != ERROR_SUCCESS) {
        return;
    }
    if (isStartWithWindowsEnabled()) {
        RegDeleteValueW(hKey, L"FastSearch");
    } else {
        wchar_t exePath[MAX_PATH]{};
        if (GetModuleFileNameW(nullptr, exePath, MAX_PATH) > 0) {
            std::wstring val = L"\"" + std::wstring(exePath) + L"\" --background";
            RegSetValueExW(hKey, L"FastSearch", 0, REG_SZ,
                           reinterpret_cast<const BYTE*>(val.c_str()),
                           static_cast<DWORD>((val.size() + 1) * sizeof(wchar_t)));
        }
    }
    RegCloseKey(hKey);
}

void SearchWindow::triggerAsyncReindex() {
    std::thread([this]() {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        engine_.buildAppsAndSettings();
        engine_.buildFileIndex(true);
        notifyIndexReady();
        CoUninitialize();
    }).detach();
}

void SearchWindow::showTrayMenu() {
    HMENU menu = CreatePopupMenu();
    std::wstring openLabel = L"Open FastSearch\t" + activeHotkeyLabel_;
    AppendMenuW(menu, MF_STRING, kTrayCmdOpen, openLabel.c_str());

    HMENU hkMenu = CreatePopupMenu();
    for (int i = 0; i < static_cast<int>(std::size(kHotkeyPresets)); ++i) {
        UINT flags = MF_STRING | (hotkeyPreset_ == i ? MF_CHECKED : 0);
        AppendMenuW(hkMenu, flags, kTrayCmdHotkeyBase + i, kHotkeyPresets[i].label);
    }
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(hkMenu), L"Global Hotkey");

    HMENU posMenu = CreatePopupMenu();
    AppendMenuW(posMenu, MF_STRING | (anchorMode_ == AnchorMode::MatchStart ? MF_CHECKED : 0),
                kTrayCmdAnchorBase + 0, L"Above Taskbar (Match Start)");
    AppendMenuW(posMenu, MF_STRING | (anchorMode_ == AnchorMode::BottomLeft ? MF_CHECKED : 0),
                kTrayCmdAnchorBase + 1, L"Bottom-Left (Windows 7)");
    AppendMenuW(posMenu, MF_STRING | (anchorMode_ == AnchorMode::CenterScreen ? MF_CHECKED : 0),
                kTrayCmdAnchorBase + 2, L"Center Screen");
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(posMenu), L"Popup Position");

    AppendMenuW(menu, MF_STRING, kTrayCmdRebuild, L"Rebuild App & File Index");
    AppendMenuW(menu, MF_STRING | (isStartWithWindowsEnabled() ? MF_CHECKED : 0), kTrayCmdStartup,
                L"Start with Windows");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kTrayCmdExit, L"Exit FastSearch");

    POINT pt{};
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd_);
    inContextMenu_ = true;
    UINT cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd_, nullptr);
    inContextMenu_ = false;
    DestroyMenu(menu);

    if (cmd >= kTrayCmdHotkeyBase && cmd < kTrayCmdHotkeyBase + std::size(kHotkeyPresets)) {
        int idx = static_cast<int>(cmd - kTrayCmdHotkeyBase);
        if (tryRegisterHotkeyPreset(idx)) {
            saveConfig();
        } else {
            std::wstring msg = L"Could not register " + std::wstring(kHotkeyPresets[idx].label) +
                               L" — another app (such as PowerToys Run) is already using it.\n\n"
                               L"Keeping " + activeHotkeyLabel_ + L".";
            MessageBoxW(hwnd_, msg.c_str(), L"FastSearch Hotkey Conflict", MB_OK | MB_ICONINFORMATION);
        }
        return;
    }

    if (cmd >= kTrayCmdAnchorBase && cmd <= kTrayCmdAnchorBase + 2) {
        anchorMode_ = static_cast<AnchorMode>(cmd - kTrayCmdAnchorBase);
        saveConfig();
        if (visible_) positionWindow();
        return;
    }

    switch (cmd) {
        case kTrayCmdOpen: showPopup(); break;
        case kTrayCmdRebuild:
            triggerAsyncReindex();
            break;
        case kTrayCmdStartup:
            toggleStartWithWindows();
            break;
        case kTrayCmdExit:
            PostQuitMessage(0);
            break;
        default: break;
    }
}

void SearchWindow::onPaint(HDC hdc) {
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) return;

    // Double buffer for zero flicker
    HDC memDC = CreateCompatibleDC(hdc);
    HBITMAP memBmp = CreateCompatibleBitmap(hdc, w, h);
    HGDIOBJ oldBmp = SelectObject(memDC, memBmp);

    {
        Gdiplus::Graphics g(memDC);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        g.SetTextRenderingHint(Gdiplus::TextRenderingHintClearTypeGridFit);

        auto s = [this](float px) { return px * dpiScale_; };

        // Background surface
        Gdiplus::SolidBrush bgBrush(Gdiplus::Color(255, 18, 21, 28));
        g.FillRectangle(&bgBrush, 0, 0, w, h);

        // Search header bar
        Gdiplus::SolidBrush searchBg(Gdiplus::Color(255, 22, 26, 33));
        g.FillRectangle(&searchBg, 0, 0, w, searchBarH_);

        // Magnifying glass vector icon
        {
            Gdiplus::Pen glassPen(Gdiplus::Color(255, 110, 168, 254), s(2.0f));
            float gx = s(17.0f), gy = s(19.0f), gr = s(14.0f);
            g.DrawEllipse(&glassPen, gx, gy, gr, gr);
            g.DrawLine(&glassPen, gx + gr * 0.78f, gy + gr * 0.78f, gx + gr + s(4.5f), gy + gr + s(4.5f));
        }

        // Placeholder text when query is empty (drawn gently to the right of caret)
        if (currentQuery_.empty()) {
            Gdiplus::Font phFont(L"Segoe UI", 10.5f, Gdiplus::FontStyleRegular, Gdiplus::UnitPoint);
            Gdiplus::SolidBrush phBrush(Gdiplus::Color(140, 148, 163, 184));
            g.DrawString(L"Search apps, settings, files... (a: apps · s: settings · f: files)",
                         -1, &phFont, Gdiplus::PointF(s(54.0f), s(19.0f)), &phBrush);
        }

        // Subtle divider line under search bar
        Gdiplus::Pen divPen(Gdiplus::Color(255, 39, 46, 59), 1.0f);
        g.DrawLine(&divPen, 0, searchBarH_ - 1, w, searchBarH_ - 1);

        // Filter bar (All / Apps / Settings / Files)
        Gdiplus::SolidBrush filterBarBg(Gdiplus::Color(255, 20, 24, 31));
        g.FillRectangle(&filterBarBg, 0, searchBarH_, w, filterBarH_);

        static const wchar_t* const kPillLabels[4] = {L"All", L"Apps", L"Settings", L"Files"};
        Gdiplus::Font pillFont(L"Segoe UI", 9.0f, Gdiplus::FontStyleBold, Gdiplus::UnitPoint);
        float px = s(14.0f);
        float py = static_cast<float>(searchBarH_) + s(6.0f);
        float ph = s(24.0f);

        for (int i = 0; i < 4; ++i) {
            Gdiplus::RectF bounds{};
            g.MeasureString(kPillLabels[i], -1, &pillFont, Gdiplus::PointF(0, 0), &bounds);
            float pw = bounds.Width + s(20.0f);

            bool active = (static_cast<int>(filterMode_) == i);
            Gdiplus::GraphicsPath pillPath;
            addRoundedRectPath(pillPath, px, py, pw, ph, s(6.0f));
            if (active) {
                Gdiplus::SolidBrush activeBrush(Gdiplus::Color(255, 45, 114, 224));
                g.FillPath(&activeBrush, &pillPath);
            } else {
                Gdiplus::SolidBrush idleBrush(Gdiplus::Color(255, 31, 37, 48));
                g.FillPath(&idleBrush, &pillPath);
            }

            Gdiplus::SolidBrush txtBrush(active ? Gdiplus::Color(255, 255, 255, 255)
                                                 : Gdiplus::Color(255, 172, 182, 198));
            Gdiplus::StringFormat sf;
            sf.SetAlignment(Gdiplus::StringAlignmentCenter);
            sf.SetLineAlignment(Gdiplus::StringAlignmentCenter);
            Gdiplus::RectF tr(px, py, pw, ph);
            g.DrawString(kPillLabels[i], -1, &pillFont, tr, &sf, &txtBrush);

            pillRects_[i] = {static_cast<LONG>(px), static_cast<LONG>(py),
                             static_cast<LONG>(px + pw), static_cast<LONG>(py + ph)};
            px += pw + s(8.0f);
        }

        // Right side hint in filter bar (shows the ACTUAL registered hotkey!)
        {
            Gdiplus::Font hintFont(L"Segoe UI", 8.5f, Gdiplus::FontStyleRegular, Gdiplus::UnitPoint);
            Gdiplus::SolidBrush hintBrush(Gdiplus::Color(255, 110, 122, 142));
            Gdiplus::StringFormat sfRight;
            sfRight.SetAlignment(Gdiplus::StringAlignmentFar);
            sfRight.SetLineAlignment(Gdiplus::StringAlignmentCenter);
            Gdiplus::RectF hr(px, static_cast<float>(searchBarH_), static_cast<float>(w) - px - s(14.0f), static_cast<float>(filterBarH_));
            std::wstring hint = activeHotkeyLabel_ + L" · 100% Local · Tab Filter";
            g.DrawString(hint.c_str(), -1, &hintFont, hr, &sfRight, &hintBrush);
        }

        g.DrawLine(&divPen, 0, searchBarH_ + filterBarH_ - 1, w, searchBarH_ + filterBarH_ - 1);

        // Results viewport (clipped)
        int listTop = searchBarH_ + filterBarH_;
        int listH = h - listTop - footerH_;
        g.SetClip(Gdiplus::Rect(0, listTop, w, listH));

        Gdiplus::Font headerFont(L"Segoe UI", 8.0f, Gdiplus::FontStyleBold, Gdiplus::UnitPoint);
        Gdiplus::Font titleFont(L"Segoe UI Semibold", 10.5f, Gdiplus::FontStyleRegular, Gdiplus::UnitPoint);
        Gdiplus::Font subFont(L"Segoe UI", 8.5f, Gdiplus::FontStyleRegular, Gdiplus::UnitPoint);
        Gdiplus::Font badgeFont(L"Segoe UI", 8.0f, Gdiplus::FontStyleBold, Gdiplus::UnitPoint);

        Gdiplus::StringFormat sfEllipsis;
        sfEllipsis.SetTrimming(Gdiplus::StringTrimmingEllipsisCharacter);
        sfEllipsis.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);

        Gdiplus::StringFormat sfPathEllipsis;
        sfPathEllipsis.SetTrimming(Gdiplus::StringTrimmingEllipsisPath);
        sfPathEllipsis.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);

        if (rows_.empty()) {
            Gdiplus::SolidBrush emptyBrush(Gdiplus::Color(255, 130, 142, 162));
            Gdiplus::StringFormat sfCenter;
            sfCenter.SetAlignment(Gdiplus::StringAlignmentCenter);
            sfCenter.SetLineAlignment(Gdiplus::StringAlignmentCenter);
            Gdiplus::RectF er(0.0f, static_cast<float>(listTop), static_cast<float>(w), static_cast<float>(listH));
            g.DrawString(L"No local matches found.", -1, &titleFont, er, &sfCenter, &emptyBrush);
        } else {
            int curY = listTop - scrollOffsetPx_;
            for (int i = 0; i < static_cast<int>(rows_.size()); ++i) {
                const auto& row = rows_[i];
                int rh = row.isHeader ? headerH_ : rowH_;

                if (curY + rh < listTop) {
                    curY += rh;
                    continue;
                }
                if (curY > listTop + listH) break;

                if (row.isHeader) {
                    Gdiplus::SolidBrush hdrBrush(Gdiplus::Color(255, 118, 152, 212));
                    Gdiplus::RectF hr(s(16.0f), static_cast<float>(curY) + s(6.0f),
                                      static_cast<float>(w) - s(32.0f), static_cast<float>(rh) - s(4.0f));
                    g.DrawString(row.headerTitle.c_str(), -1, &headerFont, hr, &sfEllipsis, &hdrBrush);
                } else {
                    bool isSel = (i == selectedRow_);
                    bool isHov = (i == hoveredRow_);

                    if (isSel || isHov) {
                        Gdiplus::GraphicsPath rowPath;
                        addRoundedRectPath(rowPath, s(8.0f), static_cast<float>(curY) + s(2.0f),
                                           static_cast<float>(w) - s(16.0f), static_cast<float>(rh) - s(4.0f), s(7.0f));
                        Gdiplus::SolidBrush selBrush(isSel ? Gdiplus::Color(255, 39, 64, 108)
                                                           : Gdiplus::Color(255, 28, 33, 44));
                        g.FillPath(&selBrush, &rowPath);
                        if (isSel) {
                            Gdiplus::SolidBrush accentBar(Gdiplus::Color(255, 77, 154, 255));
                            g.FillRectangle(&accentBar, s(8.0f), static_cast<float>(curY) + s(10.0f),
                                            s(3.0f), static_cast<float>(rh) - s(20.0f));
                        }
                    }

                    // Icon (26x26 scaled)
                    int iconSz = static_cast<int>(s(26.0f));
                    float iconX = s(18.0f);
                    float iconY = static_cast<float>(curY) + (static_cast<float>(rh) - static_cast<float>(iconSz)) * 0.5f;
                    Gdiplus::Bitmap* bmp = iconCache_.getIcon(row.match, iconSz);
                    if (bmp) {
                        g.DrawImage(bmp, Gdiplus::RectF(iconX, iconY, static_cast<float>(iconSz), static_cast<float>(iconSz)));
                    } else {
                        // Crisp fallback vector badge (Settings gear / CLI prompt / File)
                        Gdiplus::GraphicsPath ip;
                        addRoundedRectPath(ip, iconX, iconY, static_cast<float>(iconSz), static_cast<float>(iconSz), s(6.0f));
                        Gdiplus::Color col = (row.match.category == ItemCategory::Setting)
                                                 ? Gdiplus::Color(255, 58, 72, 104)
                                                 : (row.match.appKind == AppKind::ConsoleCli
                                                        ? Gdiplus::Color(255, 92, 68, 32)
                                                        : Gdiplus::Color(255, 45, 55, 72));
                        Gdiplus::SolidBrush ib(col);
                        g.FillPath(&ib, &ip);

                        Gdiplus::SolidBrush glyphBrush(Gdiplus::Color(255, 224, 232, 245));
                        Gdiplus::StringFormat sfC;
                        sfC.SetAlignment(Gdiplus::StringAlignmentCenter);
                        sfC.SetLineAlignment(Gdiplus::StringAlignmentCenter);
                        const wchar_t* glyph = (row.match.category == ItemCategory::Setting) ? L"*"
                                               : (row.match.appKind == AppKind::ConsoleCli ? L">_" : L"#");
                        g.DrawString(glyph, -1, &badgeFont,
                                     Gdiplus::RectF(iconX, iconY, static_cast<float>(iconSz), static_cast<float>(iconSz)),
                                     &sfC, &glyphBrush);
                    }

                    // Right-aligned badge pill ("App", "CLI", "Setting", "Folder", ".pdf", etc.)
                    float badgeW = 0.0f;
                    if (!row.match.badge.empty()) {
                        Gdiplus::RectF bBounds{};
                        g.MeasureString(row.match.badge.c_str(), -1, &badgeFont, Gdiplus::PointF(0, 0), &bBounds);
                        badgeW = std::min(bBounds.Width + s(14.0f), s(76.0f));
                        float bh = s(20.0f);
                        float bx = static_cast<float>(w) - s(18.0f) - badgeW;
                        float by = static_cast<float>(curY) + (static_cast<float>(rh) - bh) * 0.5f;

                        Gdiplus::Color bBg(255, 36, 44, 58);
                        Gdiplus::Color bFg(255, 168, 184, 206);
                        if (row.match.appKind == AppKind::ConsoleCli) {
                            bBg = Gdiplus::Color(255, 86, 56, 20);
                            bFg = Gdiplus::Color(255, 253, 198, 102);
                        } else if (row.match.category == ItemCategory::App) {
                            bBg = Gdiplus::Color(255, 28, 58, 102);
                            bFg = Gdiplus::Color(255, 134, 194, 255);
                        } else if (row.match.category == ItemCategory::Setting) {
                            bBg = Gdiplus::Color(255, 50, 40, 88);
                            bFg = Gdiplus::Color(255, 196, 174, 255);
                        } else if (row.match.category == ItemCategory::Folder) {
                            bBg = Gdiplus::Color(255, 62, 54, 30);
                            bFg = Gdiplus::Color(255, 240, 210, 128);
                        }

                        Gdiplus::GraphicsPath bp;
                        addRoundedRectPath(bp, bx, by, badgeW, bh, s(5.0f));
                        Gdiplus::SolidBrush bBrush(bBg);
                        g.FillPath(&bBrush, &bp);

                        Gdiplus::SolidBrush bTxtBrush(bFg);
                        Gdiplus::StringFormat sfB;
                        sfB.SetAlignment(Gdiplus::StringAlignmentCenter);
                        sfB.SetLineAlignment(Gdiplus::StringAlignmentCenter);
                        g.DrawString(row.match.badge.c_str(), -1, &badgeFont,
                                     Gdiplus::RectF(bx, by, badgeW, bh), &sfB, &bTxtBrush);
                    }

                    // Title & Subtitle
                    float textX = iconX + static_cast<float>(iconSz) + s(12.0f);
                    float textW = static_cast<float>(w) - textX - badgeW - s(28.0f);

                    Gdiplus::SolidBrush titleBrush(Gdiplus::Color(255, 240, 244, 250));
                    Gdiplus::SolidBrush subBrush(isSel ? Gdiplus::Color(255, 178, 198, 224)
                                                       : Gdiplus::Color(255, 128, 140, 160));

                    Gdiplus::RectF titleRect(textX, static_cast<float>(curY) + s(6.0f), textW, s(21.0f));
                    Gdiplus::RectF subRect(textX, static_cast<float>(curY) + s(26.0f), textW, s(17.0f));

                    g.DrawString(row.match.displayName.c_str(), -1, &titleFont, titleRect, &sfEllipsis, &titleBrush);
                    if (!row.match.subtitle.empty()) {
                        g.DrawString(row.match.subtitle.c_str(), -1, &subFont, subRect, &sfPathEllipsis, &subBrush);
                    }
                }

                curY += rh;
            }
        }

        g.ResetClip();

        // Footer bar
        int footerTop = h - footerH_;
        Gdiplus::SolidBrush footBg(Gdiplus::Color(255, 14, 17, 23));
        g.FillRectangle(&footBg, 0, footerTop, w, footerH_);
        g.DrawLine(&divPen, 0, footerTop, w, footerTop);

        IndexStats st = engine_.stats();
        wchar_t leftStatus[256]{};
        if (st.fileIndexReady) {
            swprintf_s(leftStatus, L"%.1f ms · %s apps · %s files (%s)",
                       lastResponse_.elapsedMs,
                       formatNumberCommas(st.appCount).c_str(),
                       formatNumberCommas(st.fileCount + st.folderCount).c_str(),
                       st.usedMft ? L"NTFS MFT" : L"FastScan");
        } else {
            swprintf_s(leftStatus, L"%.1f ms · %s apps · Indexing files...",
                       lastResponse_.elapsedMs,
                       formatNumberCommas(st.appCount).c_str());
        }

        Gdiplus::Font footFont(L"Segoe UI", 8.2f, Gdiplus::FontStyleRegular, Gdiplus::UnitPoint);
        Gdiplus::SolidBrush footBrush(Gdiplus::Color(255, 128, 140, 160));
        Gdiplus::StringFormat sfFootL;
        sfFootL.SetLineAlignment(Gdiplus::StringAlignmentCenter);
        g.DrawString(leftStatus, -1, &footFont,
                     Gdiplus::RectF(s(14.0f), static_cast<float>(footerTop), static_cast<float>(w) * 0.58f, static_cast<float>(footerH_)),
                     &sfFootL, &footBrush);

        Gdiplus::StringFormat sfFootR;
        sfFootR.SetAlignment(Gdiplus::StringAlignmentFar);
        sfFootR.SetLineAlignment(Gdiplus::StringAlignmentCenter);
        g.DrawString(L"Enter Open · Ctrl+Enter Folder · Esc Hide", -1, &footFont,
                     Gdiplus::RectF(static_cast<float>(w) * 0.50f, static_cast<float>(footerTop),
                                    static_cast<float>(w) * 0.50f - s(14.0f), static_cast<float>(footerH_)),
                     &sfFootR, &footBrush);
    }

    BitBlt(hdc, 0, 0, w, h, memDC, 0, 0, SRCCOPY);
    SelectObject(memDC, oldBmp);
    DeleteObject(memBmp);
    DeleteDC(memDC);
}

LRESULT CALLBACK SearchWindow::editSubclassProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* self = reinterpret_cast<SearchWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!self) return DefWindowProcW(hwnd, msg, wp, lp);

    if (msg == WM_KEYDOWN) {
        bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;

        switch (wp) {
            case VK_DOWN:
                self->selectNext(+1);
                return 0;
            case VK_UP:
                self->selectNext(-1);
                return 0;
            case VK_TAB:
                self->cycleFilter(shift ? -1 : +1);
                return 0;
            case VK_RETURN:
                if (ctrl) {
                    if (self->selectedRow_ >= 0 && !self->rows_[self->selectedRow_].isHeader) {
                        auto m = self->rows_[self->selectedRow_].match;
                        self->hidePopup();
                        openContainingFolder(m);
                    }
                } else {
                    self->activateSelected(shift, false);
                }
                return 0;
            case VK_ESCAPE:
                if (!self->currentQuery_.empty()) {
                    SetWindowTextW(hwnd, L"");
                } else {
                    self->hidePopup();
                }
                return 0;
            case 'C':
                if (ctrl) {
                    DWORD s = 0, e = 0;
                    SendMessageW(hwnd, EM_GETSEL, reinterpret_cast<WPARAM>(&s), reinterpret_cast<LPARAM>(&e));
                    if (s == e && self->selectedRow_ >= 0 && !self->rows_[self->selectedRow_].isHeader) {
                        copyPathToClipboard(self->rows_[self->selectedRow_].match);
                        return 0;
                    }
                }
                break;
            default:
                break;
        }
    } else if (msg == WM_CHAR) {
        // Suppress beep on Enter / Escape / Tab inside single-line EDIT
        if (wp == VK_RETURN || wp == VK_ESCAPE || wp == VK_TAB) return 0;
    }

    return CallWindowProcW(self->origEditProc_, hwnd, msg, wp, lp);
}

LRESULT CALLBACK SearchWindow::wndProcThunk(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    SearchWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        self = reinterpret_cast<SearchWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<SearchWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }

    if (self) return self->handleMessage(msg, wp, lp);
    return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT SearchWindow::handleMessage(UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_HOTKEY:
            if (wp == kHotkeyId) {
                togglePopup();
            }
            return 0;

        case WM_FASTSEARCH_SHOW:
            showPopup();
            return 0;

        case WM_FASTSEARCH_TOGGLE:
            togglePopup();
            return 0;

        case WM_FASTSEARCH_INDEX_READY:
            onQueryChanged();
            return 0;

        case WM_FASTSEARCH_TRAY:
            if (lp == WM_LBUTTONUP || lp == WM_LBUTTONDBLCLK) {
                togglePopup();
            } else if (lp == WM_RBUTTONUP || lp == WM_CONTEXTMENU) {
                showTrayMenu();
            }
            return 0;

        case WM_ACTIVATE:
            if (LOWORD(wp) == WA_INACTIVE && !inContextMenu_ &&
                (GetTickCount64() - lastShowTick_ > 180)) {
                hidePopup();
            }
            return 0;

        case WM_COMMAND:
            if (LOWORD(wp) == 101 && HIWORD(wp) == EN_CHANGE) {
                onQueryChanged();
                return 0;
            }
            break;

        case WM_CTLCOLOREDIT: {
            HDC hdcEdit = reinterpret_cast<HDC>(wp);
            SetTextColor(hdcEdit, RGB(242, 245, 250));
            SetBkColor(hdcEdit, RGB(22, 26, 33));
            return reinterpret_cast<LRESULT>(hEditBrush_);
        }

        case WM_ERASEBKGND:
            return 1;

        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC hdc = BeginPaint(hwnd_, &ps);
            onPaint(hdc);
            EndPaint(hwnd_, &ps);
            return 0;
        }

        case WM_MOUSEWHEEL: {
            int delta = GET_WHEEL_DELTA_WPARAM(wp);
            scrollOffsetPx_ = std::clamp(scrollOffsetPx_ - (delta / WHEEL_DELTA) * rowH_, 0, maxScrollPx_);
            InvalidateRect(hwnd_, nullptr, FALSE);
            return 0;
        }

        case WM_MOUSEMOVE: {
            int x = GET_X_LPARAM(lp);
            int y = GET_Y_LPARAM(lp);
            int r = hitTestRow(x, y);
            if (r != hoveredRow_) {
                hoveredRow_ = r;
                InvalidateRect(hwnd_, nullptr, FALSE);
            }
            return 0;
        }

        case WM_LBUTTONDOWN: {
            int x = GET_X_LPARAM(lp);
            int y = GET_Y_LPARAM(lp);

            int pill = hitTestFilterPill(x, y);
            if (pill >= 0) {
                filterMode_ = static_cast<FilterMode>(pill);
                onQueryChanged();
                SetFocus(hEdit_);
                return 0;
            }

            int r = hitTestRow(x, y);
            if (r >= 0) {
                selectedRow_ = r;
                InvalidateRect(hwnd_, nullptr, FALSE);
                activateSelected(false, false);
                return 0;
            }
            SetFocus(hEdit_);
            return 0;
        }

        case WM_RBUTTONUP: {
            int x = GET_X_LPARAM(lp);
            int y = GET_Y_LPARAM(lp);
            int r = hitTestRow(x, y);
            if (r >= 0) {
                selectedRow_ = r;
                InvalidateRect(hwnd_, nullptr, FALSE);
                POINT pt{x, y};
                ClientToScreen(hwnd_, &pt);
                showRowContextMenu(pt.x, pt.y);
            }
            return 0;
        }

        case WM_DESTROY:
            removeTrayIcon();
            PostQuitMessage(0);
            return 0;

        default:
            break;
    }
    return DefWindowProcW(hwnd_, msg, wp, lp);
}

} // namespace fs_app
