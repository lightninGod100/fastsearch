#pragma once

#include <string_view>

namespace fs_app {

enum class PeSubsystem {
    Unknown,
    Gui,      // IMAGE_SUBSYSTEM_WINDOWS_GUI (2) — true desktop window app
    Console,  // IMAGE_SUBSYSTEM_WINDOWS_CUI (3) — command-line executable
    Other
};

// Reads the Windows PE header directly (DOS -> NT -> OptionalHeader.Subsystem)
// in a few microseconds without loading or executing the binary.
PeSubsystem inspectPeSubsystem(std::wstring_view exePath);

} // namespace fs_app
