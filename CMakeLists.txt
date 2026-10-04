cmake_minimum_required(VERSION 3.21)
project(scrcpy_pro VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC OFF)

option(SP_BUILD_TESTS "Build tests" ON)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_SOURCE_DIR}/cmake")
find_package(Qt6 REQUIRED COMPONENTS Core Gui Network Concurrent Widgets OpenGLWidgets Test)
find_package(FFmpeg REQUIRED)   # cmake/FindFFmpeg.cmake -> FFmpeg::FFmpeg, FFMPEG_BIN_DIR

if(MSVC)
    add_compile_options(/W4 /permissive- /utf-8)
else()
    add_compile_options(-Wall -Wextra)
endif()

add_subdirectory(core)
add_subdirectory(ui)
add_subdirectory(app)

if(SP_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
