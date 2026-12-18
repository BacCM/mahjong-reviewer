cmake_minimum_required(VERSION 3.16)
project(mahjong_reviewer_gtk LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(PkgConfig REQUIRED)
pkg_check_modules(GTK3 REQUIRED IMPORTED_TARGET gtk+-3.0)

add_executable(mahjong-reviewer-gtk WIN32
    src/main.cpp
    src/app.cpp
    src/report.cpp
    src/tiles.cpp
)

target_include_directories(mahjong-reviewer-gtk PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party
    ${GTK3_INCLUDE_DIRS}
)

target_link_libraries(mahjong-reviewer-gtk PRIVATE PkgConfig::GTK3)
target_compile_options(mahjong-reviewer-gtk PRIVATE ${GTK3_CFLAGS_OTHER} -O2)

if (WIN32)
    target_link_options(mahjong-reviewer-gtk PRIVATE -static-libgcc -static-libstdc++)
    enable_language(RC)
    set(APP_ICON "${CMAKE_CURRENT_SOURCE_DIR}/assets/app.ico")
    configure_file(src/app.rc.in "${CMAKE_CURRENT_BINARY_DIR}/app.rc" @ONLY)
    set_source_files_properties("${CMAKE_CURRENT_BINARY_DIR}/app.rc" PROPERTIES
        OBJECT_DEPENDS "${APP_ICON}")
    target_sources(mahjong-reviewer-gtk PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/app.rc")
endif()
