#pragma once

#include "icon_cache.h"
#include "search_engine.h"
#include "types.h"

#include <windows.h>
#include <shellapi.h>

#include <string>
#include <vector>

namespace fs_app {

static constexpr UINT WM_FASTSEARCH_SHOW = WM_APP + 10;
static constexpr UINT WM_FASTSEARCH_TRAY = WM_APP + 11;
static constexpr UINT WM_FASTSEARCH_INDEX_READY = WM_APP + 12;
static constexpr UINT WM_FASTSEARCH_TOGGLE = WM_APP + 13;
static constexpr UINT IDI_FASTSEARCH_APPICON = 101;

enum class AnchorMode : int {
    MatchStart = 0,   // Bottom-left if taskbar is left-aligned, bottom-center if taskbar is centered
    BottomLeft = 1,   // Always Windows 7 bottom-left above taskbar
    CenterScreen = 2  // Spotlight centered upper-third
};

class SearchWindow {
public:
    explicit SearchWindow(SearchEngine& engine);
    ~SearchWindow();

    bool create(HINSTANCE hInstance);
    void showPopup();
    void hidePopup();
    void togglePopup();

    HWND hwnd() const { return hwnd_; }
    void notifyIndexReady();

private:
    struct DisplayRow {
        bool isHeader = false;
        std::wstring headerTitle;
        SearchMatch match;
    };

    static LRESULT CALLBACK wndProcThunk(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    static LRESULT CALLBACK editSubclassProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

    LRESULT handleMessage(UINT msg, WPARAM wp, LPARAM lp);
    void onPaint(HDC hdc);
    void onQueryChanged();
    void rebuildDisplayRows();
    void positionWindow();
    void ensureSelectionVisible();
    void selectNext(int delta);
    void activateSelected(bool runAsAdmin, bool forceTerminal);
    void showRowContextMenu(int screenX, int screenY);
    void showTrayMenu();
    void setupTrayIcon();
    void removeTrayIcon();
    void cycleFilter(int delta);
    int hitTestRow(int x, int y) const;
    int hitTestFilterPill(int x, int y) const;
    void triggerAsyncReindex();
    bool tryRegisterHotkeyPreset(int presetIdx);
    void loadConfig();
    void saveConfig() const;
    bool isStartWithWindowsEnabled() const;
    void toggleStartWithWindows();

    SearchEngine& engine_;
    IconCache iconCache_;
    HINSTANCE hInstance_ = nullptr;
    HWND hwnd_ = nullptr;
    HWND hEdit_ = nullptr;
    WNDPROC origEditProc_ = nullptr;
    HFONT hEditFont_ = nullptr;
    HBRUSH hEditBrush_ = nullptr;

    HICON hAppIcon_ = nullptr;
    HICON hTrayIcon_ = nullptr;
    NOTIFYICONDATAW nid_{};
    bool trayAdded_ = false;
    bool visible_ = false;
    bool inContextMenu_ = false;
    AnchorMode anchorMode_ = AnchorMode::MatchStart;
    ULONGLONG lastShowTick_ = 0;
    ULONGLONG lastHideTick_ = 0;
    int hotkeyPreset_ = 0;         // 0=Alt+Q, 1=Alt+`, 2=Win+`, 3=Alt+Space, 4=Ctrl+Space, 5=Ctrl+Alt+Space
    std::wstring activeHotkeyLabel_ = L"Alt+Q";

    FilterMode filterMode_ = FilterMode::All;
    std::wstring currentQuery_;
    SearchResponse lastResponse_;
    std::vector<DisplayRow> rows_;
    int selectedRow_ = -1;
    int hoveredRow_ = -1;
    int scrollOffsetPx_ = 0;
    int maxScrollPx_ = 0;

    // Layout metrics (in physical pixels, scaled by DPI)
    float dpiScale_ = 1.0f;
    int winW_ = 680;
    int winH_ = 560;
    int searchBarH_ = 58;
    int filterBarH_ = 36;
    int footerH_ = 32;
    int rowH_ = 48;
    int headerH_ = 26;

    RECT pillRects_[4]{};
};

} // namespace fs_app
