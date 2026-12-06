cmake_minimum_required(VERSION 3.20)
project(DeskGrid VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_compile_definitions(
    UNICODE
    _UNICODE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
    _WIN32_WINNT=0x0A00
    NTDDI_VERSION=0x0A00000C
)

if (MSVC)
    add_compile_options(/W4 /utf-8 /permissive- /EHsc)
    add_compile_options(
        $<$<CONFIG:Release>:/O2>
        $<$<CONFIG:Release>:/GL>
        $<$<CONFIG:Release>:/Gy>
        $<$<CONFIG:Release>:/Gw>
    )
    add_link_options(
        $<$<CONFIG:Release>:/LTCG>
        $<$<CONFIG:Release>:/OPT:REF>
        $<$<CONFIG:Release>:/OPT:ICF>
    )
endif()

add_executable(DeskGrid WIN32
    src/main.cpp
    src/shell/DesktopHost.cpp
    src/shell/ShellItemModel.cpp
    src/shell/IconCache.cpp
    src/shell/DragDrop.cpp
    src/shell/RunningAppsTracker.cpp
    src/ui/D2DResources.cpp
    src/ui/GridWindow.cpp
    src/ui/DockWindow.cpp
    src/ui/AppManager.cpp
)

target_include_directories(DeskGrid PRIVATE src)

target_link_libraries(DeskGrid PRIVATE
    user32
    gdi32
    shell32
    ole32
    oleaut32
    uuid
    shlwapi
    comctl32
    dwmapi
    d3d11
    dxgi
    d2d1
    dwrite
    dcomp
    windowscodecs
    uxtheme
    propsys
)

# Deterministic unit tests for the sliding animation physics math engine
add_executable(test_physics
    tests/test_physics.cpp
)
target_include_directories(test_physics PRIVATE src)

# Real Windows Shell folder & file format preservation integration test
add_executable(test_storage
    tests/test_storage.cpp
    src/shell/ShellItemModel.cpp
)
target_include_directories(test_storage PRIVATE src)
target_link_libraries(test_storage PRIVATE
    user32
    shell32
    ole32
    oleaut32
    uuid
    shlwapi
)
