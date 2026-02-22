cmake_minimum_required(VERSION 3.20)
project(VisualReaderAI LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_executable(VisualReaderAI WIN32
    src/main.cpp
)

target_compile_definitions(VisualReaderAI PRIVATE
    UNICODE
    _UNICODE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
)

target_link_libraries(VisualReaderAI PRIVATE
    Comctl32
    Gdiplus
    Msimg32
    Shlwapi
    Urlmon
    Winhttp
    Winmm
)
