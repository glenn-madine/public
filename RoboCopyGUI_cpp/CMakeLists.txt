cmake_minimum_required(VERSION 3.16)
project(RoboCopyGUI LANGUAGES CXX RC)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

add_executable(RoboCopyGUI WIN32 RoboCopyGUI.cpp RoboCopyGUI.rc)
target_compile_definitions(RoboCopyGUI PRIVATE UNICODE _UNICODE)
if(MSVC)
    target_compile_options(RoboCopyGUI PRIVATE /W4)
    # The manifest is embedded from RoboCopyGUI.rc; stop the linker adding its own.
    target_link_options(RoboCopyGUI PRIVATE /MANIFEST:NO)
endif()
target_link_libraries(RoboCopyGUI PRIVATE comctl32 comdlg32 shell32 ole32 uuid uxtheme dwmapi advapi32 version ws2_32 mpr)
