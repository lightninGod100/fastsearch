#include "icon_cache.h"
#include "string_utils.h"

#include <shlobj.h>
#include <shellapi.h>
#include <commoncontrols.h>

namespace fs_app {

void IconCache::clear() {
    cache_.clear();
}

std::unique_ptr<Gdiplus::Bitmap> IconCache::bitmapFromHBitmap32(HBITMAP hbm) {
    if (!hbm) return nullptr;

    BITMAP bm{};
    if (!GetObjectW(hbm, sizeof(bm), &bm) || bm.bmWidth <= 0 || bm.bmHeight <= 0) {
        return nullptr;
    }

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = bm.bmWidth;
    bmi.bmiHeader.biHeight = -bm.bmHeight; // top-down DIB
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    auto out = std::make_unique<Gdiplus::Bitmap>(bm.bmWidth, bm.bmHeight, PixelFormat32bppARGB);
    Gdiplus::BitmapData bd{};
    Gdiplus::Rect rect(0, 0, bm.bmWidth, bm.bmHeight);
    if (out->LockBits(&rect, Gdiplus::ImageLockModeWrite, PixelFormat32bppARGB, &bd) != Gdiplus::Ok) {
        return nullptr;
    }

    HDC hdc = GetDC(nullptr);
    GetDIBits(hdc, hbm, 0, static_cast<UINT>(bm.bmHeight), bd.Scan0, &bmi, DIB_RGB_COLORS);
    ReleaseDC(nullptr, hdc);

    // Check if alpha channel is completely zero (legacy opaque bitmap)
    auto* px = static_cast<uint32_t*>(bd.Scan0);
    bool hasAlpha = false;
    int total = bm.bmWidth * bm.bmHeight;
    for (int i = 0; i < total; ++i) {
        if ((px[i] & 0xFF000000u) != 0) {
            hasAlpha = true;
            break;
        }
    }
    if (!hasAlpha) {
        for (int i = 0; i < total; ++i) {
            px[i] |= 0xFF000000u;
        }
    }

    out->UnlockBits(&bd);
    return out;
}

std::unique_ptr<Gdiplus::Bitmap> IconCache::bitmapFromHIcon(HICON hIcon) {
    if (!hIcon) return nullptr;
    ICONINFO ii{};
    if (!GetIconInfo(hIcon, &ii)) return nullptr;

    std::unique_ptr<Gdiplus::Bitmap> bmp;
    if (ii.hbmColor) {
        bmp = bitmapFromHBitmap32(ii.hbmColor);
    }
    if (!bmp) {
        bmp.reset(Gdiplus::Bitmap::FromHICON(hIcon));
    }

    if (ii.hbmColor) DeleteObject(ii.hbmColor);
    if (ii.hbmMask) DeleteObject(ii.hbmMask);
    return bmp;
}

std::unique_ptr<Gdiplus::Bitmap> IconCache::loadAumidIcon(const std::wstring& aumid, int sizePx) {
    std::wstring parsePath = L"shell:AppsFolder\\" + aumid;
    IShellItemImageFactory* factory = nullptr;
    HRESULT hr = SHCreateItemFromParsingName(parsePath.c_str(), nullptr, IID_PPV_ARGS(&factory));
    if (FAILED(hr) || !factory) return nullptr;

    HBITMAP hbm = nullptr;
    SIZE sz{sizePx, sizePx};
    hr = factory->GetImage(sz, SIIGBF_ICONONLY | SIIGBF_BIGGERSIZEOK, &hbm);
    if (FAILED(hr) || !hbm) {
        hr = factory->GetImage(sz, SIIGBF_BIGGERSIZEOK, &hbm);
    }
    factory->Release();

    if (FAILED(hr) || !hbm) return nullptr;
    auto bmp = bitmapFromHBitmap32(hbm);
    DeleteObject(hbm);
    return bmp;
}

std::unique_ptr<Gdiplus::Bitmap> IconCache::loadShellIcon(const std::wstring& path, bool byExtension, bool isFolder) {
    SHFILEINFOW sfi{};
    UINT flags = SHGFI_ICON | SHGFI_LARGEICON;
    DWORD attrs = 0;
    if (byExtension) {
        flags |= SHGFI_USEFILEATTRIBUTES;
        attrs = isFolder ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
    }

    if (!SHGetFileInfoW(path.c_str(), attrs, &sfi, sizeof(sfi), flags) || !sfi.hIcon) {
        return nullptr;
    }

    auto bmp = bitmapFromHIcon(sfi.hIcon);
    DestroyIcon(sfi.hIcon);
    return bmp;
}

Gdiplus::Bitmap* IconCache::getIcon(const SearchMatch& match, int sizePx) {
    std::wstring cacheKey;
    bool isExtOnly = false;

    if (match.isAumidIcon) {
        cacheKey = L"aumid:" + toLowerAsciiFast(match.iconPath);
    } else if (match.category == ItemCategory::Folder) {
        cacheKey = L"folder:generic";
    } else if (match.category == ItemCategory::Setting) {
        if (endsWithInsensitive(match.launchTarget, L".exe") ||
            endsWithInsensitive(match.launchTarget, L".cpl") ||
            endsWithInsensitive(match.launchTarget, L".msc")) {
            cacheKey = L"setting:" + toLowerAsciiFast(match.launchTarget);
        } else {
            return nullptr; // UI draws crisp vector gear badge for ms-settings:
        }
    } else if (match.category == ItemCategory::File) {
        std::wstring ext = fileExtLowerFromPath(match.iconPath);
        if (ext == L".exe" || ext == L".lnk" || ext == L".ico") {
            cacheKey = L"path:" + toLowerAsciiFast(match.iconPath);
        } else {
            cacheKey = L"ext:" + (ext.empty() ? L"_file" : ext);
            isExtOnly = true;
        }
    } else {
        cacheKey = L"path:" + toLowerAsciiFast(match.iconPath);
    }

    auto it = cache_.find(cacheKey);
    if (it != cache_.end()) {
        return it->second.get();
    }

    std::unique_ptr<Gdiplus::Bitmap> bmp;
    if (match.isAumidIcon) {
        bmp = loadAumidIcon(match.iconPath, sizePx);
    } else if (match.category == ItemCategory::Folder) {
        bmp = loadShellIcon(L"folder", true, true);
    } else if (match.category == ItemCategory::Setting) {
        wchar_t sysDir[MAX_PATH]{};
        GetSystemDirectoryW(sysDir, MAX_PATH);
        std::wstring full = std::wstring(sysDir) + L"\\" + match.launchTarget;
        bmp = loadShellIcon(full, false, false);
    } else if (isExtOnly) {
        std::wstring ext = fileExtLowerFromPath(match.iconPath);
        bmp = loadShellIcon(ext.empty() ? L"file" : (L"a" + ext), true, false);
    } else {
        bmp = loadShellIcon(match.iconPath, false, false);
    }

    Gdiplus::Bitmap* raw = bmp.get();
    cache_.emplace(std::move(cacheKey), std::move(bmp));
    return raw;
}

} // namespace fs_app
