#include "search_engine.h"
#include "ui_window.h"

#include <windows.h>
#include <objbase.h>
#include <objidl.h>
#include <shobjidl.h>
#include <gdiplus.h>

#include <atomic>
#include <string>
#include <thread>

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR lpCmdLine, int) {
    // Per-monitor V2 DPI awareness for crisp rendering on high-DPI displays
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    // Explicit AppUserModelID so Windows 11 taskbar pinning & grouping work cleanly
    SetCurrentProcessExplicitAppUserModelID(L"FastSearch.SearchLauncher");

    // Single-instance check: clicking a pinned taskbar icon toggles the running popup!
    HANDLE hMutex = CreateMutexW(nullptr, TRUE, L"Local\\FastSearch_SingleInstance_v1");
    if (hMutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND existing = FindWindowW(L"FastSearchPopupClass", L"FastSearch");
        if (existing) {
            DWORD existingPid = 0;
            GetWindowThreadProcessId(existing, &existingPid);
            if (existingPid != 0) {
                AllowSetForegroundWindow(existingPid);
            }
            PostMessageW(existing, fs_app::WM_FASTSEARCH_TOGGLE, 0, 0);
        }
        CloseHandle(hMutex);
        return 0;
    }

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);

    Gdiplus::GdiplusStartupInput gdiInput{};
    ULONG_PTR gdiToken = 0;
    Gdiplus::GdiplusStartup(&gdiToken, &gdiInput, nullptr);

    {
        fs_app::SearchEngine engine;

        // Instant cold start: load persisted binary file index (~30-60ms) before creating UI!
        engine.loadCachedFileIndex();

        fs_app::SearchWindow window(engine);
        if (!window.create(hInstance)) {
            Gdiplus::GdiplusShutdown(gdiToken);
            CoUninitialize();
            if (hMutex) CloseHandle(hMutex);
            return 1;
        }

        bool startBackground = (lpCmdLine && wcsstr(lpCmdLine, L"--background") != nullptr);
        if (!startBackground) {
            window.showPopup();
        }

        std::atomic<bool> shuttingDown{false};

        // Background thread 1: scan Apps & Settings, notify UI, then watch for new app installs
        std::thread appInitThread([&engine, &window, &shuttingDown]() {
            CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            engine.buildAppsAndSettings();
            if (!shuttingDown.load(std::memory_order_acquire)) {
                window.notifyIndexReady();
                engine.startAppInstallWatcher([&window, &shuttingDown]() {
                    if (!shuttingDown.load(std::memory_order_acquire)) {
                        window.notifyIndexReady();
                    }
                });
            }
            CoUninitialize();
        });

        // Background thread 2: reconcile file index on disk, save updated snapshot, and start live watcher
        std::thread fileInitThread([&engine, &window, &shuttingDown]() {
            CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            engine.buildFileIndex(true);
            if (!shuttingDown.load(std::memory_order_acquire)) {
                window.notifyIndexReady();
            }
            CoUninitialize();
        });

        MSG msg{};
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }

        shuttingDown.store(true, std::memory_order_release);
        engine.stopAppInstallWatcher();
        if (appInitThread.joinable()) appInitThread.join();
        if (fileInitThread.joinable()) fileInitThread.join();

        // Persist latest live-updated file index snapshot on clean shutdown
        engine.saveFileIndexCache();
    }

    Gdiplus::GdiplusShutdown(gdiToken);
    CoUninitialize();
    if (hMutex) CloseHandle(hMutex);
    return 0;
}
