cmake_minimum_required(VERSION 3.20)

project(spikeout-recomp
    VERSION 0.2.1
    DESCRIPTION "Static recompilation of Sega Model 3 Spikeout"
    LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# Apple's libc++ keeps C++20's std::jthread and std::stop_token (the network code's threads) behind its experimental
# switch; they are in its headers only (nothing more to link).
if(APPLE AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    add_compile_options($<$<COMPILE_LANGUAGE:CXX>:-fexperimental-library>)
endif()
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# iOS / iPadOS (docs/building-ios.md): configured with -G Xcode -DCMAKE_SYSTEM_NAME=iOS on a Mac (the
# GitHub workflow ios.yml). Only the app is built for it (spikeout-interp: the interpreter, as iOS allows no JIT,
# and no recompiled code), the shader compilers taken from the Mac itself (they run at build time); the lobby
# on mbedTLS (SPIKEOUT_CURL_MBEDTLS). Not yet: the in-game update (TestFlight and the App Store update it).
if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
    set(SPIKEOUT_IOS ON)
    enable_language(OBJC)   # (SDL's; here already, for its flags below)
    enable_language(OBJCXX) # (tools/ios_files.mm: the Files app's picker)
    add_compile_definitions(SPIKEOUT_IOS)
    set(SPIKEOUT_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(SPIKEOUT_UPDATE_KEY "" CACHE STRING "" FORCE)
    set(SPIKEOUT_ROM_DIR "" CACHE PATH "" FORCE)
    # (an archive for TestFlight holds the app alone, under Products/Applications: every library left out of it,
    # the app put back in, spikeout-interp below; else Xcode makes a "generic" archive it won't upload)
    set(CMAKE_XCODE_ATTRIBUTE_SKIP_INSTALL YES)
    # (a dSYM in the archive: TestFlight's crash reports name the functions. With -g in every language's flags: without
    # it there CMake writes GCC_GENERATE_DEBUGGING_SYMBOLS = NO in each target, over any setting for the whole project,
    # and the uploads up to build 19 had none. The code made is the same, and the symbols stay out of the app. The other
    # half: CONFIGURATION_BUILD_DIR, spikeout-interp below)
    set(CMAKE_XCODE_ATTRIBUTE_DEBUG_INFORMATION_FORMAT "dwarf-with-dsym")
    foreach(_lang C CXX OBJC OBJCXX)
        string(APPEND CMAKE_${_lang}_FLAGS " -g")
    endforeach()
else()
    set(SPIKEOUT_IOS OFF)
endif()

option(SPIKEOUT_BUILD_TESTS "Build unit tests" ON)
option(SPIKEOUT_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
endif()

# Windows with MinGW: GCC's own runtime (libstdc++, libgcc, winpthread) built
# into each program, so a download runs on a PC without GCC installed.
if(MINGW)
    option(SPIKEOUT_STATIC_RUNTIME "Link GCC's runtime into the programs (MinGW)" ON)
    if(SPIKEOUT_STATIC_RUNTIME)
        add_link_options(-static)
    endif()
endif()

add_library(spikeout_warnings INTERFACE)
if(MSVC)
    target_compile_options(spikeout_warnings INTERFACE /W4 /permissive- /utf-8)
    if(SPIKEOUT_WARNINGS_AS_ERRORS)
        target_compile_options(spikeout_warnings INTERFACE /WX)
    endif()
else()
    target_compile_options(spikeout_warnings INTERFACE -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wno-sign-conversion)
    if(SPIKEOUT_WARNINGS_AS_ERRORS)
        target_compile_options(spikeout_warnings INTERFACE -Werror)
    endif()
endif()

# PowerPC 603e decoder and disassembler (the front end of the recompiler).
add_library(ppc
    src/ppc/decoder.cpp
    src/ppc/disasm.cpp
    src/ppc/timing.cpp)
target_include_directories(ppc PUBLIC src)
target_link_libraries(ppc PRIVATE spikeout_warnings)

# Model 3 runtime: memory map, ROM loading, game definitions.
add_library(m3runtime
    src/runtime/bus.cpp
    src/runtime/netboard.cpp
    src/runtime/jtag.cpp
    src/runtime/commboard.cpp
    src/runtime/eeprom.cpp
    src/runtime/rtc.cpp
    src/runtime/tilegen.cpp
    src/runtime/tile_sides.cpp
    src/runtime/widescreen.cpp
    src/runtime/real3d.cpp
    src/runtime/real3d_render.cpp
    src/runtime/real3d_scene.cpp
    src/runtime/real3d_interp.cpp
    src/runtime/scsp.cpp
    src/runtime/soundboard.cpp
    src/runtime/dsb2.cpp
    src/runtime/crypt315_5881.cpp
    src/runtime/memory_map.cpp
    src/runtime/rom.cpp
    src/runtime/zip.cpp
    src/runtime/usart8251.cpp
    src/runtime/watched_memory.cpp
    src/runtime/snapshots.cpp
    src/runtime/cpu_time.cpp
    src/runtime/host_sampler.cpp
    src/runtime/memory_free.cpp
    src/games/games.cpp
    src/games/spikeofe.cpp
    src/games/spikeofe_camera.cpp
    src/games/spikeofe_models.cpp)
target_include_directories(m3runtime PUBLIC src)
target_link_libraries(m3runtime PUBLIC ppc PRIVATE moira minimp3 spikeout_warnings)

# Network play (docs/netplay.md): UDP sockets, LAN discovery, Mode B sessions.
# The version (shown in the menu and checked for updates, src/net/update.hpp):
# a release is built with its tag without the "v" (-DSPIKEOUT_VERSION=0.1.0-preview2,
# tools/make-release.ps1 checks); any other build ends in -dev and never checks.
set(SPIKEOUT_VERSION "${PROJECT_VERSION}-dev" CACHE STRING "This build's version (a release: its tag without the v)")
set(SPIKEOUT_RELEASES_URL "https://api.github.com/repos/tastyrepublic/spikeout-recomp/releases?per_page=30" CACHE STRING "The releases checked for a newer version (GitHub's API)")
add_library(m3net src/net/udp.cpp src/net/session.cpp src/net/direct.cpp src/net/voice_link.cpp src/net/stun.cpp src/net/digest.cpp src/net/compress.cpp src/net/update_versions.cpp)
target_include_directories(m3net PUBLIC src)
target_compile_definitions(m3net PUBLIC SPIKEOUT_VERSION="${SPIKEOUT_VERSION}")
target_link_libraries(m3net PRIVATE spikeout_warnings)
find_package(Threads REQUIRED)
target_link_libraries(m3net PUBLIC Threads::Threads)
if(WIN32)
    target_link_libraries(m3net PRIVATE ws2_32 iphlpapi winmm) # (winmm: timeBeginPeriod, direct connect's room)
endif()

# zstd (BSD-3-Clause, Meta), downloaded and built with the project:
# network play sends save states compressed (a player joining a game in
# progress, a machine that went out of step).
include(FetchContent)
set(ZSTD_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
set(ZSTD_BUILD_SHARED OFF CACHE BOOL "" FORCE)
set(ZSTD_BUILD_STATIC ON CACHE BOOL "" FORCE)
set(ZSTD_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(ZSTD_LEGACY_SUPPORT OFF CACHE BOOL "" FORCE)
set(ZSTD_MULTITHREAD_SUPPORT OFF CACHE BOOL "" FORCE)
FetchContent_Declare(zstd
    GIT_REPOSITORY https://github.com/facebook/zstd.git
    GIT_TAG v1.5.7
    GIT_SHALLOW TRUE
    SOURCE_SUBDIR build/cmake)
FetchContent_MakeAvailable(zstd)
target_link_libraries(m3net PUBLIC libzstd_static)
target_include_directories(m3net PUBLIC ${zstd_SOURCE_DIR}/lib)

# Monocypher 4.0.2 (CC0 or BSD-2-Clause, Loup Vaillant and others; third_party/monocypher, from its GitHub tag):
# a report's network game recording locked to the project owner's key (tools/report_lock.hpp).
enable_language(C)
add_library(monocypher STATIC third_party/monocypher/monocypher.c)
target_include_directories(monocypher SYSTEM PUBLIC third_party/monocypher)
if(MSVC)
    target_compile_options(monocypher PRIVATE /w)
else()
    target_compile_options(monocypher PRIVATE -w)
endif()
target_link_libraries(m3net PUBLIC monocypher)
if(WIN32)
    target_link_libraries(m3net PUBLIC bcrypt) # (BCryptGenRandom: the lock's random bytes)
endif()

# Team voice (src/voice: docs/voice.md). Opus 1.5.2 (BSD-3-Clause, Xiph.Org and others) codes the voice; SpeexDSP
# 1.2.1's echo canceller and preprocessor (BSD-3-Clause, Jean-Marc Valin and others) take the game's own sound and the
# other players' voices out of the microphone. Both downloaded from their tags, built here.
set(OPUS_BUILD_SHARED_LIBRARY OFF CACHE BOOL "" FORCE)
set(OPUS_BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(OPUS_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
set(OPUS_INSTALL_PKG_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
set(OPUS_INSTALL_CMAKE_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
FetchContent_Declare(opus
    GIT_REPOSITORY https://github.com/xiph/opus.git
    GIT_TAG v1.5.2
    GIT_SHALLOW TRUE
    SYSTEM)
FetchContent_MakeAvailable(opus)
FetchContent_Declare(speexdsp
    GIT_REPOSITORY https://github.com/xiph/speexdsp.git
    GIT_TAG SpeexDSP-1.2.1
    GIT_SHALLOW TRUE
    SOURCE_SUBDIR no-cmake-here) # (autotools only: its sources built below)
FetchContent_MakeAvailable(speexdsp)
set(speexdsp_dir ${speexdsp_SOURCE_DIR}/libspeexdsp)
add_library(speexdsp STATIC ${speexdsp_dir}/mdf.c ${speexdsp_dir}/preprocess.c ${speexdsp_dir}/fftwrap.c
    ${speexdsp_dir}/kiss_fft.c ${speexdsp_dir}/kiss_fftr.c ${speexdsp_dir}/filterbank.c)
file(WRITE ${CMAKE_BINARY_DIR}/speexdsp/speex/speexdsp_config_types.h
    "#ifndef SPEEXDSP_CONFIG_TYPES_H\n#define SPEEXDSP_CONFIG_TYPES_H\n#include <stdint.h>\n"
    "typedef int16_t spx_int16_t;\ntypedef uint16_t spx_uint16_t;\ntypedef int32_t spx_int32_t;\ntypedef uint32_t spx_uint32_t;\n#endif\n")
# (its own headers ask for the file as "speexdsp_config_types.h", with no folder: found only in speex/ itself. Windows
# and macOS never read it)
target_include_directories(speexdsp SYSTEM PUBLIC ${speexdsp_SOURCE_DIR}/include ${CMAKE_BINARY_DIR}/speexdsp/speex)
target_compile_definitions(speexdsp PRIVATE FLOATING_POINT USE_KISS_FFT EXPORT=)
if(MSVC)
    target_compile_options(speexdsp PRIVATE /w)
else()
    target_compile_options(speexdsp PRIVATE -w)
    target_link_libraries(speexdsp PRIVATE m)
endif()
add_library(m3voice src/voice/voice_engine.cpp)
target_include_directories(m3voice PUBLIC src)
target_link_libraries(m3voice PUBLIC Opus::opus speexdsp PRIVATE spikeout_warnings)
# (its measures on recordings: error correction on and off, the echo canceller; docs/voice.md)
add_executable(voice_quality tools/voice_quality.cpp)
target_link_libraries(voice_quality PRIVATE m3voice spikeout_warnings)

# The internet lobby's client (src/net/lobby.cpp): a WebSocket over TLS to
# the lobby Worker (lobby/), through libcurl (curl license): the system's if
# CMake finds it and it speaks wss, else built with the project: on Windows'
# own TLS (Schannel), elsewhere on OpenSSL; on iOS on mbedTLS (curl 8.15 has
# no Apple TLS left, iOS no OpenSSL), its authorities the app's own list
# (assets/certs/cacert.pem, Mozilla's, as curl publishes it: iOS gives apps no
# file of them). Without it, LAN play only. The lobby's address is fixed in the
# build (players can't change it).
include(FetchContent)
option(SPIKEOUT_LOBBY "Build the internet lobby client (libcurl)" ON)
option(SPIKEOUT_CURL_MBEDTLS "Build curl on mbedTLS with the app's own list of authorities (iOS's way; elsewhere to test it)" ${SPIKEOUT_IOS})
set(SPIKEOUT_LOBBY_URL "wss://spikeout-lobby.spikeout-lobby.workers.dev/v1/lobby" CACHE STRING "The internet lobby (wss://.../v1/lobby; lobby/, on the owner's Cloudflare account)")
if(SPIKEOUT_LOBBY)
    # A system libcurl must speak wss: WebSockets are on by default from curl
    # 8.11, and older builds (Ubuntu 24.04's 8.5, macOS's) leave them out yet
    # still declare curl_ws_send, which then says "Unsupported protocol". So
    # it's asked, by running it (cmake/curl_probe: in a directory of its own,
    # so a curl found there and not wanted leaves no target behind).
    if(NOT SPIKEOUT_CURL_MBEDTLS)
        add_subdirectory(cmake/curl_probe)
    endif()
    set(CURL_FOUND OFF)
    if(SPIKEOUT_CURL_MBEDTLS)
        # mbedTLS 3.6 (the long-term branch; curl 8.15 takes 3.x), its library only, as curl's FindMbedTLS
        # expects it found: the three libraries' targets and the include folder given
        set(ENABLE_PROGRAMS OFF CACHE BOOL "" FORCE)
        set(ENABLE_TESTING OFF CACHE BOOL "" FORCE)
        set(MBEDTLS_FATAL_WARNINGS OFF CACHE BOOL "" FORCE)
        set(USE_SHARED_MBEDTLS_LIBRARY OFF CACHE BOOL "" FORCE)
        set(USE_STATIC_MBEDTLS_LIBRARY ON CACHE BOOL "" FORCE)
        set(DISABLE_PACKAGE_CONFIG_AND_INSTALL ON CACHE BOOL "" FORCE)
        FetchContent_Declare(mbedtls
            URL https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-3.6.8/mbedtls-3.6.8.tar.bz2
            URL_HASH SHA256=bc54b818e87f49c0b3281dd85d24adaede0e63b4e822e3fbd49c005a38b9595b)
        FetchContent_MakeAvailable(mbedtls)
        set(MBEDTLS_INCLUDE_DIR ${mbedtls_SOURCE_DIR}/include CACHE PATH "" FORCE)
        set(MBEDTLS_LIBRARY mbedtls CACHE STRING "" FORCE)
        set(MBEDX509_LIBRARY mbedx509 CACHE STRING "" FORCE)
        set(MBEDCRYPTO_LIBRARY mbedcrypto CACHE STRING "" FORCE)
    elseif(SPIKEOUT_SYSTEM_CURL)
        find_package(CURL REQUIRED)
    elseif(SPIKEOUT_SYSTEM_CURL_SEEN)
        message(STATUS "The system's libcurl doesn't speak wss (no WebSockets): curl built with the project")
    endif()
    if(NOT CURL_FOUND AND NOT WIN32 AND NOT SPIKEOUT_CURL_MBEDTLS)
        if(APPLE AND NOT OPENSSL_ROOT_DIR) # (Homebrew's, which CMake doesn't look in)
            execute_process(COMMAND brew --prefix openssl@3 OUTPUT_VARIABLE _ssl OUTPUT_STRIP_TRAILING_WHITESPACE
                            ERROR_QUIET RESULT_VARIABLE _ssl_found)
            if(_ssl_found EQUAL 0 AND EXISTS "${_ssl}")
                set(OPENSSL_ROOT_DIR "${_ssl}")
            endif()
        endif()
        find_package(OpenSSL QUIET)
        if(NOT OPENSSL_FOUND)
            message(STATUS "No OpenSSL to build curl on")
            set(SPIKEOUT_LOBBY OFF)
        endif()
    endif()
    if(NOT CURL_FOUND AND SPIKEOUT_LOBBY)
        set(BUILD_CURL_EXE OFF CACHE BOOL "" FORCE)
        set(BUILD_LIBCURL_DOCS OFF CACHE BOOL "" FORCE)
        set(BUILD_MISC_DOCS OFF CACHE BOOL "" FORCE)
        set(ENABLE_CURL_MANUAL OFF CACHE BOOL "" FORCE)
        set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
        set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
        set(BUILD_STATIC_LIBS ON CACHE BOOL "" FORCE)
        set(CURL_DISABLE_INSTALL ON CACHE BOOL "" FORCE)
        if(SPIKEOUT_CURL_MBEDTLS)
            set(CURL_USE_MBEDTLS ON CACHE BOOL "" FORCE)
            set(CURL_USE_OPENSSL OFF CACHE BOOL "" FORCE)
            set(CURL_USE_SCHANNEL OFF CACHE BOOL "" FORCE)
            set(CURL_CA_BUNDLE none CACHE STRING "" FORCE) # (the app gives its own: net::set_ca_file)
            set(CURL_CA_PATH none CACHE STRING "" FORCE)
        elseif(WIN32)
            set(CURL_USE_SCHANNEL ON CACHE BOOL "" FORCE)
            set(CURL_USE_OPENSSL OFF CACHE BOOL "" FORCE)
        else()
            set(CURL_USE_OPENSSL ON CACHE BOOL "" FORCE)
        endif()
        set(CURL_USE_LIBPSL OFF CACHE BOOL "" FORCE)
        set(CURL_USE_LIBSSH2 OFF CACHE BOOL "" FORCE)
        set(USE_LIBIDN2 OFF CACHE BOOL "" FORCE)
        set(USE_NGHTTP2 OFF CACHE BOOL "" FORCE)
        set(CURL_ZLIB OFF CACHE BOOL "" FORCE)
        set(CURL_BROTLI OFF CACHE BOOL "" FORCE)
        set(CURL_ZSTD OFF CACHE BOOL "" FORCE)
        set(HTTP_ONLY ON CACHE BOOL "" FORCE)
        set(CURL_ENABLE_EXPORT_TARGET OFF CACHE BOOL "" FORCE)
        set(_shared ${BUILD_SHARED_LIBS})
        set(BUILD_SHARED_LIBS OFF)
        FetchContent_Declare(curl
            GIT_REPOSITORY https://github.com/curl/curl.git
            GIT_TAG curl-8_15_0
            GIT_SHALLOW TRUE)
        FetchContent_MakeAvailable(curl)
        set(BUILD_SHARED_LIBS ${_shared})
    endif()
endif()
if(SPIKEOUT_LOBBY AND TARGET CURL::libcurl)
    target_sources(m3net PRIVATE src/net/lobby.cpp src/net/update.cpp src/net/report.cpp)
    target_link_libraries(m3net PUBLIC CURL::libcurl)
    target_compile_definitions(m3net PUBLIC SPIKEOUT_LOBBY SPIKEOUT_LOBBY_URL="${SPIKEOUT_LOBBY_URL}"
                               SPIKEOUT_RELEASES_URL="${SPIKEOUT_RELEASES_URL}")
    if(SPIKEOUT_CURL_MBEDTLS) # (the authorities built in: net::set_ca_file gives them to each request)
        set(ca_bundle_cpp ${CMAKE_BINARY_DIR}/ca_bundle/ca_bundle_pem.cpp)
        add_custom_command(
            OUTPUT ${ca_bundle_cpp}
            COMMAND ${CMAKE_COMMAND} -DNAME=ca_bundle_pem -DIN=${CMAKE_SOURCE_DIR}/assets/certs/cacert.pem -DOUT=${ca_bundle_cpp}
                    -P ${CMAKE_SOURCE_DIR}/cmake/embed_file.cmake
            DEPENDS ${CMAKE_SOURCE_DIR}/assets/certs/cacert.pem ${CMAKE_SOURCE_DIR}/cmake/embed_file.cmake
            COMMENT "Embedding the list of certificate authorities"
            VERBATIM)
        target_sources(m3net PRIVATE ${ca_bundle_cpp})
        target_compile_definitions(m3net PUBLIC SPIKEOUT_CA_BUNDLE)
    endif()
    # Bug reports to GitHub (src/net/report.hpp): the repository's issues, opened by the player logged in to GitHub
    # from the game: the project's GitHub App's client ID (public; empty: no login offered, a zip only).
    set(SPIKEOUT_REPORT_REPO "tastyrepublic/spikeout-recomp" CACHE STRING "The GitHub repository the reports become issues on")
    set(SPIKEOUT_GITHUB_CLIENT_ID "Iv23lix0ed2ATx6BOHJC" CACHE STRING "The project's GitHub App's client ID (public; the owner's app \"Spikeout reports\"; empty: no login)")
    target_compile_definitions(m3net PUBLIC SPIKEOUT_REPORT_REPO="${SPIKEOUT_REPORT_REPO}"
                               SPIKEOUT_GITHUB_CLIENT_ID="${SPIKEOUT_GITHUB_CLIENT_ID}")
else()
    target_sources(m3net PRIVATE src/net/lobby_none.cpp src/net/report_none.cpp)
    message(STATUS "No libcurl: the internet lobby is left out (LAN play only)")
endif()

# The in-game update (src/net/install.hpp, docs/updating.md): a newer release downloaded, checked against the
# project's update key (Monocypher EdDSA; tools/update_sign.c signs the downloads in the release workflow), put in
# place of the program and started. SPIKEOUT_UPDATE_KEY: the public key (hex); empty: the game never installs.
set(SPIKEOUT_UPDATE_KEY "9fbdba2f72c5d62f0064caf73ec14bb9ff11c9cf9142bbd075cc9f3a2ef692b3" CACHE STRING "The project's update key (public, hex: tools/update_sign.c keygen, 2026-11-17); empty: no in-game installing")
add_library(m3install src/net/install.cpp)
target_link_libraries(m3install PUBLIC m3net m3runtime PRIVATE spikeout_warnings)
target_compile_definitions(m3install PRIVATE SPIKEOUT_UPDATE_KEY="${SPIKEOUT_UPDATE_KEY}")
if(SPIKEOUT_LOBBY AND TARGET CURL::libcurl)
    target_sources(m3install PRIVATE src/net/install_download.cpp)
else()
    target_sources(m3install PRIVATE src/net/install_download_none.cpp)
endif()
# The signer (C only: the release workflow builds it with cc, without CMake)
add_executable(update_sign tools/update_sign.c)
target_link_libraries(update_sign PRIVATE monocypher)
target_include_directories(update_sign PRIVATE src)
if(WIN32)
    target_link_libraries(update_sign PRIVATE bcrypt)
endif()

# Moira 68000 core (MIT, Dirk W. Hoffmann, v3.0; third_party/moira) for the
# network board's 68000. Musashi was rejected: its bundled SoftFloat 2b
# license has a disputed indemnity clause.
# minimp3 (CC0, lieff/minimp3, third_party/minimp3): decodes the music
# board's MPEG audio.
add_library(minimp3 STATIC third_party/minimp3/minimp3.cpp)
target_include_directories(minimp3 SYSTEM PUBLIC third_party/minimp3)
if(MSVC)
    target_compile_options(minimp3 PRIVATE /w)
else()
    target_compile_options(minimp3 PRIVATE -w)
endif()

add_library(moira STATIC third_party/moira/Moira.cpp third_party/moira/MoiraDebugger.cpp)
target_include_directories(moira SYSTEM PUBLIC third_party/moira)
if(MSVC)
    target_compile_options(moira PRIVATE /bigobj /w)
else()
    target_compile_options(moira PRIVATE -w)
    if(MINGW)
        target_compile_options(moira PRIVATE -Wa,-mbig-obj)
    endif()
endif()

# Static analysis: control flow (functions, blocks, jump tables).
add_library(analysis
    src/analysis/code_image.cpp
    src/analysis/control_flow.cpp
    src/analysis/boot_image.cpp)
target_include_directories(analysis PUBLIC src)
target_link_libraries(analysis PUBLIC ppc m3runtime PRIVATE spikeout_warnings)

# Recompiled code has to give the same floating-point results on every
# machine (save states and rollback netplay compare state across them), so
# separate multiplies and adds must never be fused into FMA instructions.
# MSVC doesn't contract by default.
add_library(spikeout_fp INTERFACE)
if(NOT MSVC)
    target_compile_options(spikeout_fp INTERFACE -ffp-contract=off)
endif()

# What recompiled code runs against (CPU state, bus, function table).
# Linking it brings in spikeout_fp for the generated code.
add_library(recomp_runtime src/recomp/context.cpp src/recomp/frame_timing.cpp src/games/spikeofe_hooks.cpp)
target_include_directories(recomp_runtime PUBLIC src)
target_link_libraries(recomp_runtime PUBLIC ppc m3runtime spikeout_fp PRIVATE spikeout_warnings)

# The lifter: analyzed PowerPC code -> C++ source.
add_library(recomp_lifter src/recomp/lifter.cpp)
target_include_directories(recomp_lifter PUBLIC src)
target_link_libraries(recomp_lifter PUBLIC analysis PRIVATE spikeout_warnings)

add_executable(ppcdis tools/ppcdis.cpp)
target_link_libraries(ppcdis PRIVATE ppc spikeout_warnings)

add_executable(romcheck tools/romcheck.cpp)
target_link_libraries(romcheck PRIVATE m3runtime spikeout_warnings)

# The network sessions alone on simulated lines (docs/sending.md, "How to test it").
add_executable(netbench tools/netbench.cpp)
target_link_libraries(netbench PRIVATE m3net spikeout_warnings)

add_executable(codemap tools/codemap.cpp)
target_link_libraries(codemap PRIVATE analysis spikeout_warnings)

add_executable(ppcrecomp tools/ppcrecomp.cpp)
target_link_libraries(ppcrecomp PRIVATE recomp_lifter spikeout_warnings)

# SDL3, for the window and the GPU renderer: from the system if CMake finds
# it, otherwise downloaded and built with the project (zlib license).
option(SPIKEOUT_FRONTEND "Build the spikeout window (SDL3)" ON)
option(SPIKEOUT_GPU "Build the GPU renderer (SDL GPU: Vulkan, Metal)" ON)
include(FetchContent)
if(SPIKEOUT_FRONTEND OR SPIKEOUT_GPU)
    find_package(SDL3 CONFIG QUIET)
    if(NOT SDL3_FOUND)
        set(SDL_SHARED OFF CACHE BOOL "" FORCE)
        set(SDL_STATIC ON CACHE BOOL "" FORCE)
        set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
        set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
        if(SPIKEOUT_IOS)
            # (the game never uses a camera: without SDL's, the App Store doesn't ask the iPad app why it would)
            set(SDL_CAMERA OFF CACHE BOOL "" FORCE)
            # (3.4.20 at least: before it an external monitor, extended or mirrored, ran the whole app a second time inside
            # itself, its screen taken for a new launch, and it crashed: SDL's issue 16465. The computers' SDL stays the
            # one tested there until their next round of tests)
            set(SPIKEOUT_SDL_TAG release-3.4.22)
        else()
            set(SPIKEOUT_SDL_TAG release-3.4.16)
        endif()
        FetchContent_Declare(SDL3
            GIT_REPOSITORY https://github.com/libsdl-org/SDL.git
            GIT_TAG ${SPIKEOUT_SDL_TAG}
            GIT_SHALLOW TRUE)
        FetchContent_MakeAvailable(SDL3)
    endif()
endif()

# The app's icon (assets/icon, made by tools/make-icons.ps1 from the owner's
# picture): built into the window (SDL sets it: title bar, taskbar, macOS's
# Dock) and, on Windows, the .exe's own (Explorer). spikeout_window_app(<target>)
# gives a window program both, and no console window on Windows.
if(SPIKEOUT_FRONTEND)
    set(app_icon_cpp ${CMAKE_BINARY_DIR}/app_icon/app_icon_png.cpp)
    add_custom_command(
        OUTPUT ${app_icon_cpp}
        COMMAND ${CMAKE_COMMAND} -DNAME=app_icon_png -DIN=${CMAKE_SOURCE_DIR}/assets/icon/icon-256.png -DOUT=${app_icon_cpp}
                -P ${CMAKE_SOURCE_DIR}/cmake/embed_file.cmake
        DEPENDS ${CMAKE_SOURCE_DIR}/assets/icon/icon-256.png ${CMAKE_SOURCE_DIR}/cmake/embed_file.cmake
        COMMENT "Embedding the app's icon"
        VERBATIM)
    add_library(app_icon STATIC ${app_icon_cpp})
    target_include_directories(app_icon PUBLIC src)
    if(WIN32)
        enable_language(RC)
    endif()
endif()
function(spikeout_window_app target)
    target_link_libraries(${target} PRIVATE app_icon)
    # (Windows: a program with no console window of its own; spikeout.cpp prints to the one it was started from)
    set_target_properties(${target} PROPERTIES WIN32_EXECUTABLE ON)
    if(WIN32)
        target_sources(${target} PRIVATE ${CMAKE_SOURCE_DIR}/assets/icon/spikeout.rc)
        target_link_libraries(${target} PRIVATE dbghelp) # (tools/player_report.hpp: a crash's minidump)
    endif()
endfunction()

# The GPU renderer. Its shaders (src/gpu/shaders, GLSL) are compiled at build
# time to SPIR-V for Vulkan with glslang (BSD-3-Clause and others) and to
# Metal source with SPIRV-Cross (Apache-2.0), both downloaded as build tools.
if(SPIKEOUT_GPU)
  if(SPIKEOUT_IOS)
    # (cross-built: the compilers must run here, at build time: the Mac's own, e.g. Homebrew's glslang and
    # spirv-cross)
    find_program(SPIKEOUT_GLSLANG NAMES glslang glslangValidator REQUIRED)
    find_program(SPIKEOUT_SPIRV_CROSS NAMES spirv-cross REQUIRED)
    set(shader_tool_deps)
  else()
    set(ENABLE_OPT OFF CACHE BOOL "" FORCE)
    set(ENABLE_GLSLANG_BINARIES ON CACHE BOOL "" FORCE)
    set(GLSLANG_TESTS OFF CACHE BOOL "" FORCE)
    set(GLSLANG_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
    set(ENABLE_HLSL OFF CACHE BOOL "" FORCE)
    set(ENABLE_SPVREMAPPER OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(glslang
        GIT_REPOSITORY https://github.com/KhronosGroup/glslang.git
        GIT_TAG 16.4.0
        GIT_SHALLOW TRUE)
    set(SPIRV_CROSS_CLI ON CACHE BOOL "" FORCE)
    foreach(part GLSL HLSL MSL CPP REFLECT UTIL) # the command-line tool needs them all
        set(SPIRV_CROSS_ENABLE_${part} ON CACHE BOOL "" FORCE)
    endforeach()
    set(SPIRV_CROSS_STATIC ON CACHE BOOL "" FORCE)
    set(SPIRV_CROSS_SHARED OFF CACHE BOOL "" FORCE)
    set(SPIRV_CROSS_ENABLE_TESTS OFF CACHE BOOL "" FORCE)
    set(SPIRV_CROSS_ENABLE_C_API OFF CACHE BOOL "" FORCE)
    set(SPIRV_CROSS_SKIP_INSTALL ON CACHE BOOL "" FORCE)
    FetchContent_Declare(spirv_cross
        GIT_REPOSITORY https://github.com/KhronosGroup/SPIRV-Cross.git
        GIT_TAG vulkan-sdk-1.4.350.0
        GIT_SHALLOW TRUE)
    FetchContent_MakeAvailable(glslang spirv_cross)
    set(SPIKEOUT_GLSLANG $<TARGET_FILE:glslang-standalone>)
    set(SPIKEOUT_SPIRV_CROSS $<TARGET_FILE:spirv-cross>)
    set(shader_tool_deps glslang-standalone spirv-cross)
  endif()

    set(shader_dir ${CMAKE_SOURCE_DIR}/src/gpu/shaders)
    set(shader_out ${CMAKE_BINARY_DIR}/shaders)
    file(MAKE_DIRECTORY ${shader_out})
    # FILE, or FILE@DEFINE@...: a variant built with those defines set,
    # named file_define..._stage (scene.frag@OPAQUE -> scene_opaque_frag).
    set(shaders present.vert present.frag scene.vert scene.frag scene.frag@OPAQUE scene.frag@QUADS
        scene.frag@OPAQUE@QUADS scene.frag@QUADS@BOUNDED scene.frag@OPAQUE@QUADS@BOUNDED background_fog.frag composite.frag screen.frag)
    file(GLOB shader_includes ${shader_dir}/*.glsl)
    set(msl_ios)
    if(SPIKEOUT_IOS)
        set(msl_ios --msl-ios) # (Metal's iOS flavour)
    endif()
    set(shader_sources)
    foreach(entry ${shaders})
        string(REPLACE "@" ";" parts ${entry})
        list(GET parts 0 shader)
        string(REGEX REPLACE "\\.(vert|frag)$" "" base ${shader})
        string(REGEX MATCH "(vert|frag)$" stage ${shader})
        set(defines)
        set(name ${base})
        list(REMOVE_AT parts 0)
        foreach(define ${parts})
            list(APPEND defines -D${define})
            string(TOLOWER ${define} lower)
            set(name ${name}_${lower})
        endforeach()
        set(name ${name}_${stage})
        set(spv ${shader_out}/${name}.spv)
        set(metal_spv ${shader_out}/${name}_metal.spv) # (with METAL: Metal's binding numbers)
        set(msl ${shader_out}/${name}.msl)
        set(cpp ${shader_out}/${name}.cpp)
        add_custom_command(
            OUTPUT ${cpp}
            COMMAND ${SPIKEOUT_GLSLANG} -V --target-env vulkan1.0 -I${shader_dir} ${defines}
                    -o ${spv} ${shader_dir}/${shader}
            COMMAND ${SPIKEOUT_GLSLANG} -V --target-env vulkan1.0 -I${shader_dir} ${defines} -DMETAL
                    -o ${metal_spv} ${shader_dir}/${shader}
            COMMAND ${SPIKEOUT_SPIRV_CROSS} ${metal_spv} --msl ${msl_ios} --msl-version 20100 --msl-decoration-binding --output ${msl}
            COMMAND ${CMAKE_COMMAND} -DNAME=${name} -DSPV=${spv} -DMSL=${msl} -DOUT=${cpp}
                    -P ${CMAKE_SOURCE_DIR}/cmake/embed_shader.cmake
            DEPENDS ${shader_dir}/${shader} ${shader_includes} ${CMAKE_SOURCE_DIR}/cmake/embed_shader.cmake
                    ${shader_tool_deps}
            COMMENT "Compiling shader ${name}"
            VERBATIM)
        list(APPEND shader_sources ${cpp})
    endforeach()

    # The in-game menu: RmlUi (MIT) with FreeType (FreeType License) for its
    # text, drawn through RmlUi's SDL GPU renderer (third_party/rmlui_sdl_gpu).
    # Its page, style and fonts (assets/) are embedded in the program.
    set(FT_DISABLE_ZLIB ON CACHE BOOL "" FORCE)
    set(FT_DISABLE_BZIP2 ON CACHE BOOL "" FORCE)
    set(FT_DISABLE_PNG ON CACHE BOOL "" FORCE)
    set(FT_DISABLE_HARFBUZZ ON CACHE BOOL "" FORCE)
    set(FT_DISABLE_BROTLI ON CACHE BOOL "" FORCE)
    set(SKIP_INSTALL_ALL ON CACHE BOOL "" FORCE)
    FetchContent_Declare(freetype
        GIT_REPOSITORY https://github.com/freetype/freetype.git
        GIT_TAG VER-2-14-2
        GIT_SHALLOW TRUE
        SYSTEM)
    FetchContent_MakeAvailable(freetype)
    if(NOT TARGET Freetype::Freetype)
        add_library(Freetype::Freetype ALIAS freetype)
    endif()
    set(CMAKE_DISABLE_FIND_PACKAGE_Freetype ON) # RmlUi takes the one above
    set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
    set(RMLUI_SAMPLES OFF CACHE BOOL "" FORCE)
    set(RMLUI_FONT_ENGINE "freetype" CACHE STRING "" FORCE)
    set(RMLUI_PRECOMPILED_HEADERS OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(rmlui
        GIT_REPOSITORY https://github.com/mikke89/RmlUi.git
        GIT_TAG 6.3
        GIT_SHALLOW TRUE
        SYSTEM)
    FetchContent_MakeAvailable(rmlui)

    set(ui_out ${CMAKE_BINARY_DIR}/ui)
    file(MAKE_DIRECTORY ${ui_out})
    set(ui_sources)
    foreach(entry menu_rml:ui/menu.rml menu_rcss:ui/menu.rcss font_medium:fonts/BarlowCondensed-Medium.ttf
                  font_semibold:fonts/BarlowCondensed-SemiBold.ttf font_bold_italic:fonts/BarlowCondensed-BoldItalic.ttf
                  flags_png:ui/flags.png flags_rcss:ui/flags.rcss platforms_png:ui/platforms.png platforms_rcss:ui/platforms.rcss
                  touch_disc_png:ui/touch-disc.png touch_ring_png:ui/touch-ring.png touch_ring_thick_png:ui/touch-ring-thick.png
                  touch_mic_png:ui/touch-mic.png
                  pad_fire_png:ui/pad-fire.png pad_logo_png:ui/pad-logo.png pad_button_png:ui/pad-button.png
                  pad_button_down_png:ui/pad-button-down.png pad_base_png:ui/pad-base.png pad_pause_png:ui/pad-pause.png
                  controller_db:controllers/gamecontrollerdb.txt)
        string(REPLACE ":" ";" parts ${entry})
        list(GET parts 0 name)
        list(GET parts 1 file)
        set(cpp ${ui_out}/${name}.cpp)
        add_custom_command(
            OUTPUT ${cpp}
            COMMAND ${CMAKE_COMMAND} -DNAME=${name} -DIN=${CMAKE_SOURCE_DIR}/assets/${file} -DOUT=${cpp}
                    -P ${CMAKE_SOURCE_DIR}/cmake/embed_file.cmake
            DEPENDS ${CMAKE_SOURCE_DIR}/assets/${file} ${CMAKE_SOURCE_DIR}/cmake/embed_file.cmake
            COMMENT "Embedding ${file}"
            VERBATIM)
        list(APPEND ui_sources ${cpp})
    endforeach()
    add_library(rmlui_sdl_gpu STATIC third_party/rmlui_sdl_gpu/RmlUi_Renderer_SDL_GPU.cpp)
    target_include_directories(rmlui_sdl_gpu SYSTEM PUBLIC third_party/rmlui_sdl_gpu)
    target_link_libraries(rmlui_sdl_gpu PUBLIC RmlUi::RmlUi SDL3::SDL3)
    if(MSVC)
        target_compile_options(rmlui_sdl_gpu PRIVATE /w)
    else()
        target_compile_options(rmlui_sdl_gpu PRIVATE -w)
    endif()
    # (Project Nayuki's QR Code generator, MIT, third_party/qrcodegen: the GitHub login page's code for a phone)
    add_library(qrcodegen STATIC third_party/qrcodegen/qrcodegen.cpp)
    target_include_directories(qrcodegen SYSTEM PUBLIC third_party/qrcodegen)
    if(MSVC)
        target_compile_options(qrcodegen PRIVATE /w)
    else()
        target_compile_options(qrcodegen PRIVATE -w)
    endif()
    add_library(m3ui src/ui/menu.cpp ${ui_sources})
    target_include_directories(m3ui PUBLIC src)
    target_link_libraries(m3ui PUBLIC SDL3::SDL3 PRIVATE rmlui_sdl_gpu RmlUi::RmlUi qrcodegen spikeout_warnings)

    add_library(m3gpu src/gpu/present.cpp src/gpu/real3d_gpu.cpp ${shader_sources})
    target_include_directories(m3gpu PUBLIC src)
    target_link_libraries(m3gpu PUBLIC SDL3::SDL3 m3runtime PRIVATE spikeout_warnings)
endif()

# frame3d: a 3D frame dump drawn by our renderers, to compare with Supermodel's (docs/frame-dump.md).
add_executable(frame3d tools/frame3d.cpp)
target_link_libraries(frame3d PRIVATE m3runtime spikeout_warnings)
if(SPIKEOUT_GPU)
    target_link_libraries(frame3d PRIVATE m3gpu)
    target_compile_definitions(frame3d PRIVATE SPIKEOUT_GPU)
endif()

# Code generated from ROM data goes here, never into the source tree.
set(SPIKEOUT_GENERATED_DIR ${CMAKE_BINARY_DIR}/generated)
file(MAKE_DIRECTORY ${SPIKEOUT_GENERATED_DIR})

# Folder with your unzipped spikeofe ROM set. When set, the build
# recompiles the boot ROM and adds a test that runs it.
set(SPIKEOUT_ROM_DIR "" CACHE PATH "Folder with the unzipped spikeofe ROM set (enables the boot ROM test)")

if(SPIKEOUT_ROM_DIR)
    # The boot ROM (fixed CROM code, run from reset).
    set(boot_rom_cpp ${SPIKEOUT_GENERATED_DIR}/boot_rom.cpp)
    add_custom_command(
        OUTPUT ${boot_rom_cpp}
        COMMAND ppcrecomp --rom ${SPIKEOUT_ROM_DIR} --segment crom --name boot_rom -o ${boot_rom_cpp}
        DEPENDS ppcrecomp
        COMMENT "Recompiling the boot ROM"
        VERBATIM)
    add_library(boot_rom STATIC ${boot_rom_cpp})
    target_link_libraries(boot_rom PUBLIC recomp_runtime PRIVATE spikeout_warnings)

    # The game: the program the boot ROM copies to RAM, split over several
    # files so they compile in parallel.
    set(game_ram_parts 8)
    set(game_ram_cpp ${SPIKEOUT_GENERATED_DIR}/game_ram.cpp)
    set(game_ram_files ${game_ram_cpp})
    math(EXPR last_part "${game_ram_parts} - 1")
    foreach(i RANGE ${last_part})
        list(APPEND game_ram_files ${SPIKEOUT_GENERATED_DIR}/game_ram_${i}.cpp)
    endforeach()
    add_custom_command(
        OUTPUT ${game_ram_files}
        COMMAND ppcrecomp --rom ${SPIKEOUT_ROM_DIR} --segment ram --scan-pointers --name game_ram
                --split ${game_ram_parts} -o ${game_ram_cpp}
        DEPENDS ppcrecomp
        COMMENT "Recompiling the game"
        VERBATIM)
    add_library(game_ram STATIC ${game_ram_files})
    # Report where FP NaNs start (Context::first_nan_pc); slows the game down.
    option(SPIKEOUT_FP_TRAP "Check every FP result of the recompiled game for NaN" OFF)
    if(SPIKEOUT_FP_TRAP)
        target_compile_definitions(game_ram PRIVATE SPIKEOUT_FP_TRAP)
    endif()
    target_link_libraries(game_ram PUBLIC recomp_runtime PRIVATE spikeout_warnings)
    if(MSVC)
        target_compile_options(game_ram PRIVATE /bigobj)
    endif()

    add_executable(boottest tools/boottest.cpp)
    target_link_libraries(boottest PRIVATE boot_rom spikeout_warnings)

    add_executable(spikebot tools/spikebot.cpp)
    target_link_libraries(spikebot PRIVATE game_ram boot_rom spikeout_warnings)

    add_executable(gamerun tools/gamerun.cpp)
    target_link_libraries(gamerun PRIVATE game_ram boot_rom m3net spikeout_warnings)
    if(WIN32)
        target_link_libraries(gamerun PRIVATE dbghelp) # (tools/player_report.hpp: GAMERUN_CRASH_DIR's minidump)
    endif()
    if(SPIKEOUT_GPU)
        target_link_libraries(gamerun PRIVATE m3gpu)
        target_compile_definitions(gamerun PRIVATE SPIKEOUT_GPU)
    else()
        target_compile_definitions(gamerun PRIVATE SPIKEOUT_NO_SDL) # (tools/player_report.hpp without SDL)
    endif()

    # The game in a window (SDL3, see above); with SPIKEOUT_GPU it draws
    # through the GPU.
    if(SPIKEOUT_FRONTEND)
        add_executable(spikeout tools/spikeout.cpp)
        target_link_libraries(spikeout PRIVATE game_ram boot_rom m3net m3install m3voice SDL3::SDL3 spikeout_warnings)
        spikeout_window_app(spikeout)
        if(SPIKEOUT_GPU)
            target_link_libraries(spikeout PRIVATE m3gpu m3ui)
            target_compile_definitions(spikeout PRIVATE SPIKEOUT_GPU)
        endif()
    endif()
endif()

# Prototype: gamerun-interp, the game run from the player's ROM by a
# pre-decoded interpreter (src/interp): no machine code made at all (for
# systems with no JIT, iOS), no recompiled code built in.
option(SPIKEOUT_INTERP "Build gamerun-interp (pre-decoded interpreter prototype)" ON)
if(SPIKEOUT_INTERP)
    add_library(spikeout_interp src/interp/interp.cpp)
    target_link_libraries(spikeout_interp PUBLIC recomp_runtime analysis PRIVATE spikeout_warnings)

    # The window with the interpreter: the iPad's app (Spikeout.app), and on a desktop the same program to try it
    # (touch controls and all) without a ROM-made build.
    if(SPIKEOUT_FRONTEND AND SPIKEOUT_GPU)
        if(SPIKEOUT_IOS)
            add_executable(spikeout-interp MACOSX_BUNDLE tools/spikeout.cpp tools/ios_files.mm)
            set(SPIKEOUT_BUNDLE_ID "io.github.tastyrepublic.spikeout" CACHE STRING "The iOS app's bundle ID")
            set(SPIKEOUT_TEAM_ID "" CACHE STRING "The Apple developer team that signs the iOS app (empty: unsigned)")
            # (the bundle's version: numbers only; a label like -alpha is left out of it)
            string(REGEX MATCH "^[0-9]+(\\.[0-9]+)*" ios_version "${SPIKEOUT_VERSION}")
            set(SPIKEOUT_IOS_BUILD "1" CACHE STRING "The iOS app's build number (each TestFlight upload a higher one)")
            set_target_properties(spikeout-interp PROPERTIES
                OUTPUT_NAME Spikeout
                MACOSX_BUNDLE_INFO_PLIST ${CMAKE_SOURCE_DIR}/assets/ios/Info.plist.in
                MACOSX_BUNDLE_GUI_IDENTIFIER ${SPIKEOUT_BUNDLE_ID}
                MACOSX_BUNDLE_BUNDLE_NAME ReSpike
                MACOSX_BUNDLE_SHORT_VERSION_STRING ${ios_version}
                MACOSX_BUNDLE_BUNDLE_VERSION ${SPIKEOUT_IOS_BUILD}
                XCODE_ATTRIBUTE_PRODUCT_BUNDLE_IDENTIFIER ${SPIKEOUT_BUNDLE_ID}
                XCODE_ATTRIBUTE_TARGETED_DEVICE_FAMILY "2" # (iPad only, for now)
                XCODE_ATTRIBUTE_IPHONEOS_DEPLOYMENT_TARGET ${CMAKE_OSX_DEPLOYMENT_TARGET}
                XCODE_ATTRIBUTE_DEVELOPMENT_TEAM "${SPIKEOUT_TEAM_ID}"
                XCODE_ATTRIBUTE_ENABLE_BITCODE NO
                XCODE_ATTRIBUTE_SKIP_INSTALL NO
                # (Xcode's own folder, not CMake's fixed one: an archive takes the dSYM only from its own, build 20 had none)
                XCODE_ATTRIBUTE_CONFIGURATION_BUILD_DIR "$(inherited)"
                XCODE_ATTRIBUTE_INSTALL_PATH "$(LOCAL_APPS_DIR)")
            # (signed by hand for TestFlight (.github/workflows/ios.yml): the App Store profile's name, set on the app
            # alone: a profile given to every target on xcodebuild's command line is refused by the static libraries)
            set(SPIKEOUT_IOS_PROFILE "" CACHE STRING "The App Store provisioning profile's name (empty: Xcode's automatic signing)")
            if(SPIKEOUT_IOS_PROFILE)
                set_target_properties(spikeout-interp PROPERTIES
                    XCODE_ATTRIBUTE_CODE_SIGN_STYLE Manual
                    XCODE_ATTRIBUTE_CODE_SIGN_IDENTITY "Apple Distribution"
                    XCODE_ATTRIBUTE_PROVISIONING_PROFILE_SPECIFIER "${SPIKEOUT_IOS_PROFILE}")
            endif()
            # (the app's icon: the owner's "SO" picture, 1024 square, in an asset catalog made here; Xcode makes the
            # sizes from it. icon-ios.png is icon.png on the plate's grey with no transparency: the App Store refuses
            # an icon with an alpha channel, and iOS rounds the corners itself)
            set(ios_assets ${CMAKE_BINARY_DIR}/ios/Assets.xcassets)
            file(MAKE_DIRECTORY ${ios_assets}/AppIcon.appiconset)
            file(WRITE ${ios_assets}/Contents.json "{\"info\":{\"author\":\"xcode\",\"version\":1}}\n")
            configure_file(${CMAKE_SOURCE_DIR}/assets/icon/icon-ios.png ${ios_assets}/AppIcon.appiconset/icon.png COPYONLY)
            file(WRITE ${ios_assets}/AppIcon.appiconset/Contents.json
                 "{\"images\":[{\"filename\":\"icon.png\",\"idiom\":\"universal\",\"platform\":\"ios\",\"size\":\"1024x1024\"}],"
                 "\"info\":{\"author\":\"xcode\",\"version\":1}}\n")
            target_sources(spikeout-interp PRIVATE ${ios_assets})
            set_source_files_properties(${ios_assets} PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
            set_target_properties(spikeout-interp PROPERTIES XCODE_ATTRIBUTE_ASSETCATALOG_COMPILER_APPICON_NAME AppIcon)
            target_link_libraries(spikeout-interp PRIVATE "-framework UIKit" "-framework UniformTypeIdentifiers")
            target_compile_options(spikeout-interp PRIVATE $<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>)
        else()
            add_executable(spikeout-interp tools/spikeout.cpp)
            spikeout_window_app(spikeout-interp)
        endif()
        target_link_libraries(spikeout-interp PRIVATE spikeout_interp m3net m3install m3voice m3gpu m3ui SDL3::SDL3 spikeout_warnings)
        target_link_libraries(spikeout-interp PRIVATE app_icon)
        target_compile_definitions(spikeout-interp PRIVATE SPIKEOUT_INTERP SPIKEOUT_GPU)
    endif()
endif()
if(SPIKEOUT_INTERP AND NOT SPIKEOUT_IOS)
    add_executable(gamerun-interp tools/gamerun.cpp)
    target_link_libraries(gamerun-interp PRIVATE spikeout_interp m3net spikeout_warnings)
    if(WIN32)
        target_link_libraries(gamerun-interp PRIVATE dbghelp) # (tools/player_report.hpp: GAMERUN_CRASH_DIR's minidump)
    endif()
    target_compile_definitions(gamerun-interp PRIVATE SPIKEOUT_INTERP)
    if(SPIKEOUT_GPU)
        target_link_libraries(gamerun-interp PRIVATE m3gpu)
        target_compile_definitions(gamerun-interp PRIVATE SPIKEOUT_GPU)
    else()
        target_compile_definitions(gamerun-interp PRIVATE SPIKEOUT_NO_SDL) # (tools/player_report.hpp without SDL)
    endif()
endif()

# Prototype (off by default): gamerun-jit, the game translated from the
# player's ROM at start with LLVM (src/jit), no recompiled code built in.
# LLVM: a pinned release built once with this compiler (cmake/llvm.cmake), the
# same on every system; SPIKEOUT_LLVM_SYSTEM=ON uses one found on the system
# instead (LLVM_DIR).
option(SPIKEOUT_LLVM_JIT "Build gamerun-jit (LLVM JIT prototype)" OFF)
if(SPIKEOUT_LLVM_JIT)
    option(SPIKEOUT_LLVM_SYSTEM "Use an LLVM found on the system (LLVM_DIR) instead of building the pinned one" OFF)
    if(NOT SPIKEOUT_LLVM_SYSTEM)
        include(cmake/llvm.cmake)
        spikeout_llvm(LLVM_DIR)
    endif()
    find_package(LLVM REQUIRED CONFIG)
    message(STATUS "LLVM ${LLVM_PACKAGE_VERSION} from ${LLVM_DIR}")
    add_library(spikeout_jit src/jit/ppc_ir.cpp src/jit/jit.cpp)
    target_include_directories(spikeout_jit SYSTEM PRIVATE ${LLVM_INCLUDE_DIRS})
    separate_arguments(llvm_definitions NATIVE_COMMAND ${LLVM_DEFINITIONS})
    target_compile_definitions(spikeout_jit PRIVATE ${llvm_definitions})
    option(SPIKEOUT_LLVM_SHARED "Link LLVM's shared library instead of its static components" OFF)
    if(SPIKEOUT_LLVM_SHARED)
        set(llvm_libs LLVM)
    else()
        llvm_map_components_to_libnames(llvm_libs orcjit passes native)
    endif()
    target_link_libraries(spikeout_jit PUBLIC recomp_runtime analysis PRIVATE ${llvm_libs} spikeout_warnings)
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        # (LLVM 18's headers include <ciso646>, which GCC 15+ warns about with #warning)
        target_compile_options(spikeout_jit PRIVATE -Wno-cpp)
        # (and GCC 13 at -O3 sees "maybe uninitialized" inside LLVM 18's unique_function, a false alarm in its headers)
        target_compile_options(spikeout_jit PRIVATE -Wno-maybe-uninitialized)
    endif()

    add_executable(gamerun-jit tools/gamerun.cpp)
    target_link_libraries(gamerun-jit PRIVATE spikeout_jit m3net spikeout_warnings)
    if(WIN32)
        target_link_libraries(gamerun-jit PRIVATE dbghelp) # (tools/player_report.hpp: GAMERUN_CRASH_DIR's minidump)
    endif()
    target_compile_definitions(gamerun-jit PRIVATE SPIKEOUT_JIT)
    if(SPIKEOUT_GPU)
        target_link_libraries(gamerun-jit PRIVATE m3gpu)
        target_compile_definitions(gamerun-jit PRIVATE SPIKEOUT_GPU)
    else()
        target_compile_definitions(gamerun-jit PRIVATE SPIKEOUT_NO_SDL) # (tools/player_report.hpp without SDL)
    endif()

    # The window with the JIT: the game translated behind a "preparing the
    # game" screen on its first start, from the ROM set chosen in the window.
    if(SPIKEOUT_FRONTEND)
        add_executable(spikeout-jit tools/spikeout.cpp)
        target_link_libraries(spikeout-jit PRIVATE spikeout_jit m3net m3install m3voice SDL3::SDL3 spikeout_warnings)
        spikeout_window_app(spikeout-jit)
        target_compile_definitions(spikeout-jit PRIVATE SPIKEOUT_JIT)
        if(SPIKEOUT_GPU)
            target_link_libraries(spikeout-jit PRIVATE m3gpu m3ui)
            target_compile_definitions(spikeout-jit PRIVATE SPIKEOUT_GPU)
        endif()
    endif()
endif()

if(SPIKEOUT_BUILD_TESTS)
    enable_testing()
    add_executable(spikeout_tests
        tests/test_main.cpp
        tests/test_ppc.cpp
        tests/test_runtime.cpp
        tests/test_analysis.cpp
        tests/test_devices.cpp
        tests/test_net.cpp
        tests/test_voice_link.cpp
        tests/test_voice_engine.cpp
        tests/test_snapshots.cpp
        tests/test_state_load.cpp
        tests/test_delay.cpp
        tests/test_rollback_end.cpp
        tests/test_install.cpp
        tests/test_reports.cpp)
    target_link_libraries(spikeout_tests PRIVATE analysis m3runtime m3net m3install m3voice spikeout_warnings)
    if(SPIKEOUT_GPU)
        target_sources(spikeout_tests PRIVATE tests/test_gpu.cpp)
        target_link_libraries(spikeout_tests PRIVATE m3gpu)
    endif()
    add_test(NAME spikeout_tests COMMAND spikeout_tests)

    # Lifter tests: a small test program is lifted at build time and run.
    add_library(lifter_test_program STATIC tests/lifter/program.cpp)
    target_include_directories(lifter_test_program PUBLIC tests)
    target_link_libraries(lifter_test_program PRIVATE spikeout_warnings)

    add_executable(gen_lifter_tests tests/lifter/gen_lifter_tests.cpp)
    target_link_libraries(gen_lifter_tests PRIVATE lifter_test_program recomp_lifter spikeout_warnings)

    set(lifter_test_cpp ${SPIKEOUT_GENERATED_DIR}/lifter_test.cpp)
    add_custom_command(
        OUTPUT ${lifter_test_cpp}
        COMMAND gen_lifter_tests ${lifter_test_cpp}
        DEPENDS gen_lifter_tests
        COMMENT "Lifting the lifter test program"
        VERBATIM)
    add_executable(lifter_tests tests/test_main.cpp tests/test_enemy_slots.cpp tests/lifter/lifter_tests.cpp ${lifter_test_cpp})
    target_include_directories(lifter_tests PRIVATE tests)
    target_link_libraries(lifter_tests PRIVATE lifter_test_program recomp_runtime spikeout_warnings)
    add_test(NAME lifter_tests COMMAND lifter_tests)

    if(SPIKEOUT_ROM_DIR)
        add_test(NAME boot_rom COMMAND boottest ${SPIKEOUT_ROM_DIR})
    endif()
endif()

# input-lag (Windows): a virtual pad's button to the screen, in any program's
# window (tools/input-lag/README.md). Off by default: it fetches ViGEmClient.
option(SPIKEOUT_INPUT_LAG "Build the input-lag test tool (Windows)" OFF)
if(SPIKEOUT_INPUT_LAG AND WIN32)
    add_subdirectory(tools/input-lag)
endif()
