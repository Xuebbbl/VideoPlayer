cmake_minimum_required(VERSION 3.16)
project(QtFFmpegSdlPlayer LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# 自动处理 moc / ui / rcc
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)

# ==== Qt5 / Qt6 兼容 ====
find_package(Qt6 COMPONENTS Widgets QUIET)
if (NOT Qt6_FOUND)
    find_package(Qt5 COMPONENTS Widgets REQUIRED)
    set(QT_LIB Qt5::Widgets)
else ()
    find_package(Qt6 COMPONENTS Widgets REQUIRED)
    set(QT_LIB Qt6::Widgets)
endif ()

# ==== SDL2（配合 vcpkg，Windows 下用 CONFIG）====
if (WIN32)
    find_package(SDL2 CONFIG REQUIRED)
else ()
    find_package(SDL2 REQUIRED)
endif ()

# ==== FFmpeg (用 find_library 找各个 .lib，让 CMake 自己搜路径) ====
find_library(AVFORMAT_LIB   avformat   REQUIRED)
find_library(AVCODEC_LIB    avcodec    REQUIRED)
find_library(AVDEVICE_LIB   avdevice   REQUIRED)
find_library(AVFILTER_LIB   avfilter   REQUIRED)
find_library(AVUTIL_LIB     avutil     REQUIRED)
find_library(SWRESAMPLE_LIB swresample REQUIRED)
find_library(SWSCALE_LIB    swscale    REQUIRED)

# ==== 源文件列表 ====
add_executable(QtFFmpegSdlPlayer
    main.cpp
    mainwindow.h
    mainwindow.cpp
    mainwindow.ui
    player_sdl_ffmpeg.h
    player_sdl_ffmpeg.cpp
)

# 非 Windows 才需要手动加 SDL include（Windows 下 SDL2 的 target 自带 include 目录）
if (NOT WIN32)
    target_include_directories(QtFFmpegSdlPlayer PRIVATE
        ${SDL2_INCLUDE_DIRS}
    )
endif ()

# ==== 链接库 ====
target_link_libraries(QtFFmpegSdlPlayer PRIVATE
    # Qt Widgets
    ${QT_LIB}

    # SDL2：照 vcpkg 官方推荐写法
    $<TARGET_NAME_IF_EXISTS:SDL2::SDL2main>
    $<IF:$<TARGET_EXISTS:SDL2::SDL2>,SDL2::SDL2,SDL2::SDL2-static>

    # FFmpeg 各组件（find_library 找到的是“完整路径”，不会再丢）
    ${AVFORMAT_LIB}
    ${AVCODEC_LIB}
    ${AVDEVICE_LIB}
    ${AVFILTER_LIB}
    ${AVUTIL_LIB}
    ${SWRESAMPLE_LIB}
    ${SWSCALE_LIB}
)

# MSVC 下一些小 warning 关掉
if (MSVC)
    target_compile_definitions(QtFFmpegSdlPlayer PRIVATE _CRT_SECURE_NO_WARNINGS)
endif ()
