#include "pe_inspector.h"

#include <windows.h>
#include <cstdint>
#include <cstring>
#include <string>

namespace fs_app {

PeSubsystem inspectPeSubsystem(std::wstring_view exePath) {
    if (exePath.empty()) return PeSubsystem::Unknown;

    std::wstring pathStr(exePath);
    HANDLE hFile = CreateFileW(
        pathStr.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);

    if (hFile == INVALID_HANDLE_VALUE) {
        return PeSubsystem::Unknown;
    }

    IMAGE_DOS_HEADER dos{};
    DWORD bytesRead = 0;
    if (!ReadFile(hFile, &dos, sizeof(dos), &bytesRead, nullptr) ||
        bytesRead < sizeof(dos) ||
        dos.e_magic != IMAGE_DOS_SIGNATURE ||
        dos.e_lfanew < 0) {
        CloseHandle(hFile);
        return PeSubsystem::Unknown;
    }

    LARGE_INTEGER offset{};
    offset.QuadPart = dos.e_lfanew;
    if (!SetFilePointerEx(hFile, offset, nullptr, FILE_BEGIN)) {
        CloseHandle(hFile);
        return PeSubsystem::Unknown;
    }

    DWORD peSig = 0;
    if (!ReadFile(hFile, &peSig, sizeof(peSig), &bytesRead, nullptr) ||
        bytesRead < sizeof(peSig) ||
        peSig != IMAGE_NT_SIGNATURE) {
        CloseHandle(hFile);
        return PeSubsystem::Unknown;
    }

    IMAGE_FILE_HEADER fileHeader{};
    if (!ReadFile(hFile, &fileHeader, sizeof(fileHeader), &bytesRead, nullptr) ||
        bytesRead < sizeof(fileHeader)) {
        CloseHandle(hFile);
        return PeSubsystem::Unknown;
    }

    WORD magic = 0;
    if (!ReadFile(hFile, &magic, sizeof(magic), &bytesRead, nullptr) ||
        bytesRead < sizeof(magic)) {
        CloseHandle(hFile);
        return PeSubsystem::Unknown;
    }

    // Rewind 2 bytes so we can read the full optional header cleanly.
    LARGE_INTEGER optStart{};
    optStart.QuadPart = static_cast<LONGLONG>(dos.e_lfanew) + sizeof(DWORD) + sizeof(IMAGE_FILE_HEADER);
    if (!SetFilePointerEx(hFile, optStart, nullptr, FILE_BEGIN)) {
        CloseHandle(hFile);
        return PeSubsystem::Unknown;
    }

    WORD subsystem = 0;
    if (magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
        IMAGE_OPTIONAL_HEADER64 opt64{};
        if (ReadFile(hFile, &opt64, sizeof(opt64), &bytesRead, nullptr) &&
            bytesRead >= offsetof(IMAGE_OPTIONAL_HEADER64, Subsystem) + sizeof(WORD)) {
            subsystem = opt64.Subsystem;
        }
    } else if (magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC) {
        IMAGE_OPTIONAL_HEADER32 opt32{};
        if (ReadFile(hFile, &opt32, sizeof(opt32), &bytesRead, nullptr) &&
            bytesRead >= offsetof(IMAGE_OPTIONAL_HEADER32, Subsystem) + sizeof(WORD)) {
            subsystem = opt32.Subsystem;
        }
    }

    CloseHandle(hFile);

    if (subsystem == IMAGE_SUBSYSTEM_WINDOWS_GUI) return PeSubsystem::Gui;
    if (subsystem == IMAGE_SUBSYSTEM_WINDOWS_CUI) return PeSubsystem::Console;
    if (subsystem != 0) return PeSubsystem::Other;
    return PeSubsystem::Unknown;
}

} // namespace fs_app
