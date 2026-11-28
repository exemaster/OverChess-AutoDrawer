cmake_minimum_required(VERSION 3.21)
project(OverchessAutoDraw LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# статическая линковка CRT — exe запускается без установки VC++ Redistributable
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

include(FetchContent)
FetchContent_Declare(imgui
    GIT_REPOSITORY https://github.com/ocornut/imgui.git
    GIT_TAG        v1.91.9
    GIT_SHALLOW    TRUE)
FetchContent_Declare(stb
    GIT_REPOSITORY https://github.com/nothings/stb.git
    GIT_TAG        master
    GIT_SHALLOW    TRUE)
FetchContent_MakeAvailable(imgui stb)

add_executable(OverchessAutoDraw WIN32
    src/main.cpp
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_win32.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_dx11.cpp)

target_include_directories(OverchessAutoDraw PRIVATE
    ${imgui_SOURCE_DIR}
    ${imgui_SOURCE_DIR}/backends
    ${stb_SOURCE_DIR})

target_compile_definitions(OverchessAutoDraw PRIVATE
    UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)

if(MSVC)
    target_compile_options(OverchessAutoDraw PRIVATE /utf-8 /O2 /fp:fast /W3 /MP)
endif()

target_link_libraries(OverchessAutoDraw PRIVATE
    d3d11 dxgi d3dcompiler user32 gdi32 comdlg32 shell32 winmm dwmapi)

set_property(TARGET OverchessAutoDraw PROPERTY INTERPROCEDURAL_OPTIMIZATION ON)
