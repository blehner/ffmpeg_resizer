cmake_minimum_required(VERSION 3.16)
project(ffmpeg_resizer LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(PkgConfig REQUIRED)
pkg_check_modules(AVFORMAT REQUIRED IMPORTED_TARGET libavformat)
pkg_check_modules(AVCODEC REQUIRED IMPORTED_TARGET libavcodec)
pkg_check_modules(AVUTIL REQUIRED IMPORTED_TARGET libavutil)
pkg_check_modules(SWSCALE REQUIRED IMPORTED_TARGET libswscale)

add_executable(ffmpeg_resizer src/main.cpp)

target_link_libraries(
    ffmpeg_resizer
    PRIVATE
        PkgConfig::AVFORMAT
        PkgConfig::AVCODEC
        PkgConfig::AVUTIL
        PkgConfig::SWSCALE
)

target_include_directories(
    ffmpeg_resizer
    PRIVATE
        ${AVFORMAT_INCLUDE_DIRS}
        ${AVCODEC_INCLUDE_DIRS}
        ${AVUTIL_INCLUDE_DIRS}
        ${SWSCALE_INCLUDE_DIRS}
)

target_compile_options(
    ffmpeg_resizer
    PRIVATE
        ${AVFORMAT_CFLAGS_OTHER}
        ${AVCODEC_CFLAGS_OTHER}
        ${AVUTIL_CFLAGS_OTHER}
        ${SWSCALE_CFLAGS_OTHER}
)

target_link_options(
    ffmpeg_resizer
    PRIVATE
        ${AVFORMAT_LDFLAGS_OTHER}
        ${AVCODEC_LDFLAGS_OTHER}
        ${AVUTIL_LDFLAGS_OTHER}
        ${SWSCALE_LDFLAGS_OTHER}
)
