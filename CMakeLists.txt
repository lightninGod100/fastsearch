cmake_minimum_required(VERSION 3.20)
project(FastSearch LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_executable(FastSearch WIN32
    assets/fastsearch.rc
    src/main.cpp
    src/string_utils.cpp
    src/pe_inspector.cpp
    src/settings_catalog.cpp
    src/app_indexer.cpp
    src/file_indexer.cpp
    src/frecency.cpp
    src/search_engine.cpp
    src/launcher.cpp
    src/icon_cache.cpp
    src/ui_window.cpp
)

target_compile_definitions(FastSearch PRIVATE
    UNICODE
    _UNICODE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
    _WIN32_WINNT=0x0A00
)

if(MINGW)
    target_compile_options(FastSearch PRIVATE -O2 -Wall -Wextra -Wno-unused-parameter)
    target_link_options(FastSearch PRIVATE -municode -s -static-libgcc -static-libstdc++)
elseif(MSVC)
    target_compile_options(FastSearch PRIVATE /O2 /W4 /utf-8)
endif()

target_link_libraries(FastSearch PRIVATE
    user32
    gdi32
    gdiplus
    dwmapi
    shell32
    shlwapi
    ole32
    oleaut32
    uuid
    propsys
    advapi32
    comctl32
    uxtheme
    psapi
)

# Console test harness sharing the exact same engine for CLI verification & benchmarks
add_executable(FastSearchCLI
    src/cli_main.cpp
    src/string_utils.cpp
    src/pe_inspector.cpp
    src/settings_catalog.cpp
    src/app_indexer.cpp
    src/file_indexer.cpp
    src/frecency.cpp
    src/search_engine.cpp
    src/launcher.cpp
)

target_compile_definitions(FastSearchCLI PRIVATE
    UNICODE
    _UNICODE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
    _WIN32_WINNT=0x0A00
)

if(MINGW)
    target_compile_options(FastSearchCLI PRIVATE -O2 -Wall -Wextra -Wno-unused-parameter)
    target_link_options(FastSearchCLI PRIVATE -municode -static-libgcc -static-libstdc++)
elseif(MSVC)
    target_compile_options(FastSearchCLI PRIVATE /O2 /W4 /utf-8)
endif()

target_link_libraries(FastSearchCLI PRIVATE
    user32
    shell32
    shlwapi
    ole32
    oleaut32
    uuid
    propsys
    advapi32
)
