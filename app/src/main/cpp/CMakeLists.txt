cmake_minimum_required(VERSION 3.22.1)
project(heropingpong LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(OpenXR REQUIRED CONFIG)

add_library(native_app_glue STATIC
    "${ANDROID_NDK}/sources/android/native_app_glue/android_native_app_glue.c"
)
target_include_directories(native_app_glue PUBLIC
    "${ANDROID_NDK}/sources/android/native_app_glue"
)

add_library(heropingpong SHARED
    main.cpp
    XrEngine.cpp
    MeshBuilder.cpp
    Renderer.cpp
    Physics.cpp
    AiOpponent.cpp
    GameLogic.cpp
    AudioEngine.cpp
    Haptics.cpp
    Settings.cpp
    VrUi.cpp
    MatchEventLog.cpp
)

target_include_directories(heropingpong PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
)

target_compile_options(heropingpong PRIVATE
    -O2
    -Wall
    -Wextra
    -Wno-unused-parameter
)

target_link_options(heropingpong PRIVATE
    -u ANativeActivity_onCreate
)

target_link_libraries(heropingpong PRIVATE
    native_app_glue
    OpenXR::openxr_loader
    GLESv3
    EGL
    aaudio
    android
    log
    m
)
