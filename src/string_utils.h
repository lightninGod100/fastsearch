#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace fs_app {

std::wstring toLowerAsciiFast(std::wstring_view s);
std::wstring utf8ToWide(std::string_view s);
std::string wideToUtf8(std::wstring_view s);
std::wstring trimWide(std::wstring_view s);
std::wstring fileNameFromPath(std::wstring_view path);
std::wstring fileStemFromPath(std::wstring_view path);
std::wstring fileExtLowerFromPath(std::wstring_view path);
std::wstring parentDirFromPath(std::wstring_view path);
std::vector<std::wstring> splitTokens(std::wstring_view lowerStr);
std::wstring extractAcronym(std::wstring_view lowerStr);
bool endsWithInsensitive(std::wstring_view s, std::wstring_view suffix);

} // namespace fs_app
