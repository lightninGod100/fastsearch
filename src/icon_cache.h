#pragma once

#include "types.h"
#include <windows.h>
#include <objidl.h>
#include <gdiplus.h>

#include <memory>
#include <string>
#include <unordered_map>

namespace fs_app {

// Extracts and caches real Windows app, MSIX, folder, and file icons as GDI+ Bitmaps.
class IconCache {
public:
    IconCache() = default;
    ~IconCache() = default;

    // Returns a cached Gdiplus::Bitmap* (owned by IconCache), or nullptr if unavailable.
    Gdiplus::Bitmap* getIcon(const SearchMatch& match, int sizePx = 28);
    void clear();

private:
    std::unique_ptr<Gdiplus::Bitmap> loadAumidIcon(const std::wstring& aumid, int sizePx);
    std::unique_ptr<Gdiplus::Bitmap> loadShellIcon(const std::wstring& path, bool byExtension, bool isFolder);
    std::unique_ptr<Gdiplus::Bitmap> bitmapFromHIcon(HICON hIcon);
    std::unique_ptr<Gdiplus::Bitmap> bitmapFromHBitmap32(HBITMAP hbm);

    std::unordered_map<std::wstring, std::unique_ptr<Gdiplus::Bitmap>> cache_;
};

} // namespace fs_app
