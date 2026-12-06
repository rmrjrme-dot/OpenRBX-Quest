cmake_minimum_required(VERSION 3.22.1)
project(openrbx_quest LANGUAGES C CXX)

find_package(OpenXR REQUIRED CONFIG)

find_package(Perl REQUIRED)
find_program(OPENRBX_QUEST_MAKE NAMES gmake make REQUIRED)
set(OPENRBX_QUEST_OPENSSL_BINARY_DIR "${CMAKE_CURRENT_BINARY_DIR}/openssl-build")
set(OPENRBX_QUEST_OPENSSL_PREFIX "${OPENRBX_QUEST_OPENSSL_BINARY_DIR}/install")
if (ANDROID_PLATFORM MATCHES "^android-([0-9]+)$")
    set(OPENRBX_QUEST_ANDROID_API "${CMAKE_MATCH_1}")
else()
    set(OPENRBX_QUEST_ANDROID_API "${CMAKE_SYSTEM_VERSION}")
endif()
if (NOT EXISTS "${OPENRBX_QUEST_OPENSSL_PREFIX}/include/openssl/configuration.h")
    file(MAKE_DIRECTORY "${OPENRBX_QUEST_OPENSSL_BINARY_DIR}")
    set(OPENRBX_QUEST_NDK_BIN "${CMAKE_ANDROID_NDK}/toolchains/llvm/prebuilt/${CMAKE_HOST_SYSTEM_NAME}-x86_64/bin")
    if (NOT EXISTS "${OPENRBX_QUEST_NDK_BIN}/clang")
        set(OPENRBX_QUEST_NDK_BIN "${CMAKE_ANDROID_NDK}/toolchains/llvm/prebuilt/linux-x86_64/bin")
    endif()
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -E env
            "ANDROID_NDK_ROOT=${CMAKE_ANDROID_NDK}"
            "PATH=${OPENRBX_QUEST_NDK_BIN}:$ENV{PATH}"
            "${PERL_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/../../../../../3rdparty/openssl/Configure"
            android-arm64 no-shared no-tests no-docs no-apps
            "--prefix=${OPENRBX_QUEST_OPENSSL_PREFIX}" --libdir=lib
            "-D__ANDROID_API__=${OPENRBX_QUEST_ANDROID_API}"
        WORKING_DIRECTORY "${OPENRBX_QUEST_OPENSSL_BINARY_DIR}"
        RESULT_VARIABLE OPENRBX_QUEST_OPENSSL_CONFIGURE_RESULT
    )
    if (NOT OPENRBX_QUEST_OPENSSL_CONFIGURE_RESULT EQUAL 0)
        message(FATAL_ERROR "Could not configure OpenSSL for Quest")
    endif()
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -E env
            "ANDROID_NDK_ROOT=${CMAKE_ANDROID_NDK}"
            "PATH=${OPENRBX_QUEST_NDK_BIN}:$ENV{PATH}"
            "${OPENRBX_QUEST_MAKE}" -j2 build_libs
        WORKING_DIRECTORY "${OPENRBX_QUEST_OPENSSL_BINARY_DIR}"
        RESULT_VARIABLE OPENRBX_QUEST_OPENSSL_BUILD_RESULT
    )
    if (NOT OPENRBX_QUEST_OPENSSL_BUILD_RESULT EQUAL 0)
        message(FATAL_ERROR "Could not build OpenSSL for Quest")
    endif()
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -E env
            "ANDROID_NDK_ROOT=${CMAKE_ANDROID_NDK}"
            "PATH=${OPENRBX_QUEST_NDK_BIN}:$ENV{PATH}"
            "${OPENRBX_QUEST_MAKE}" install_dev
        WORKING_DIRECTORY "${OPENRBX_QUEST_OPENSSL_BINARY_DIR}"
        RESULT_VARIABLE OPENRBX_QUEST_OPENSSL_INSTALL_RESULT
    )
    if (NOT OPENRBX_QUEST_OPENSSL_INSTALL_RESULT EQUAL 0)
        message(FATAL_ERROR "Could not install OpenSSL for Quest")
    endif()
endif()

set(OPENRBX_BUILD_QUEST_ENGINE ON CACHE BOOL "Build the OpenRBX runtime for Quest" FORCE)
set(OPENRBX_QUEST_OPENSSL_INCLUDE_DIR "${OPENRBX_QUEST_OPENSSL_PREFIX}/include" CACHE INTERNAL "")
set(OPENRBX_QUEST_OPENSSL_CRYPTO_LIBRARY "${OPENRBX_QUEST_OPENSSL_PREFIX}/lib/libcrypto.a" CACHE INTERNAL "")
add_subdirectory("${CMAKE_CURRENT_LIST_DIR}/../../../../.." "${CMAKE_CURRENT_BINARY_DIR}/openrbx-engine")

add_library(android_native_app_glue STATIC
    "${CMAKE_ANDROID_NDK}/sources/android/native_app_glue/android_native_app_glue.c"
)
target_include_directories(android_native_app_glue PUBLIC
    "${CMAKE_ANDROID_NDK}/sources/android/native_app_glue"
)

add_library(openrbx_quest SHARED
    openxr_main.cpp
    quest_audio.cpp
    quest_engine.cpp
    quest_scene_renderer.cpp
)
target_compile_definitions(openrbx_quest PRIVATE
    G3D_DEBUG_NOGUI
    XR_USE_PLATFORM_ANDROID
    XR_USE_GRAPHICS_API_OPENGL_ES
)
target_compile_options(openrbx_quest PRIVATE -Wall -Wextra -Wpedantic)
target_link_options(openrbx_quest PRIVATE "-Wl,-z,max-page-size=16384")
target_link_libraries(openrbx_quest PRIVATE
    OpenXR::openxr_loader
    openrbx_engine_core
    android_native_app_glue
    android
    jnigraphics
    log
    aaudio
    EGL
    GLESv3
)
