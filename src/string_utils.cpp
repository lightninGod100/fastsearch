#include "string_utils.h"

#include <windows.h>
#include <algorithm>
#include <cwctype>

namespace fs_app {

std::wstring toLowerAsciiFast(std::wstring_view s) {
    std::wstring out;
    out.resize(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        wchar_t c = s[i];
        if (c >= L'A' && c <= L'Z') {
            out[i] = static_cast<wchar_t>(c + (L'a' - L'A'));
        } else if (c < 128) {
            out[i] = c;
        } else {
            out[i] = static_cast<wchar_t>(std::towlower(c));
        }
    }
    return out;
}

std::wstring utf8ToWide(std::string_view s) {
    if (s.empty()) return {};
    int needed = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), needed);
    return out;
}

std::string wideToUtf8(std::wstring_view s) {
    if (s.empty()) return {};
    int needed = WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

std::wstring trimWide(std::wstring_view s) {
    size_t start = 0;
    while (start < s.size() && std::iswspace(s[start])) ++start;
    size_t end = s.size();
    while (end > start && std::iswspace(s[end - 1])) --end;
    return std::wstring(s.substr(start, end - start));
}

std::wstring fileNameFromPath(std::wstring_view path) {
    while (!path.empty() && (path.back() == L'\\' || path.back() == L'/')) {
        path.remove_suffix(1);
    }
    size_t pos = path.find_last_of(L"\\/");
    if (pos == std::wstring_view::npos) return std::wstring(path);
    return std::wstring(path.substr(pos + 1));
}

std::wstring fileStemFromPath(std::wstring_view path) {
    std::wstring name = fileNameFromPath(path);
    size_t dot = name.find_last_of(L'.');
    if (dot == std::wstring::npos || dot == 0) return name;
    return name.substr(0, dot);
}

std::wstring fileExtLowerFromPath(std::wstring_view path) {
    std::wstring name = fileNameFromPath(path);
    size_t dot = name.find_last_of(L'.');
    if (dot == std::wstring::npos || dot == 0) return {};
    return toLowerAsciiFast(std::wstring_view(name).substr(dot));
}

std::wstring parentDirFromPath(std::wstring_view path) {
    while (!path.empty() && (path.back() == L'\\' || path.back() == L'/')) {
        path.remove_suffix(1);
    }
    size_t pos = path.find_last_of(L"\\/");
    if (pos == std::wstring_view::npos) return {};
    if (pos == 2 && path[1] == L':') return std::wstring(path.substr(0, 3));
    return std::wstring(path.substr(0, pos));
}

static bool isTokenSep(wchar_t c) {
    return c == L' ' || c == L'\t' || c == L'.' || c == L'_' || c == L'-' ||
           c == L'\\' || c == L'/' || c == L'(' || c == L')' || c == L':' || c == L',';
}

std::vector<std::wstring> splitTokens(std::wstring_view lowerStr) {
    std::vector<std::wstring> tokens;
    size_t i = 0;
    while (i < lowerStr.size()) {
        while (i < lowerStr.size() && isTokenSep(lowerStr[i])) ++i;
        size_t start = i;
        while (i < lowerStr.size() && !isTokenSep(lowerStr[i])) ++i;
        if (i > start) {
            tokens.emplace_back(lowerStr.substr(start, i - start));
        }
    }
    return tokens;
}

std::wstring extractAcronym(std::wstring_view lowerStr) {
    std::wstring acr;
    bool atBoundary = true;
    for (wchar_t c : lowerStr) {
        if (isTokenSep(c)) {
            atBoundary = true;
        } else if (atBoundary) {
            acr.push_back(c);
            atBoundary = false;
        }
    }
    return acr;
}

bool endsWithInsensitive(std::wstring_view s, std::wstring_view suffix) {
    if (s.size() < suffix.size()) return false;
    size_t offset = s.size() - suffix.size();
    for (size_t i = 0; i < suffix.size(); ++i) {
        wchar_t a = s[offset + i];
        wchar_t b = suffix[i];
        if (a >= L'A' && a <= L'Z') a = static_cast<wchar_t>(a + 32);
        if (b >= L'A' && b <= L'Z') b = static_cast<wchar_t>(b + 32);
        if (a != b) return false;
    }
    return true;
}

} // namespace fs_app
