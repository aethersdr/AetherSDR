cmake_minimum_required(VERSION 3.25)

# CMake 3.29+ can safely de-duplicate libraries for linkers that support it.
# This avoids duplicate-library warnings from Apple's linker while preserving
# compatibility with the project's CMake 3.25 minimum.
if(POLICY CMP0156)
    cmake_policy(SET CMP0156 NEW)
endif()

project(AetherSDR VERSION 26.12.4 LANGUAGES C CXX)

# Source builds require the current GCC (maintainer ruling, 2026-12-13): the
# compiler CI and the release AppImages build with. An older GCC fails here,
# with the way out, rather than hundreds of lines into the build: GCC 11 cannot
# use std::vector in a constant expression, which is how v26.12.3's x86_64
# AppImage failed (#7864). The prebuilt AppImage still runs on Ubuntu 22.04; it
# carries GCC 16's C++ runtime (packaging/linux/AppRun).
set(AETHER_MIN_GCC 16)
foreach(_aether_lang IN ITEMS C CXX)
    if(CMAKE_${_aether_lang}_COMPILER_ID STREQUAL "GNU"
       AND CMAKE_${_aether_lang}_COMPILER_VERSION VERSION_LESS AETHER_MIN_GCC)
        message(FATAL_ERROR
            "GCC ${CMAKE_${_aether_lang}_COMPILER_VERSION} found "
            "(${CMAKE_${_aether_lang}_COMPILER}), but AetherSDR requires GCC "
            "${AETHER_MIN_GCC} or newer to build from source.\n"
            "Install GCC ${AETHER_MIN_GCC}, then configure a new build directory with it:\n"
            "    cmake -B build -G Ninja -DCMAKE_C_COMPILER=gcc-${AETHER_MIN_GCC} "
            "-DCMAKE_CXX_COMPILER=g++-${AETHER_MIN_GCC}\n"
            "(an existing build directory keeps the compiler it was configured with). "
            "docs/BUILDING.md#compiler-gcc-16 says where to get it on each distribution. "
            "The prebuilt AppImage does not need it.")
    endif()
endforeach()

# Clang on Linux is held to the current release the same way. AppleClang (its
# own compiler ID) and clang-cl on Windows are not affected.
set(AETHER_MIN_CLANG 23)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    foreach(_aether_lang IN ITEMS C CXX)
        if(CMAKE_${_aether_lang}_COMPILER_ID STREQUAL "Clang"
           AND CMAKE_${_aether_lang}_COMPILER_VERSION VERSION_LESS AETHER_MIN_CLANG)
            message(FATAL_ERROR
                "Clang ${CMAKE_${_aether_lang}_COMPILER_VERSION} found "
                "(${CMAKE_${_aether_lang}_COMPILER}), but AetherSDR requires Clang "
                "${AETHER_MIN_CLANG} or newer on Linux, or GCC ${AETHER_MIN_GCC}. "
                "docs/BUILDING.md#compiler-gcc-16 says where to get GCC ${AETHER_MIN_GCC}.")
        endif()
    endforeach()
endif()

# The compiler is half of it: GCC 11's libstdc++ is what could not build a
# std::vector constant expression (#7864), and Clang on Linux compiles against
# the system's libstdc++ unless told otherwise. So whichever compiler it is, a
# libstdc++ older than GCC ${AETHER_MIN_GCC}'s is refused too. The probe reads
# _GLIBCXX_RELEASE out of a compiled object, so CMAKE_CXX_FLAGS (-stdlib=,
# --gcc-install-dir=) count, and it never runs anything. Other standard
# libraries (libc++, MSVC's) are not checked here.
set(_aether_stdlib_probe [=[
#include <cstddef>
#define AETHER_STR2(x) #x
#define AETHER_STR(x) AETHER_STR2(x)
#if defined(__GLIBCXX__) && defined(_GLIBCXX_RELEASE)
const char aether_stdlib[] = "AETHER_LIBSTDCXX_RELEASE=" AETHER_STR(_GLIBCXX_RELEASE);
#elif defined(__GLIBCXX__)
const char aether_stdlib[] = "AETHER_LIBSTDCXX_RELEASE=0";
#else
const char aether_stdlib[] = "AETHER_LIBSTDCXX_RELEASE=other";
#endif
int aether_stdlib_probe(int i) { return aether_stdlib[i]; }
]=])
set(_aether_try_type "${CMAKE_TRY_COMPILE_TARGET_TYPE}")
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
set(_aether_stdlib_object "${CMAKE_BINARY_DIR}/CMakeFiles/aether_stdlib_probe.a")
try_compile(_aether_stdlib_built
    SOURCE_FROM_CONTENT aether_stdlib_probe.cpp "${_aether_stdlib_probe}"
    NO_CACHE
    CXX_STANDARD 20
    COPY_FILE "${_aether_stdlib_object}"
    OUTPUT_VARIABLE _aether_stdlib_log)
set(CMAKE_TRY_COMPILE_TARGET_TYPE "${_aether_try_type}")
if(NOT _aether_stdlib_built)
    message(FATAL_ERROR "Could not compile a probe of the C++ standard library:\n${_aether_stdlib_log}")
endif()
file(STRINGS "${_aether_stdlib_object}" _aether_stdlib_line
    REGEX "AETHER_LIBSTDCXX_RELEASE=[0-9a-z]+" LIMIT_COUNT 1)
string(REGEX MATCH "AETHER_LIBSTDCXX_RELEASE=([0-9a-z]+)" _aether_stdlib_match "${_aether_stdlib_line}")
set(AETHER_LIBSTDCXX_RELEASE "${CMAKE_MATCH_1}")
if(AETHER_LIBSTDCXX_RELEASE MATCHES "^[0-9]+$" AND AETHER_LIBSTDCXX_RELEASE LESS AETHER_MIN_GCC)
    message(FATAL_ERROR
        "The C++ standard library is libstdc++ from GCC ${AETHER_LIBSTDCXX_RELEASE} "
        "(_GLIBCXX_RELEASE), but AetherSDR requires GCC ${AETHER_MIN_GCC}'s or newer. "
        "Clang uses the newest GCC installation it finds (`clang++ -v` names it); "
        "install GCC ${AETHER_MIN_GCC} (docs/BUILDING.md#compiler-gcc-16), or point Clang "
        "at one with -DCMAKE_CXX_FLAGS=--gcc-install-dir=<dir>, in a new build directory.")
elseif(NOT AETHER_LIBSTDCXX_RELEASE)
    message(WARNING "The C++ standard library probe compiled, but its result was not found in "
                    "${_aether_stdlib_object}; the libstdc++ version is not checked.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)

# Libraries options — opt-in system-package replacements for vendored
# dependencies.  For dependencies enabled in a build, these stay off by
# default so CI, releases, and contributor laptops use the bundled,
# version-pinned third_party/ snapshots.  Distro packagers turn these ON to
# match their dynamic-linking policy.

option(USE_SYSTEM_ZLIB         "Use system zlib"         OFF)
option(USE_SYSTEM_MSPACK       "Use system libmspack"    OFF)
option(USE_SYSTEM_LIBMOSQUITTO "Use system libmosquitto" OFF)
option(USE_SYSTEM_RTMIDI       "Use system RtMidi"       OFF)
option(USE_SYSTEM_LIBWHISPER   "Use system libwhisper"   OFF)
option(USE_SYSTEM_SQLITE       "Use system sqlite3"      OFF)
option(USE_SYSTEM_LIBZSTD      "Use system libzstd"      OFF)

# Build features options

option(REQUIRE_SERIALPORT "Fail if Qt6 SerialPort is not found (use for release builds)" OFF)
option(REQUIRE_KEYCHAIN "Fail if Qt6Keychain is not found (use for release builds)" OFF)
# ASR release guards: these features auto-detect and silently compile out if the
# toolchain/lib is missing, so a release could ship them off unnoticed. Setting
# these makes a missing dependency a hard configure error (use in release CI).
option(REQUIRE_ASR_ONNX "Fail if ONNX Runtime is not found (Silero VAD + speaker labeling + signal classifier; use for release builds)" OFF)
option(REQUIRE_ASR_GPU "Fail if no ASR GPU backend (Vulkan/Metal) is enabled (use for release builds)" OFF)
option(REQUIRE_ASR_SHERPA "Fail if sherpa-onnx is not found (non-whisper ASR backend; use for release builds)" OFF)
option(ENABLE_DSTAR "Build the local D-STAR waveform helper (vendored smartsdr-dsp/ThumbDV)" ON)
option(ENABLE_DATA2G "Build the Data2G HF data modem core (vendored, receive-only monitor; RFC #7159)" ON)
# RADE V2 as an in-process Flex waveform (docs/architecture/rade-v2-waveform-design.md).
# OFF builds without RADE, and with the system Opus instead of the vendored one.
option(ENABLE_RADE_V2 "Build the RADE V2 codec and offer RAD2 on radios that host client waveforms" ON)
# Bench WAV taps along the RAD2 chain (src/core/RadeV2Tap.h). Options rather
# than raw -D flags because a hand-passed compile definition is easy to miss and
# fails SILENTLY: you get a perfectly normal binary that taps nothing, and the
# only symptom is an empty output directory after a transmission you cannot
# repeat. That happened once already.
option(ENABLE_RADE_V2_TAP    "Bench WAV taps on the RAD2 TRANSMIT chain (tx1-tx5)" OFF)
option(ENABLE_RADE_V2_TAP_RX "Bench WAV taps on the RAD2 RECEIVE chain (rx1-rx4). Separate from the TX set: RX is the direction that accumulates without a natural end" OFF)
set(RADE_V2_TAP_DIR "" CACHE STRING "Where RAD2 tap WAVs are written (default: the process working directory; also overridable at run time with AETHER_RADE_V2_TAP_DIR)")
option(AETHER_GPU_SPECTRUM "Enable QRhi GPU spectrum rendering" ON)
option(ENABLE_SPECBLEACH "Enable NR4 spectral bleach noise reduction" ON)
option(ENABLE_DFNR "Enable DFNR DeepFilterNet3 noise reduction" ON)
# ON by default (like the other NR engines) so the pre-compiled release images
# all ship BNR — the runtime is download-on-demand, so this only compiles a small
# dlopen wrapper (no NVIDIA SDK at build time). Compiled on Linux/Windows only
# (see the platform gate below; macOS has no AFX runtime and uses DFNR). Pass
# -DENABLE_NVIDIA_AFX=OFF to opt out.
option(ENABLE_NVIDIA_AFX "Enable the NVIDIA Maxine AFX GPU denoiser (BNR; runtime-loaded, download-on-demand; NVIDIA RTX/GeForce, Linux/Windows)" ON)
# ON by default so release images ship ASR. Weights are NOT bundled — they are
# downloaded on first enable (RFC #4333), so this only compiles the vendored
# whisper.cpp/ggml CPU engine. GPU/Metal backends are trimmed for now (Phase 1
# is CPU-only); see third_party/whisper.cpp/AETHER_VENDORING.md. Opt out with
# -DENABLE_ASR=OFF.
option(ENABLE_ASR "Enable on-device speech-to-text (ASR) via vendored whisper.cpp" ON)
# Windows-only fallback: consume prebuilt whisper/ggml/ggml-vulkan static libs
# from the whisper-gpu-<ver> release asset instead of compiling from source.
# The Windows installer workflow compiles the vendored tree (with the /O1
# override below, the whole whisper target is 2-3 min on a stock 4-core
# windows-latest runner; measured 2026-09-21, run 35660187303, and
# 2026-07-22, runs 29904473886 and 29924632118). The pinned pack predates the
# vendored tree's local patches
# (third_party/whisper.cpp/AETHERSDR-PATCHES.md), so turning this ON ships
# those patches only once the pack is rebuilt and re-pinned. Leave OFF.
option(ASR_USE_PREBUILT_WHISPER_GPU
    "Windows fallback: consume the prebuilt whisper-gpu asset instead of building from source" OFF)
option(ENABLE_MQTT "Enable MQTT client support" ON)

# ── Sanitizers: ONE tree-wide switch ─────────────────────────────────────────
# Applied through add_compile_options/add_link_options so it reaches EVERY
# target defined below — the app shell, aethercore, the vendored C, and all
# ~340 test targets — rather than a hand-picked few.
#
# It replaces an unconditional `$<$<CONFIG:Debug>:-fsanitize=address>` that sat
# on four app-shell targets, which was wrong three ways (#5406, #4833, #4360):
#
#   - Every plain Debug build was an ASan build whether the developer asked for
#     one or not.
#   - It instrumented those four targets but NOT the ~124 test targets that
#     link aethercore, so a Debug build failed to link on undefined `__asan_*`
#     symbols (#4833).
#   - `-fsanitize=address` cannot coexist with `-fsanitize=thread`, so any
#     Debug + TSan configuration broke at link. That exact collision took the
#     weekly TSan lane out for five weeks in July (#4360, `ef227cf1`), and the
#     lane survives today only because it builds RelWithDebInfo.
#
# The weekly lane (.github/workflows/sanitizers.yml) does NOT use this option:
# it injects flags through CFLAGS/CXXFLAGS/LDFLAGS, which is exactly why the
# hardcode could be removed without touching the workflow. This switch is for
# local builds and for anyone reproducing a lane finding.
#
# Known limit, shared with the lane: add_compile_options does not reach an
# ExternalProject child (vendored Opus). Those read CFLAGS from the
# environment, which is how sanitizers.yml instruments them.
set(AETHERSDR_SANITIZER "none" CACHE STRING
    "Sanitizer applied to the whole tree: none|address|undefined|address,undefined|thread")
set_property(CACHE AETHERSDR_SANITIZER PROPERTY STRINGS
             none address undefined "address,undefined" thread)

if(NOT AETHERSDR_SANITIZER STREQUAL "none")
    # NOTE: CMake sets MSVC true for clang-cl as well as cl.exe, because
    # clang-cl simulates the MSVC driver. Refusing both is deliberate: this
    # block emits only the GNU `-fsanitize=` spelling, and clang-cl wants
    # `/fsanitize=`, so letting it through would fail later with a worse
    # message. The wording names clang-cl so someone already using Clang does
    # not read this as a condition they have satisfied (#5419 review).
    if(MSVC)
        message(FATAL_ERROR
            "AETHERSDR_SANITIZER=${AETHERSDR_SANITIZER} is not supported with the "
            "MSVC driver, which includes clang-cl — those need the /fsanitize= "
            "spelling, and this option emits the GNU -fsanitize= form. Use a "
            "GNU-driver GCC or Clang build.")
    endif()
    string(REPLACE "," ";" _aether_san_list "${AETHERSDR_SANITIZER}")
    foreach(_aether_san IN LISTS _aether_san_list)
        if(NOT _aether_san MATCHES "^(address|undefined|thread)$")
            message(FATAL_ERROR
                "AETHERSDR_SANITIZER: unknown sanitizer '${_aether_san}'. "
                "Valid: none, address, undefined, address,undefined, thread.")
        endif()
    endforeach()
    # The #4360 collision, refused at configure time rather than at link.
    if("address" IN_LIST _aether_san_list AND "thread" IN_LIST _aether_san_list)
        message(FATAL_ERROR
            "AETHERSDR_SANITIZER: address and thread cannot be combined — they "
            "instrument the same memory accesses incompatibly. This is the "
            "collision that broke the TSan lane in #4360; configure one or the "
            "other.")
    endif()
    # -g3 and -fno-omit-frame-pointer are applied to EVERY configuration here,
    # not just Debug, and that is deliberate: a sanitizer report without symbols
    # and frame pointers is a stack of addresses, which is worth roughly
    # nothing. The consequence to know about is that
    # `-DAETHERSDR_SANITIZER=address -DCMAKE_BUILD_TYPE=Release` gives you a
    # Release build carrying full debug info — surprising if you reached for
    # Release to keep the build small (#5419 review). Reaching for a sanitizer
    # at all says you want the report legible; the plain Debug flags at the
    # bottom of this file stay $<CONFIG:Debug>-scoped and are unaffected.
    add_compile_options(-fsanitize=${AETHERSDR_SANITIZER} -fno-omit-frame-pointer -g3)
    add_link_options(-fsanitize=${AETHERSDR_SANITIZER})
    message(STATUS "AetherSDR: sanitizer = ${AETHERSDR_SANITIZER} (whole tree)")
    unset(_aether_san_list)
endif()
# Build libaethercore as one shared library instead of a static archive. The
# ~250 test executables that link the core each absorb a full static copy
# (~200 MB in a Debug ASan build), which exhausts a hosted runner's disk;
# shared, they average ~13 MB. For the sanitizer lanes, the Linux CI and
# full-suite builds, and local review builds; never for releases: the shipped
# app links the core statically.
option(AETHER_SHARED_CORE "Build libaethercore as a shared library (CI, sanitizer and review builds only)" OFF)
if(AETHER_SHARED_CORE)
    if(WIN32)
        message(FATAL_ERROR "AETHER_SHARED_CORE is not supported on Windows")
    endif()
    # Vendored static libraries end up inside the shared core, and their
    # symbols do not reach its consumers (PRIVATE dependency, hidden
    # visibility). A test goes through core/dsp/WdspChannel.h: linking
    # aether_wdsp instead would give it a second WDSP the core never touches.
    # tools/check_wdsp_test_links.py enforces that.
    set(_aether_core_library_type SHARED)
    message(STATUS "AetherSDR: libaethercore built SHARED (AETHER_SHARED_CORE)")
else()
    set(_aether_core_library_type STATIC)
endif()
# A static and a shared build compile every file with the same flags, so ccache
# can reuse the objects of one in the other; tools/check_shared_core_flags.py
# enforces that. A static Release build keeps the compiler's default: it is what
# ships, and GCC inlines less under -fPIC.
if(AETHER_SHARED_CORE OR NOT CMAKE_BUILD_TYPE STREQUAL "Release")
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)
endif()
option(ENABLE_RTL "Enable the experimental receive-only RTL-SDR backend" ON)
option(REQUIRE_RTL "Fail configuration unless the RTL backend and float FFTW are available" OFF)
# Lets AETHER_FIRMWARE_CATALOG and AETHER_FIRMWARE_TRUST_KEYS replace the
# firmware catalog and add firmware-signing keys, for testing a publisher's own
# builds. Off by default and never for release: a release build installs only
# firmware from aethersdr.com signed by a key built into it.
option(AETHER_FIRMWARE_DEV_OVERRIDES
       "Honor the AETHER_FIRMWARE_CATALOG and AETHER_FIRMWARE_TRUST_KEYS environment overrides (testing only)"
       OFF)
# Lets AETHER_UPDATE_MANIFEST_URL, AETHER_UPDATE_TRUST_KEYS,
# AETHER_UPDATE_DOWNLOAD_BASE and AETHER_UPDATE_PRETEND_VERSION point the
# in-app updater at a test release, for trying an update end to end before
# there is a release to update to. Off by default and never for release.
option(AETHER_UPDATE_DEV_OVERRIDES
       "Honor the AETHER_UPDATE_* environment overrides of the in-app updater (testing only)"
       OFF)
option(MQTT_TLS "Enable MQTT TLS via OpenSSL (disable for AppImage)" ON)
option(LOWER_CASE_BINARY_NAME "Make the output binary lower case. Only affects Linux" OFF)
if(WIN32)
    set(AETHER_EMBED_DFNR_MODEL_DEFAULT ON)
else()
    set(AETHER_EMBED_DFNR_MODEL_DEFAULT OFF)
endif()
option(AETHER_EMBED_DFNR_MODEL
       "Embed the DFNR model payload into application resources instead of deploying a loose archive"
       ${AETHER_EMBED_DFNR_MODEL_DEFAULT})

# macOS: ensure Homebrew lib/include paths are in the search path
# (universal builds with CMAKE_OSX_ARCHITECTURES may not search /opt/homebrew by default)
if(APPLE)
    execute_process(COMMAND brew --prefix OUTPUT_VARIABLE HOMEBREW_PREFIX OUTPUT_STRIP_TRAILING_WHITESPACE)
    if(HOMEBREW_PREFIX)
        link_directories("${HOMEBREW_PREFIX}/lib")
        # SYSTEM is load-bearing, not cosmetic. A plain include_directories()
        # here is directory-scoped at the TOP level, so it is inherited by every
        # add_subdirectory() and initialises every target's INCLUDE_DIRECTORIES
        # ahead of whatever that target adds for itself -- which means
        # /opt/homebrew/include outranks every vendored include dir in the tree.
        # Any Homebrew formula whose headers share a basename with a vendored one
        # then silently wins, reversing the choice USE_SYSTEM_* made in CMake:
        # ggml.h and whisper.h are both shadowed on the affected setup.
        # SYSTEM emits -isystem, which the compiler searches AFTER all -I paths,
        # so Homebrew stays findable and stops taking precedence.
        include_directories(SYSTEM "${HOMEBREW_PREFIX}/include")
    endif()
endif()

# Build type
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

# RelWithDebInfo uses -g1 on GCC/Clang: line tables and function names, so
# backtraces and core dumps still symbolize, without the full DWARF that made
# test binaries 100-400 MB each (#6214). Only CMake's untouched default is
# replaced, and only while CFLAGS/CXXFLAGS (or CMAKE_<LANG>_FLAGS) set no debug
# level of their own: the TSan lane injects -g3, which RelWithDebInfo's flags
# would otherwise override. The value is cached, so _AETHER_<LANG>_RWD_G1
# records that this block wrote it; when a later reconfigure adds a -g, the
# block puts CMake's default back rather than leave its -g1 overriding it. An
# explicit -DCMAKE_<LANG>_FLAGS_RELWITHDEBINFO wins, MSVC's /Zi flags never
# match, and Release builds are unaffected. For locals and types in a
# debugger, build Debug.
set(_aether_rwd_cmake "-O2 -g -DNDEBUG")
set(_aether_rwd_g1 "-O2 -g1 -DNDEBUG")
foreach(_lang C CXX)
    if(NOT CMAKE_${_lang}_COMPILER_ID MATCHES "GNU|Clang")
        continue()
    endif()
    set(_rwd CMAKE_${_lang}_FLAGS_RELWITHDEBINFO)
    if(NOT "${${_rwd}}" STREQUAL "${_aether_rwd_g1}")
        # Someone else set the value since; it is theirs now.
        set(_AETHER_${_lang}_RWD_G1 OFF CACHE INTERNAL "")
    endif()
    if(CMAKE_${_lang}_FLAGS MATCHES "(^|[ \t])-g")
        if(_AETHER_${_lang}_RWD_G1)
            set(${_rwd} "${_aether_rwd_cmake}" CACHE STRING
                "Flags used by the compiler during RELWITHDEBINFO builds." FORCE)
            set(_AETHER_${_lang}_RWD_G1 OFF CACHE INTERNAL "")
        endif()
    elseif("${${_rwd}}" STREQUAL "${_aether_rwd_cmake}")
        set(${_rwd} "${_aether_rwd_g1}" CACHE STRING
            "Flags used by the compiler during RELWITHDEBINFO builds." FORCE)
        set(_AETHER_${_lang}_RWD_G1 ON CACHE INTERNAL "")
    endif()
endforeach()
unset(_aether_rwd_cmake)
unset(_aether_rwd_g1)
unset(_rwd)

# Qt6 components
# Qt 6.12 minimum: the same Qt every release artifact and every CI leg builds
# against (#5487). A source build no longer depends on what a distro happens to
# package — scripts/setup/setup-qt.{sh,ps1} install exactly this Qt in one
# command, and cmake/AetherQtPin.cmake finds it with no flags. A distro or
# Qt-installer Qt that is 6.12 or newer still works. The floor is
# QT_SOURCE_FLOOR in cmake/qt-pin.env; tools/check_qt_pin.py fails Static
# Checks if this file disagrees with it.
#
# One version, so no API needs a QT_VERSION guard for an older Qt, and no CI
# job has to compile the tree against a second Qt to keep such guards honest.
#
# Probe QUIET first so a below-floor Qt gets an actionable error instead of
# CMake's bare "the version found is not compatible", which names neither the
# floor as a project decision nor the way out. A distro Qt below 6.12 is the
# common case (Debian Trixie 6.8, Ubuntu 24.04 6.4, Arch and Debian sid 6.11 at
# the time of writing), and those builders have the least context for it, so
# both failure modes name the one command that fixes them.
include(cmake/AetherQtPin.cmake)
find_package(Qt6 QUIET COMPONENTS Core)
if(WIN32)
    set(_aether_qt_setup "powershell -File scripts\\setup\\setup-qt.ps1")
else()
    set(_aether_qt_setup "scripts/setup/setup-qt.sh")
endif()
set(_aether_qt_way_out
    "Install the release Qt (${AETHER_QT_PIN_VERSION}) with one command, then re-run cmake:\n"
    "    ${_aether_qt_setup}\n"
    "(or configure with -DAETHER_FETCH_QT=ON to have cmake run it). "
    "See docs/BUILDING.md for what it checks and where it installs.")
if(Qt6_FOUND AND Qt6_VERSION VERSION_LESS 6.12)
    message(FATAL_ERROR
        "Qt ${Qt6_VERSION} found, but AetherSDR requires Qt 6.12 or newer — "
        "the Qt every release is built against.\n"
        ${_aether_qt_way_out})
elseif(NOT Qt6_FOUND)
    message(FATAL_ERROR
        "No Qt 6 found. AetherSDR requires Qt 6.12 or newer.\n"
        ${_aether_qt_way_out})
endif()

find_package(Qt6 6.12 REQUIRED COMPONENTS
    Core
    Concurrent
    Widgets
    OpenGL
    OpenGLWidgets
    Network
    Multimedia
    Test
)
# zlib is bundled under third_party/zlib (1.3.1) for parity with the
# libmosquitto bundling pattern (#699) and per the constitution's
# Technology Constraint preferring bundled libraries over package
# managers.  The vcpkg dependency on Windows + system-zlib on Linux/macOS
# is gone — single source-of-truth across all platforms. (#2651)
set(ZLIB_BUILD_EXAMPLES OFF CACHE BOOL "Disable zlib examples" FORCE)
set(SKIP_INSTALL_ALL ON CACHE BOOL "Don't install zlib" FORCE)

if (USE_SYSTEM_ZLIB)
    find_package(PkgConfig REQUIRED)
    if(PkgConfig_FOUND)
        pkg_check_modules(zlib REQUIRED IMPORTED_TARGET zlib)
    endif()
else()
    add_subdirectory(third_party/zlib EXCLUDE_FROM_ALL)
endif()

# Note: on Windows the SerialPortController uses raw Win32 WaitCommEvent for
# DSR/CTS edge detection (FTDI VCP drivers don't refresh
# GetCommModemStatus outside a WaitCommEvent completion).  Qt6::SerialPort
# is still useful on Linux/macOS for pin polling, so the find_package call
# stays platform-agnostic.
if(REQUIRE_SERIALPORT)
    find_package(Qt6 REQUIRED COMPONENTS SerialPort)
else()
    find_package(Qt6 QUIET COMPONENTS SerialPort)
endif()
if(Qt6SerialPort_FOUND)
    message(STATUS "Qt6::SerialPort found — serial PTT/CW support enabled")
else()
    message(STATUS "Qt6::SerialPort not found — serial PTT/CW support disabled")
endif()
find_package(Qt6 QUIET COMPONENTS WebSockets)
if(Qt6WebSockets_FOUND)
    message(STATUS "Qt6::WebSockets found — FreeDV Reporter spot source enabled")
else()
    message(STATUS "Qt6::WebSockets not found — FreeDV Reporter spot source disabled")
endif()
if(UNIX AND NOT APPLE)
    find_package(Qt6 QUIET COMPONENTS DBus)
    if(Qt6DBus_FOUND)
        message(STATUS "Qt6::DBus found — sleep inhibition via D-Bus enabled")
    else()
        message(STATUS "Qt6::DBus not found — sleep inhibition disabled on Linux")
    endif()
endif()
# qtkeychain may be staged into third_party/ by scripts/setup/setup-qtkeychain.*
# (Windows + Linux AppImage release builds build it from source there). Prepend
# so find_package resolves it before any system install. This EXISTS-guarded
# prepend supersedes the earlier WIN32-only one (#3634): Windows stages into the
# same dir, so the general form covers both platforms.
if(EXISTS "${CMAKE_SOURCE_DIR}/third_party/qtkeychain")
    list(PREPEND CMAKE_PREFIX_PATH "${CMAKE_SOURCE_DIR}/third_party/qtkeychain")
endif()
# REQUIRE_KEYCHAIN makes a missing Qt6Keychain a hard build failure rather than
# a silent compile-out of SmartLink credential persistence — release/packaged
# builds set it so an artifact can never ship without working persistence (#3639).
if(REQUIRE_KEYCHAIN)
    find_package(Qt6Keychain REQUIRED)
else()
    find_package(Qt6Keychain QUIET)
endif()
if(Qt6Keychain_FOUND)
    message(STATUS "Qt6Keychain found — credential persistence enabled")
else()
    message(STATUS "Qt6Keychain not found — credential persistence disabled")
endif()

# PortAudio (optional fallback for audio; on Windows it is the CW sidetone's
# callback-model path — without it the sidetone runs on the push-model
# QAudioSink and the WASAPI-preference logic from #3193 never compiles, #5200)
# Windows: run scripts/setup/setup-portaudio.ps1 first to build the static lib
# Linux:   apt install portaudio19-dev
# macOS:   brew install portaudio
if(WIN32)
    set(PORTAUDIO_ROOT "${CMAKE_SOURCE_DIR}/third_party/portaudio")
    # Check BOTH artefacts the link below depends on. Testing only the header
    # let a half-populated third_party/portaudio (interrupted setup run, cache
    # restored without lib/) configure as "found", satisfy the CI assert, and
    # then die at link. setup-portaudio.ps1's own early-exit guard tests the
    # .lib, so this keeps the two in agreement. (#5200)
    if(EXISTS "${PORTAUDIO_ROOT}/include/portaudio.h"
       AND EXISTS "${PORTAUDIO_ROOT}/lib/portaudio_static_x64.lib")
        set(PORTAUDIO_FOUND TRUE)
        set(PORTAUDIO_INCLUDE_DIRS "${PORTAUDIO_ROOT}/include")
        # Static lib, so its host-API system dependencies must be named here
        # (matches INTERFACE_LINK_LIBRARIES of PortAudio's own CMake export).
        set(PORTAUDIO_LIBRARIES
            "${PORTAUDIO_ROOT}/lib/portaudio_static_x64.lib"
            winmm dsound ole32 uuid setupapi)
        # CI greps configure output for this exact line — a soft-optional
        # dependency that vanishes must fail the gate, not silently skip
        # compiling the sink (same rule as the GPU-spectrum assert).
        message(STATUS "PortAudio (third_party) found — CW sidetone callback sink enabled")
    else()
        # Soft-optional (build proceeds), but VISIBLY: without this the
        # sidetone silently lands on the push-model QAudioSink path.
        message(WARNING "PortAudio not found — run scripts/setup/setup-portaudio.ps1; "
                        "the CW sidetone will use the push-model QAudioSink")
    endif()
else()
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(PORTAUDIO portaudio-2.0)
        if(PORTAUDIO_FOUND)
            # Preserve the resolved prefix; bare -l names can select Homebrew first.
            set(PORTAUDIO_LIBRARIES ${PORTAUDIO_LINK_LIBRARIES})
        endif()
    endif()
endif()

# FFTW3 (required by vendored WDSP; also used by NR2 spectral noise reduction)
# Windows: run scripts/setup/setup-fftw.ps1 first to download prebuilt DLLs
# Linux:   apt install libfftw3-dev
# macOS:   brew install fftw
if(WIN32)
    set(FFTW3_ROOT "${CMAKE_SOURCE_DIR}/third_party/fftw3")
    if(EXISTS "${FFTW3_ROOT}/include/fftw3.h")
        set(FFTW3_FOUND TRUE)
        set(FFTW3_INCLUDE_DIRS "${FFTW3_ROOT}/include")
        set(FFTW3_LIBRARIES "${FFTW3_ROOT}/lib/fftw3.lib")
        set(FFTW3_DLL "${FFTW3_ROOT}/bin/libfftw3-3.dll")
    endif()   # not-found is handled by the unified FATAL_ERROR below
else()
    if(PkgConfig_FOUND)
        pkg_check_modules(FFTW3 fftw3)
        if(FFTW3_FOUND)
            # Preserve the resolved prefix; bare -l names can select Homebrew first.
            set(FFTW3_LIBRARIES ${FFTW3_LINK_LIBRARIES})
        endif()
    endif()
    if(NOT FFTW3_FOUND)
        find_library(FFTW3_LIB fftw3)
        find_path(FFTW3_INC fftw3.h)
        if(FFTW3_LIB AND FFTW3_INC)
            set(FFTW3_FOUND TRUE)
            set(FFTW3_LIBRARIES ${FFTW3_LIB})
            set(FFTW3_INCLUDE_DIRS ${FFTW3_INC})
        endif()
    endif()
endif()

# The vendored WDSP DSP library (third_party/wdsp) hard-requires FFTW3 — unlike
# NR2, which had a fallback FFT. Fail at configure with a clear message instead
# of letting the build proceed to a cryptic "undefined FFTW symbol" link error.
if(NOT FFTW3_FOUND)
    message(FATAL_ERROR
        "FFTW3 is required by the vendored WDSP DSP library (third_party/wdsp) but "
        "was not found. Install it and reconfigure — Linux: apt install libfftw3-dev; "
        "macOS: brew install fftw; Windows: run scripts/setup/setup-fftw.ps1.")
endif()

# Someone who built without RADE would otherwise get V2 without asking for it.
if(DEFINED CACHE{ENABLE_RADE} AND NOT ENABLE_RADE AND ENABLE_RADE_V2)
    message(WARNING
        "ENABLE_RADE=OFF no longer turns RADE off: RADE V2 is being built. "
        "Use -DENABLE_RADE_V2=OFF to build without it.")
endif()

# RADE V1 and its options are gone. Say so once to a build tree that still has
# them, then forget them.
foreach(_removed_option IN ITEMS ENABLE_RADE RADE_WAV_TAP RADE_TAP_DIR)
    if(DEFINED CACHE{${_removed_option}})
        message(STATUS
            "${_removed_option} no longer exists: RADE V1 was removed. "
            "RADE V2 is controlled by ENABLE_RADE_V2.")
        unset(${_removed_option} CACHE)
    endif()
endforeach()

# ─── RADE V2 (freedv/rade_c@main) ─────────────────────────────────────────
# Unified V1+V2 library; V2 is selected at runtime with RADE_MODE_V2 (0x10).
# See third_party/radae_v2/AETHER_VENDORING.md for provenance and local deltas.
set(RADE_V2_DIR ${CMAKE_SOURCE_DIR}/third_party/radae_v2)
set(RADE_V2_FOUND FALSE)
set(RADE_SOURCES "")
if(ENABLE_RADE_V2 AND EXISTS "${RADE_V2_DIR}/src/rade_api.h")
    # A universal compile is ONE clang invocation carrying two -arch flags and ONE
    # include path, while Opus generates a different config.h, with different arch
    # macros, for each architecture. No single directory serves both, so this would
    # need per-architecture compilation of the RADE sources, not a wider include
    # path. Failing here with a reason is the honest outcome: before this check the
    # same configuration built quietly against mosquitto's config.h with arch = 0.
    #
    # No supported configuration gets here: macos-dmg.yml builds each
    # architecture on its own native runner. Two entries in
    # CMAKE_OSX_ARCHITECTURES do, and so does BUILD_OSX_UNIVERSAL by hand.
    if(APPLE AND (BUILD_OSX_UNIVERSAL OR CMAKE_OSX_ARCHITECTURES MATCHES ";"))
        message(FATAL_ERROR
            "ENABLE_RADE_V2 with a universal macOS build is not supported. A "
            "universal build compiles each source once for both architectures "
            "with a single include path, but Opus generates a separate config.h "
            "per architecture and the vendored RADE V2 sources include it "
            "unconditionally. Build each architecture separately, as "
            ".github/workflows/macos-dmg.yml does.")
    endif()

    # Opus is the release RADE itself is built with, but VENDORED: upstream's
    # script downloads it. Offline and reproducible. Upstream's copy is for
    # reference only.
    #
    # V2 needs MAX_CONV_INPUTS_ALL raised from 1536 to 2048, for decoder conv
    # layers up to 1792 inputs. Without it V2 builds and links
    # cleanly and then aborts on the first rade_tx() — and under NDEBUG would
    # write past the buffer instead of asserting.
    #
    # Upstream makes the same change with cmake/PatchOpus.cmake, vendored
    # alongside ours for reference; ours can also be re-run on a patched tree.
    # Applied after the archive is extracted.
    set(OPUS_EXTRA_PATCH_COMMAND
        ${CMAKE_COMMAND}
        -DOPUS_SRC=<SOURCE_DIR>
        -P ${RADE_V2_DIR}/cmake/PatchOpusForV2.cmake)
    include(${CMAKE_SOURCE_DIR}/third_party/opus-rade/cmake/BuildOpus.cmake)

    # -- Opus CPU dispatch for the vendored RADE V2 sources -----------------
    # Every V2 rade_c source opens with an UNCONDITIONAL #include "config.h"
    # (16 files: rade_api, rade_tx/rx, rade_enc/dec, rade_sync, rade_speech and
    # the _v2 variants).
    #
    # BuildOpus.cmake puts only Opus's SOURCE dirs on the include path and never
    # its BINARY dir -- and the generated config.h lives in the binary dir. So
    # that include resolved to the first config.h anywhere on the path, which is
    # third_party/mosquitto/src/config.h. Measured, not inferred:
    #   ninja -t deps CMakeFiles/aethercore.dir/.../rade_speech.c.obj
    # listed mosquitto's config.h and nothing from build_opus-build at all.
    #
    # Two consequences, both silent:
    #
    #  1. Those TUs compiled without OPUS_HAVE_RTCD, so celt/cpu_support.h took
    #     its fallback  static inline int opus_select_arch(void) { return 0; }
    #     That made tx->arch (rade_tx.c), rx->arch (rade_rx.c) and enc->arch
    #     (rade_speech.c) all 0, so the core NN encoder, the core NN decoder and
    #     lpcnet feature extraction ran the SCALAR reference path on every
    #     platform -- while libopus itself was built with full dispatch (183
    #     objects carry -DOPUS_HAVE_RTCD and the MAY_HAVE set, and nnet_avx2.c /
    #     nnet_sse4_1.c are compiled). A Linux probe calling opus_select_arch()
    #     linked against libopus reported AVX2 and looked like confirmation; it
    #     was measuring the library's copy, not these call sites.
    #
    #  2. The V2 build compiled at all only because mosquitto happened to supply
    #     a config.h. With ENABLE_MQTT=OFF or USE_SYSTEM_LIBMOSQUITTO=ON nothing
    #     provides one and the build fails outright:
    #       rade_speech.c(38): fatal error C1083: Cannot open include file:
    #       'config.h'
    #     Confirmed by compiling that one file with the mosquitto include removed
    #     and nothing else changed.
    #
    # Fixing 1 without 2 is impossible -- the defines only take effect once the
    # right config.h resolves -- so both are done here, on RADE_SOURCES only, and
    # BuildOpus.cmake is left alone so every other consumer is untouched.
    ExternalProject_Get_Property(build_opus BINARY_DIR)
    set(RADE_V2_OPUS_BUILD_DIR "${BINARY_DIR}")

    # This mirrors Opus's own architecture defaults rather than reading its
    # CMakeCache, because that cache does not exist until ExternalProject BUILDS
    # Opus, which happens after this point on a clean tree. Reading it when
    # present and guessing when absent would make the compiler command line
    # differ between the first and second configure of the same tree and rebuild
    # the world for no reason. The drift guard below covers the risk instead.
    set(RADE_V2_OPUS_ARCH_MACROS "")
    string(TOLOWER "${CMAKE_SYSTEM_PROCESSOR}" _rade_v2_proc)
    if(_rade_v2_proc MATCHES "^(x86_64|amd64|x64|x86|i[3-6]86)$")
        list(APPEND RADE_V2_OPUS_ARCH_MACROS
            OPUS_HAVE_RTCD
            OPUS_X86_MAY_HAVE_SSE
            OPUS_X86_MAY_HAVE_SSE2
            OPUS_X86_MAY_HAVE_SSE4_1
            OPUS_X86_MAY_HAVE_AVX2)
        if(_rade_v2_proc MATCHES "^(x86_64|amd64|x64)$")
            # x86-64 guarantees SSE and SSE2, so Opus presumes them and leaves
            # only SSE4.1 and AVX2 to runtime detection.
            list(APPEND RADE_V2_OPUS_ARCH_MACROS
                OPUS_X86_PRESUME_SSE
                OPUS_X86_PRESUME_SSE2)
        endif()
    endif()
    set(RADE_V2_OPUS_ARCH_FLAGS "")
    foreach(_rade_v2_macro IN LISTS RADE_V2_OPUS_ARCH_MACROS)
        string(APPEND RADE_V2_OPUS_ARCH_FLAGS " -D${_rade_v2_macro}")
    endforeach()

    # Drift guard. On an incremental tree Opus's cache already exists, so the
    # assumption above can be checked against what Opus actually built. A
    # mismatch means librade and libopus disagree about which kernels exist,
    # which is an ODR hazard across the static link, not a performance note.
    #
    # Keyed on whether the macro list is EMPTY, deliberately, not on the
    # processor family. On a target with no macros the honest report is a STATUS
    # line, because a warning that fires on every configure of every ARM machine
    # until ARM support lands teaches people to ignore the guard. The moment
    # someone appends an ARM macro the list stops being empty and the checks arm
    # themselves for ARM with no further edit here; keying on `if(ARM)` would
    # instead leave a dead branch that somebody has to notice and enable.
    #
    # ARM's names are not symmetric with x86, so a future list needs more than a
    # pattern swap: cpu_support.h takes the ARM branch on
    #   defined(OPUS_HAVE_RTCD) && (defined(OPUS_ARM_ASM) ||
    #                               defined(OPUS_ARM_MAY_HAVE_NEON_INTR))
    # making NEON_INTR the load-bearing flag, while OPUS_ARM_ASM is a separate
    # switch with no MAY_HAVE/PRESUME pair at all. The feature set is
    # {EDSP, MEDIA, NEON, NEON_INTR, DOTPROD}, PRESUME lacking NEON_INTR.
    if(NOT RADE_V2_OPUS_ARCH_MACROS)
        message(STATUS
            "RADE V2: ${CMAKE_SYSTEM_PROCESSOR} has no Opus CPU-dispatch macros "
            "here, so the vendored RADE sources compile against Opus's scalar "
            "reference kernels (arch = 0). Correct but unoptimised, unchanged "
            "from before the config.h fix, and not measured on this target.")
    else()
        # The guard reports what it compared, and says when it compared nothing.
        # file(STRINGS ... REGEX) leaves the result EMPTY when the cache holds no
        # such entry, and an empty result matches neither "=ON$" nor "=OFF$" --
        # so without the two cases below, "no warning" would mean either "libopus
        # and we agree" or "the entry is absent and nothing was ever compared".
        # A check whose pass and whose no-op look identical is not a check.
        set(_rade_v2_opus_cache "${RADE_V2_OPUS_BUILD_DIR}/CMakeCache.txt")
        if(NOT EXISTS "${_rade_v2_opus_cache}")
            # Normal on a clean tree: build_opus has not configured yet, so there
            # is nothing to compare against until the next configure.
            message(STATUS
                "RADE V2: libopus is not configured yet, so the Opus "
                "CPU-dispatch drift check did not run. It runs on the next "
                "configure, once build_opus has written its cache. No warning "
                "below means it was skipped, not that it agreed.")
        else()
            set(_rade_v2_compared 0)
            set(_rade_v2_drift 0)
            foreach(_rade_v2_feat
                    OPUS_X86_MAY_HAVE_SSE OPUS_X86_MAY_HAVE_SSE2
                    OPUS_X86_MAY_HAVE_SSE4_1 OPUS_X86_MAY_HAVE_AVX2
                    OPUS_ARM_MAY_HAVE_EDSP OPUS_ARM_MAY_HAVE_MEDIA
                    OPUS_ARM_MAY_HAVE_NEON OPUS_ARM_MAY_HAVE_NEON_INTR
                    OPUS_ARM_MAY_HAVE_DOTPROD)
                file(STRINGS "${_rade_v2_opus_cache}" _rade_v2_hit
                     REGEX "^${_rade_v2_feat}:BOOL=")
                list(FIND RADE_V2_OPUS_ARCH_MACROS "${_rade_v2_feat}" _rade_v2_idx)
                if(_rade_v2_hit STREQUAL "")
                    # No such entry. Expected for the other architecture family
                    # and for options this libopus predates, so it is silent --
                    # UNLESS we are passing the macro anyway, which means the
                    # option was renamed or removed out from under us and our
                    # -D now reaches nothing.
                    if(NOT _rade_v2_idx EQUAL -1)
                        set(_rade_v2_drift 1)
                        message(WARNING
                            "RADE V2: the vendored RADE sources are compiled with "
                            "-D${_rade_v2_feat}, but libopus's cache has no "
                            "${_rade_v2_feat} entry at all, so this libopus does not "
                            "honour that macro. It was most likely renamed or removed "
                            "upstream, which makes our define inert and can leave "
                            "these sources running scalar while looking configured. "
                            "See the Opus CPU dispatch comment in CMakeLists.txt.")
                    endif()
                else()
                    math(EXPR _rade_v2_compared "${_rade_v2_compared} + 1")
                    if(_rade_v2_hit MATCHES "=ON$" AND _rade_v2_idx EQUAL -1)
                        set(_rade_v2_drift 1)
                        message(WARNING
                            "RADE V2: libopus was built with ${_rade_v2_feat}=ON but the "
                            "vendored RADE sources are not getting it. "
                            "See the Opus CPU dispatch comment in CMakeLists.txt.")
                    elseif(_rade_v2_hit MATCHES "=OFF$" AND NOT _rade_v2_idx EQUAL -1)
                        set(_rade_v2_drift 1)
                        message(WARNING
                            "RADE V2: libopus was built WITHOUT ${_rade_v2_feat} but the "
                            "vendored RADE sources assume it is available. "
                            "See the Opus CPU dispatch comment in CMakeLists.txt.")
                    endif()
                endif()
            endforeach()
            if(NOT _rade_v2_drift)
                # Positive confirmation, so nobody has to read the cache by hand
                # to find out whether silence meant agreement. A count of 0 here
                # is itself the signal that the comparison never happened.
                message(STATUS
                    "RADE V2: Opus CPU-dispatch drift check compared "
                    "${_rade_v2_compared} cache entries against the "
                    "${CMAKE_SYSTEM_PROCESSOR} macro set; libopus and the vendored "
                    "RADE sources agree.")
            endif()
        endif()
    endif()

    # radae_tx.c / radae_rx.c are standalone programs upstream (the renamed
    # *_nopy tools), not library sources — V1's list omits their equivalents for
    # the same reason.
    set(RADE_SOURCES
        ${RADE_V2_DIR}/src/rade_api.c
        # Public speech<->features and 16->48 kHz widening (rade_speech.h), new
        # in API 2.5. RADEV2Engine calls these instead of reaching into the
        # private copy of Opus that librade builds its vocoders from.
        ${RADE_V2_DIR}/src/rade_speech.c
        ${RADE_V2_DIR}/src/rade_dsp.c
        ${RADE_V2_DIR}/src/rade_ofdm.c
        ${RADE_V2_DIR}/src/rade_bpf.c
        ${RADE_V2_DIR}/src/rade_acq.c
        ${RADE_V2_DIR}/src/rade_tx.c
        ${RADE_V2_DIR}/src/rade_rx.c
        ${RADE_V2_DIR}/src/rade_enc.c
        ${RADE_V2_DIR}/src/rade_dec.c
        ${RADE_V2_DIR}/src/rade_enc_data.c
        ${RADE_V2_DIR}/src/rade_dec_data.c
        ${RADE_V2_DIR}/src/kiss_fft.c
        ${RADE_V2_DIR}/src/kiss_fftr.c
        # V2-only: OFDM, sync, and the V2 encoder/decoder with their weights
        ${RADE_V2_DIR}/src/rade_tx_v2.c
        ${RADE_V2_DIR}/src/rade_rx_v2.c
        ${RADE_V2_DIR}/src/rade_enc_v2.c
        ${RADE_V2_DIR}/src/rade_dec_v2.c
        ${RADE_V2_DIR}/src/rade_enc_v2_data.c
        ${RADE_V2_DIR}/src/rade_dec_v2_data.c
        ${RADE_V2_DIR}/src/rade_v2_ofdm.c
        ${RADE_V2_DIR}/src/rade_sync.c
        ${RADE_V2_DIR}/src/rade_sync_data.c
    )
    if(MSVC)
        set(RADE_WARN_FLAG "/w")
    else()
        set(RADE_WARN_FLAG "-w")
    endif()
    # Upstream sets CMAKE_C_STANDARD 11 in its own CMakeLists.txt (line 4 of
    # CMakeLists.upstream.txt), which we deliberately do NOT use: RADE_SOURCES is
    # compiled into aethercore with our flags instead (AETHER_VENDORING.md local
    # delta 2). So upstream's C11 requirement never reaches the compiler unless it
    # is restated here.
    #
    # Nothing in the vendored source needed it until 79e3374f. Its non-finite
    # input guard opens with a bare _Static_assert, which MSVC in its default C
    # mode parses as a declaration:
    #   rade_rx_v2.c(51): error C2143: syntax error: missing ')' before 'sizeof'
    # Upstream's own Windows CI is green because their CMakeLists supplies the
    # standard; ours has to. GCC and Clang default to gnu11/gnu17 and need no flag.
    if(MSVC)
        set(RADE_C_STD_FLAG " /std:c11")
    else()
        set(RADE_C_STD_FLAG "")
    endif()
    # RADE_V2_OPUS_BUILD_DIR comes FIRST so that Opus's own config.h is found
    # ahead of any other config.h that a sibling third_party tree puts on the
    # path. It is a normal include, not SYSTEM, so it also wins against the
    # SYSTEM entries added later on the aethercore target.
    set_source_files_properties(${RADE_SOURCES} PROPERTIES
        COMPILE_FLAGS "${RADE_WARN_FLAG}${RADE_C_STD_FLAG} -DIS_BUILDING_RADE_API=1 -DRADE_PYTHON_FREE=1${RADE_V2_OPUS_ARCH_FLAGS}"
        INCLUDE_DIRECTORIES "${RADE_V2_OPUS_BUILD_DIR};${RADE_V2_DIR}/src"
        # Opus's headers are unpacked during the build, after Ninja has already
        # decided what is out of date. Without this, the first build after an Opus
        # change links these objects as compiled against the previous headers.
        OBJECT_DEPENDS "${OPUS_ARCHIVE};${RADE_V2_DIR}/cmake/PatchOpusForV2.cmake"
    )
    # rade_c and Opus each have a kiss_fft.h, with the same include guard. Opus's
    # dnn/freq.h (reached from rade_speech.c through fargan.h) needs Opus's, which
    # declares kiss_fft_state, but finds rade_c's:
    #   freq.h(51): error C2061: syntax error: identifier 'kfft'
    # Include order cannot fix it: MSVC also searches the directory of the .c file
    # that started the include chain, ahead of every -I. So name Opus's header
    # outright, after config.h, which it relies on. Only this file needs it; the
    # other rade_c sources use rade_c's own FFT.
    ExternalProject_Get_Property(build_opus SOURCE_DIR)
    if(MSVC)
        set(_rade_force_include "/FI")
    else()
        set(_rade_force_include "-include")
    endif()
    set_source_files_properties(${RADE_V2_DIR}/src/rade_speech.c PROPERTIES
        COMPILE_OPTIONS "${_rade_force_include}${RADE_V2_OPUS_BUILD_DIR}/config.h;${_rade_force_include}${SOURCE_DIR}/celt/kiss_fft.h"
    )
    # The V2 callsign/text channel. A SEPARATE vendored tree because it comes
    # from a different upstream (freedv/freedv-backend, the shared backend
    # freedv-gui builds on) than the codec, and moves on its own schedule.
    # BSD-2-Clause. See third_party/radae_v2_text/AETHER_VENDORING.md.
    #
    # Warnings suppressed on the same grounds as the codec: third-party source
    # we re-vendor wholesale, so a warning is noise we cannot act on without
    # forking it.
    #
    # The include path is the tree ROOT as well as pipeline/, because
    # rade_text.cpp does #include "../util/logging/ulog.h" relative to itself.
    # Mirroring upstream's directory shape is what keeps the vendored sources
    # byte-identical and makes the next re-vendor a straight copy.
    set(RADE_V2_TEXT_DIR ${CMAKE_SOURCE_DIR}/third_party/radae_v2_text)
    set(RADE_V2_TEXT_SOURCES
        ${RADE_V2_TEXT_DIR}/pipeline/rade_text.cpp
        ${RADE_V2_TEXT_DIR}/pipeline/ldpc_encode.cpp
        ${RADE_V2_TEXT_DIR}/pipeline/ldpc_decode.cpp
    )
    set_source_files_properties(${RADE_V2_TEXT_SOURCES} PROPERTIES
        COMPILE_FLAGS "${RADE_WARN_FLAG}"
        INCLUDE_DIRECTORIES "${RADE_V2_TEXT_DIR};${RADE_V2_TEXT_DIR}/pipeline"
    )
    list(APPEND RADE_SOURCES ${RADE_V2_TEXT_SOURCES})

    set(RADE_V2_FOUND TRUE)
    message(STATUS "RADE V2 enabled (freedv/rade_c + freedv-backend LDPC text channel)")
elseif(ENABLE_RADE_V2)
    message(WARNING "ENABLE_RADE_V2=ON but no source at ${RADE_V2_DIR}. "
                    "See third_party/radae_v2/AETHER_VENDORING.md.")
endif()

# Opus codec — required for SmartLink compressed audio, independent of RADE.
# When RADE is enabled, Opus is the vendored release (with FARGAN/OSCE).
# When RADE is disabled, find system libopus.
# Windows: run scripts/setup/setup-opus.ps1 first to download prebuilt DLLs
# Linux:   apt install libopus-dev
# macOS:   brew install opus
if(RADE_V2_FOUND)
    set(OPUS_FOUND TRUE)
    message(STATUS "Opus: using RADE's bundled build")
elseif(WIN32)
    set(OPUS_ROOT "${CMAKE_SOURCE_DIR}/third_party/opus")
    if(EXISTS "${OPUS_ROOT}/include/opus/opus.h")
        set(OPUS_FOUND TRUE)
        set(OPUS_INCLUDE_DIRS "${OPUS_ROOT}/include/opus")
        set(OPUS_LIBRARIES "${OPUS_ROOT}/lib/opus.lib")
        message(STATUS "Opus: using prebuilt Windows library (static)")
    else()
        set(OPUS_FOUND FALSE)
        message(WARNING "Opus not found. Run scripts/setup/setup-opus.ps1 to download it. "
                        "SmartLink compressed audio will be unavailable.")
    endif()
else()
    if(PkgConfig_FOUND)
        pkg_check_modules(OPUS opus)
    endif()
    if(NOT OPUS_FOUND)
        find_library(OPUS_LIB opus)
        find_path(OPUS_INC opus/opus.h)
        if(OPUS_LIB AND OPUS_INC)
            set(OPUS_FOUND TRUE)
            set(OPUS_LIBRARIES ${OPUS_LIB})
            set(OPUS_INCLUDE_DIRS "${OPUS_INC}/opus")
        endif()
    endif()
    if(OPUS_FOUND)
        message(STATUS "Opus: using system libopus")
    else()
        message(WARNING "Opus not found — SmartLink compressed audio will be unavailable. "
                        "Install libopus-dev (Debian/Ubuntu), opus (Arch/vcpkg), or brew install opus (macOS).")
    endif()
endif()

# GPU-accelerated spectrum/waterfall rendering via QRhi (#391)
# Requires: Qt 6.7+ (QRhiWidget), Qt6::ShaderTools (build-time shader compilation)
# The version guard below is unreachable now that find_package demands 6.12 — it
# is kept as a cheap backstop so lowering the floor again can't silently produce
# a build that references QRhiWidget on a Qt that lacks it.
if(AETHER_GPU_SPECTRUM)
    if(Qt6_VERSION VERSION_LESS "6.7")
        set(AETHER_GPU_SPECTRUM OFF)
        # 6.12.0, not 6.7.x, in the suggested path: this guard is unreachable
        # while the floor is 6.12, so if it ever fires the floor has been
        # lowered — and pointing that reader at a 6.7 install would send them
        # to a Qt find_package still rejects.
        message(STATUS "GPU spectrum rendering disabled (QRhiWidget requires Qt 6.7+, found ${Qt6_VERSION} — pass -DCMAKE_PREFIX_PATH=/path/to/Qt/6.12.0/gcc_64 to use a newer Qt installation)")
    else()
        find_package(Qt6 REQUIRED COMPONENTS ShaderTools)
        # Qt6GuiPrivate provides QRhi headers needed for GPU rendering.
        find_package(Qt6GuiPrivate QUIET)

        # Some Qt distributions ship the private QtGui headers on disk but omit the
        # Qt6GuiPrivate CMake package (so no Qt6::GuiPrivate target): Debian multi-arch,
        # and Windows/macOS installs deployed via aqtinstall. Locate the private
        # include root directly and wire it up manually (see DEBIAN_GPU_FIX_REQUIRED).
        if(NOT Qt6GuiPrivate_FOUND)
            message(STATUS "Qt6GuiPrivate CMake package not found, searching for private headers directly...")
            set(DEB_HOST_MULTIARCH "")
            find_program(DPKG_ARCH dpkg-architecture)
            if(DPKG_ARCH)
                execute_process(COMMAND ${DPKG_ARCH} -qDEB_HOST_MULTIARCH
                    OUTPUT_VARIABLE DEB_HOST_MULTIARCH OUTPUT_STRIP_TRAILING_WHITESPACE
                    ERROR_QUIET)
            endif()
            # Derive the Qt include root from the Gui target — covers Windows/macOS SDK
            # layouts (<prefix>/include) where dpkg multi-arch paths don't apply.
            set(_qt_gui_inc_root "")
            if(TARGET Qt6::Gui)
                get_target_property(_qt_gui_incs Qt6::Gui INTERFACE_INCLUDE_DIRECTORIES)
                foreach(_inc IN LISTS _qt_gui_incs)
                    if(EXISTS "${_inc}/QtGui/${Qt6_VERSION}/QtGui/private/qhighdpiscaling_p.h")
                        set(_qt_gui_inc_root "${_inc}")
                        break()
                    endif()
                endforeach()
            endif()
            find_path(DEBIAN_PRIVATE_INC
                NAMES "QtGui/${Qt6_VERSION}/QtGui/private/qhighdpiscaling_p.h"
                PATHS
                    "${_qt_gui_inc_root}"
                    "/usr/include/${DEB_HOST_MULTIARCH}/qt6" "/usr/include/qt6"
                NO_DEFAULT_PATH
            )
            if(DEBIAN_PRIVATE_INC)
                set(Qt6GuiPrivate_FOUND TRUE)
                set(DEBIAN_GPU_FIX_REQUIRED TRUE) # Mark for Step 2 (manual include dirs)
            endif()
            # macOS framework layout. Qt's own macOS builds — the official
            # installer and aqtinstall alike — ship QtGui as a framework, so the
            # private headers live at QtGui.framework/Headers/<ver>/QtGui, one
            # path component short of the SDK layout probed above (which expects
            # a further QtGui/ beneath the include root). They also ship no
            # Qt6GuiPrivate CMake package at all, so nothing above finds them.
            #
            # This is not a hypothetical layout: pinning the Apple Silicon DMG
            # to aqt Qt (#4688 §1, #5487) moved that leg off Homebrew's Qt, which
            # *does* provide Qt6GuiPrivate — and AETHER_GPU_SPECTRUM promptly
            # turned itself OFF, with the CPU QPainter fallback compiled in and
            # the workflow green. Only the #4690 assertion caught it. Probe the
            # framework layout here so the gate agrees with the wiring in the
            # AETHER_GPU_SPECTRUM block below, which has always had a branch for
            # this shape and could never be reached.
            if(NOT Qt6GuiPrivate_FOUND AND APPLE)
                foreach(_inc IN LISTS _qt_gui_incs)
                    if(EXISTS "${_inc}/${Qt6_VERSION}/QtGui/private/qhighdpiscaling_p.h")
                        set(QT_FRAMEWORK_PRIVATE_INC "${_inc}/${Qt6_VERSION}")
                        set(Qt6GuiPrivate_FOUND TRUE)
                        break()
                    endif()
                endforeach()
            endif()
        endif()

        if(Qt6GuiPrivate_FOUND)
            message(STATUS "GPU spectrum rendering enabled (QRhi, Qt ${Qt6_VERSION})")
        else()
            set(AETHER_GPU_SPECTRUM OFF)
            message(STATUS "GPU spectrum rendering disabled — Qt6GuiPrivate not found "
                           "(install qt6-base-private-dev / qt6-qtbase-private-devel)")
        endif()
    endif()
else()
    message(STATUS "GPU spectrum rendering disabled (use -DAETHER_GPU_SPECTRUM=ON to enable)")
endif()

# libspecbleach NR4 — bundled spectral noise reduction (LGPL-2.1)
# MSVC: libspecbleach uses C99 VLAs and __attribute__ which MSVC doesn't support.
# When clang-cl is available, build as a separate static lib using it.
if(MSVC)
    find_program(CLANG_CL clang-cl HINTS "C:/Program Files/LLVM/bin")
    if(NOT CLANG_CL)
        set(ENABLE_SPECBLEACH OFF CACHE BOOL "Enable NR4 spectral bleach noise reduction" FORCE)
    endif()
endif()
if(ENABLE_SPECBLEACH)
    file(GLOB_RECURSE SPECBLEACH_SOURCES third_party/libspecbleach/src/*.c)
    if(MSVC AND CLANG_CL)
        # Pre-build specbleach.lib with clang-cl (supports VLAs and MSVC ABI)
        set(SPECBLEACH_BUILD_DIR "${CMAKE_BINARY_DIR}/specbleach")
        file(MAKE_DIRECTORY ${SPECBLEACH_BUILD_DIR})
        set(SPECBLEACH_STATIC_LIB "${SPECBLEACH_BUILD_DIR}/specbleach.lib")
        # When -T ClangCL is used CMAKE_C_COMPILER is the VS-bundled clang-cl which
        # auto-detects the Windows SDK and MSVC include paths. Prefer it over the
        # standalone LLVM found by find_program (which may not locate stdint.h in a
        # MSBuild custom-command environment).
        if(CMAKE_C_COMPILER_ID STREQUAL "Clang")
            set(_specbleach_cc "${CMAKE_C_COMPILER}")
        else()
            set(_specbleach_cc "${CLANG_CL}")
        endif()
        add_custom_command(
            OUTPUT ${SPECBLEACH_STATIC_LIB}
            COMMAND ${_specbleach_cc} -w --target=x86_64-pc-windows-msvc
                -DFFTW_DLL
                -I${CMAKE_SOURCE_DIR}/third_party/libspecbleach/include
                -I${CMAKE_SOURCE_DIR}/third_party/libspecbleach/src
                -I${CMAKE_SOURCE_DIR}/third_party/fftw3/include
                -c ${SPECBLEACH_SOURCES}
            COMMAND lib /nologo /out:specbleach.lib *.obj
            WORKING_DIRECTORY ${SPECBLEACH_BUILD_DIR}
            DEPENDS ${SPECBLEACH_SOURCES}
            COMMENT "Building libspecbleach with clang-cl"
        )
        add_custom_target(specbleach_build DEPENDS ${SPECBLEACH_STATIC_LIB})
        set(SPECBLEACH_SOURCES "")
        message(STATUS "NR4 (libspecbleach) enabled — building with clang-cl")
    else()
        message(STATUS "NR4 (libspecbleach) enabled — ${CMAKE_SOURCE_DIR}/third_party/libspecbleach")
    endif()
else()
    set(SPECBLEACH_SOURCES "")
    if(MSVC AND NOT CLANG_CL)
        message(STATUS "NR4 (libspecbleach) disabled — install LLVM for clang-cl VLA support")
    else()
        message(STATUS "NR4 (libspecbleach) disabled")
    endif()
endif()

# DeepFilterNet3 DFNR — bundled neural noise reduction (MIT/Apache-2.0)
# Pre-built libdf library from the Rust crate; model payload is handled below.
if(ENABLE_DFNR)
    set(DEEPFILTER_DIR ${CMAKE_SOURCE_DIR}/third_party/deepfilter)
    set(DFNR_MODEL "${DEEPFILTER_DIR}/models/DeepFilterNet3_onnx.tar.gz")
    set(DFNR_EMBEDDED_MODEL_NAME "DeepFilterNet3_onnx.dfmodel")
    if(WIN32)
        set(DFNR_LIB_DIR "${DEEPFILTER_DIR}/lib/windows-x86_64")
        if(MINGW)
            set(DFNR_LIB "${DFNR_LIB_DIR}/libdeepfilter.dll.a")
            set(DFNR_DLL "${DFNR_LIB_DIR}/deepfilter.dll")
        else()
            # MSVC: prefer .dll.lib import library, fall back to .lib
            if(EXISTS "${DFNR_LIB_DIR}/deepfilter.dll.lib")
                set(DFNR_LIB "${DFNR_LIB_DIR}/deepfilter.dll.lib")
            else()
                set(DFNR_LIB "${DFNR_LIB_DIR}/deepfilter.lib")
            endif()
            set(DFNR_DLL "${DFNR_LIB_DIR}/deepfilter.dll")
        endif()
    elseif(APPLE)
        if(CMAKE_SYSTEM_PROCESSOR STREQUAL "arm64")
            set(DFNR_LIB_DIR "${DEEPFILTER_DIR}/lib/darwin-arm64")
        else()
            set(DFNR_LIB_DIR "${DEEPFILTER_DIR}/lib/darwin-x86_64")
        endif()
        set(DFNR_LIB "${DFNR_LIB_DIR}/libdeepfilter.a")
    else()
        if(CMAKE_SYSTEM_PROCESSOR STREQUAL "aarch64")
            set(DFNR_LIB_DIR "${DEEPFILTER_DIR}/lib/linux-aarch64")
        else()
            set(DFNR_LIB_DIR "${DEEPFILTER_DIR}/lib/linux-x86_64")
        endif()
        set(DFNR_LIB "${DFNR_LIB_DIR}/libdeepfilter.a")
    endif()
    if(EXISTS ${DFNR_LIB})
        message(STATUS "DFNR (DeepFilterNet3) enabled — ${DFNR_LIB}")
    else()
        set(ENABLE_DFNR OFF)
        message(STATUS "DFNR (DeepFilterNet3) disabled — library not found at ${DFNR_LIB} "
                       "(run ./scripts/setup/setup-deepfilter.sh before cmake to enable)")
    endif()
endif()

# MQTT client support — bundled libmosquitto (#699)
if(ENABLE_MQTT)
    if (USE_SYSTEM_LIBMOSQUITTO)
        find_package(PkgConfig REQUIRED)
        if(PkgConfig_FOUND)
            pkg_check_modules(libmosquitto REQUIRED IMPORTED_TARGET libmosquitto)
        endif()
    else()
        if(MQTT_TLS)
            find_package(OpenSSL)
        endif()
        set(MOSQUITTO_DIR ${CMAKE_SOURCE_DIR}/third_party/mosquitto)
        file(GLOB MOSQUITTO_SOURCES ${MOSQUITTO_DIR}/src/*.c)
        # Remove broker-only and optional files we don't need
        list(FILTER MOSQUITTO_SOURCES EXCLUDE REGEX "socks_mosq\\.c$")
        list(FILTER MOSQUITTO_SOURCES EXCLUDE REGEX "http_client\\.c$")
        list(FILTER MOSQUITTO_SOURCES EXCLUDE REGEX "picohttpparser\\.c$")
        list(FILTER MOSQUITTO_SOURCES EXCLUDE REGEX "extended_auth\\.c$")
        list(FILTER MOSQUITTO_SOURCES EXCLUDE REGEX "cjson_common\\.c$")
        list(FILTER MOSQUITTO_SOURCES EXCLUDE REGEX "password_common\\.c$")
        list(FILTER MOSQUITTO_SOURCES EXCLUDE REGEX "base64_common\\.c$")
        list(FILTER MOSQUITTO_SOURCES EXCLUDE REGEX "json_help\\.c$")
        list(FILTER MOSQUITTO_SOURCES EXCLUDE REGEX "srv_mosq\\.c$")
        if(OpenSSL_FOUND)
            message(STATUS "MQTT client support enabled (bundled libmosquitto, TLS via OpenSSL ${OPENSSL_VERSION})")
        else()
            # tls_mosq.c and file_common.c (cert file access) require OpenSSL — exclude when not available
            list(FILTER MOSQUITTO_SOURCES EXCLUDE REGEX "tls_mosq\\.c$")
            list(FILTER MOSQUITTO_SOURCES EXCLUDE REGEX "file_common\\.c$")
            message(STATUS "MQTT client support enabled (bundled libmosquitto, TLS disabled — OpenSSL not found)")
        endif()
    endif()
endif()

# Sources
# The settings store (RFC #4603): AppSettings' implementation spans the SQLite
# wrapper, path helpers, pre-QApplication bootstrap reader, and the sanitizer.
# Every target that compiles AppSettings.cpp needs the whole group — and the
# vendored engine, linked by the AETHER_SETTINGS_CONSUMERS loop in
# tests/tests.cmake.
set(AETHER_SETTINGS_SOURCES
    src/core/AppSettings.cpp
    src/core/SettingsDatabase.cpp
    src/core/SettingsPaths.cpp
    src/core/SettingsBootstrap.cpp
    src/core/SettingsSanitizer.cpp
)

set(CORE_SOURCES
    src/models/ConnectionWorkspace.cpp
    src/core/control/ControlProtocolCodec.cpp # aetherd v1 bounded JSON envelopes
    src/core/control/ControlResourceStore.cpp # typed snapshots and revisions
    src/core/control/ControlSession.cpp       # subscriptions and bounded event queues
    src/core/control/ControlCredentials.cpp   # explicit credential identity, not TX grants
    src/core/control/ControlPairing.cpp  # aetherd remote clients: pairing (aetherd-remote-clients.md)
    src/core/control/VaultPairingIssuer.cpp  # aetherd remote clients: paired credentials into the vault
    src/core/control/DiscoveryResponder.cpp  # aetherd remote clients: LAN advertisement (aetherd-remote-backend.md §1)
    src/core/control/ControlCredentialVault.cpp # OS-vault-only, explicit provisioning composition
    src/core/control/ControlCredentialProvisioner.cpp
    src/core/control/ControlInputPump.cpp     # bounded input turns and terminal authority lifetime
    src/core/control/LocalCredentialHandshake.cpp # verify native server identity before credential writes
    src/core/control/ControlService.cpp       # aetherd v1 typed dispatch
    src/core/control/TransmitControlService.cpp
    src/core/control/TransmitControlTarget.h
    src/core/control/ModelTransmitControlTarget.cpp
    src/core/control/RadioConnectionTarget.h  # socket-free connection intent seam
    src/core/backends/ModelRadioConnectionTarget.cpp # native translation and lifecycle
    src/core/control/RadioResourceAdapter.cpp # normalized model resources
    src/core/control/AppControlHost.cpp # the app serving the local endpoint (--control-socket)
    src/core/control/RadioTelemetryAdapter.cpp # bounded read-only telemetry
    src/core/control/SpectrumFrameTap.cpp     # data plane: latest-frame-wins spectrum + binary frame
    src/core/control/ModelSliceFrequencyTarget.cpp # validated non-keying intents
    src/core/control/ModelReceiveControlTarget.cpp # typed receive operations
    src/core/control/RadioCatalogue.cpp       # bounded normalized discovery resource
    src/core/control/LocalControlServer.cpp   # current-user local transport
    src/core/discovery/RadioDiscoverySource.h  # socket-free discovery interface (AUTOMOC)
    src/core/backends/LocalRadioDiscoverySource.cpp  # native discovery below the vendor seam
    src/core/backends/MemoryWireCodec.cpp    # memory kv-set decode, shared by Flex + local bank
    src/core/backends/flex/FlexReceiveData.cpp
    src/core/backends/flex/FlexBackend_ReceiveData.cpp
    src/core/backends/flex/FlexDisplayStatus.cpp
    src/core/backends/flex/FlexLanSession.cpp
    src/core/backends/flex/FlexCommandSession.cpp
    src/core/backends/flex/FlexBackend_Commands.cpp
    src/core/backends/flex/FlexBackend.cpp   # aetherd RFC step 2.2 (§5.5)
    src/core/backends/flex/FlexRadioStatus.cpp
    src/core/backends/flex/FlexCwControls.cpp
    src/core/backends/flex/FlexModelControls.cpp
    src/core/backends/flex/FlexSetupControls.cpp
    src/core/backends/flex/FlexTransmitServices.cpp
    src/core/backends/flex/FlexSetupStatus.cpp
    src/core/backends/flex/FlexTransmitServiceStatus.cpp
    src/core/backends/flex/FlexSessionControls.cpp
    src/core/backends/flex/FlexUtilityControls.cpp
    src/core/backends/flex/FlexStoredControls.cpp
    src/core/backends/flex/FlexSliceStatus.cpp
    src/core/backends/flex/FlexTransferControls.cpp
    src/core/backends/flex/FlexCwxControls.cpp
    src/core/backends/flex/FlexWaveformEnvControls.cpp
    src/core/backends/flex/FlexNtpSourceControls.cpp
    src/core/backends/flex/FlexSliceLifecycleControls.cpp
    src/core/backends/flex/FlexPanControls.cpp
    src/core/backends/flex/FlexAntennaIqSource.cpp
    src/core/backends/flex/FlexAudioControls.cpp
    src/core/backends/flex/FlexStatusIngress.cpp
    src/core/backends/flex/FlexStatusDecoders.cpp
    src/core/backends/flex/FlexPttStopTracker.cpp # operation-bound LAN PTT evidence
    src/core/backends/flex/FlexPttWireSession.cpp
    src/core/backends/flex/RadioConnection.cpp  # SmartSDR TCP command/reply/status wire
    src/core/backends/flex/CommandParser.cpp    # SmartSDR wire line parse/build
    src/core/backends/flex/FlexDaxDelivery.cpp
    src/core/backends/flex/FlexTxAudio.cpp
    src/core/backends/flex/OpusTxPacer.cpp
    src/core/backends/flex/PanadapterStream.cpp # SmartSDR VITA-49 UDP receiver (DAX/IQ)
    src/core/backends/flex/VitaDscpMarker.cpp
    src/core/backends/flex/SmartLinkCredentials.cpp
    src/core/backends/flex/FlexWanSession.cpp
    src/models/SmartLinkAccountModel.h
    src/core/backends/flex/SmartLinkAccountModel.cpp
    src/core/backends/flex/SmartLinkClient.cpp  # SmartLink WAN auth + radio list
    src/core/backends/flex/WanConnection.cpp    # SmartLink TLS transport (#5554 §2.6)
    src/core/backends/flex/FlexPredistortion.cpp
    src/core/backends/flex/FlexWaveformSessionControls.cpp  # client-hosted waveform seam
    src/core/backends/flex/FlexWaveformProvider.cpp  # waveform create/set/remove
    src/core/backends/flex/FlexWaveformStream.cpp    # waveform VITA-49 passband UDP
    src/core/backends/flex/FlexWaveformTransport.cpp # one hosted waveform + TX clock
    src/core/backends/sim/SimBackend.cpp     # demo mode — 2nd IRadioBackend (RFC #4288)
    src/core/backends/sim/SimSignalSource.cpp  # demo RX engine, worker thread (#4878)
    src/core/backends/sim/SpectrumPatternGenerator.cpp  # demo mode — signal engine (RFC #4288 Phase 2)
    src/core/backends/sim/NoiseMixer.cpp                 # demo mode — audio engine (RFC #4288 Phase 2b)
    src/core/backends/OfflineHealthSource.cpp # family-neutral registry: health that survives disconnection
    src/core/backends/hl2/MetisProtocol.cpp  # aetherd HL2 Phase 1a (HPSDR Protocol 1)
    src/core/backends/hl2/MetisClient.cpp    # aetherd HL2 Phase 1a (UDP wire + RX ingest)
    src/core/backends/hl2/Hl2ControlRequest.cpp # RQST/ACK: one outstanding, echo-matched
    src/core/backends/hl2/Hl2EmergencyStop.cpp # release the radio from a signal handler
    src/core/backends/hl2/Hl2Receivers.cpp   # per-receiver index-space map
    src/core/backends/hl2/Hl2Spectrum.cpp    # aetherd HL2 Phase 1a (FFT panadapter, FFTW)
    src/core/backends/hl2/Hl2RxDsp.cpp       # aetherd HL2 Phase 1a (IQ -> WdspChannel demod + spectrum)
    src/core/backends/hl2/Hl2TxDsp.cpp       # SSB transmit chain (TX audio -> baseband IQ)
    src/core/backends/hl2/Hl2PureSignal.cpp  # PureSignal controller around WDSP calcc (HL2)
    src/core/backends/hl2/Hl2Backend.cpp     # aetherd HL2 Phase 1b (IRadioBackend impl)
    src/core/backends/hl2/Hl2Discovery.cpp   # aetherd HL2 Phase 1c (HPSDR discovery -> picker)
    src/core/backends/hl2/Hl2TelemetryPoller.cpp # stream-free telemetry on port 1025 (#15)
    src/core/backends/hl2/Hl2TelemetryService.cpp # owns the poller ABOVE the backend (#15)
    src/core/backends/hl2/Hl2Settings.cpp    # owned config object, "Hl2" root key (Principle V)
    src/core/backends/hl2/Hl2FreqCal.cpp     # manual frequency calibration (no such register exists)
    src/core/backends/hl2/Hl2LevelCal.cpp    # per-radio RX level (dBm) calibration
    src/core/backends/hl2/Hl2HardwareOptions.cpp # which HL2 variant: codec, dither bit, filter board, CL1, ATU
    src/core/backends/hl2/Hl2CodecMic.cpp    # companion-board codec microphone: decimation, 48 -> 24 kHz, source policy
    src/core/backends/anan/P2Protocol.cpp    # aetherd ANAN P2 Phase 1b (openHPSDR Protocol 2 wire codec)
    src/core/backends/anan/P2Client.cpp      # aetherd ANAN P2 Phase 1b (UDP wire + DDC0 ingest)
    src/core/backends/anan/AnanDiscovery.cpp # aetherd ANAN P2 Phase 1b (P2 discovery -> picker)
    src/core/backends/anan/AnanPanAnalyzer.cpp  # ANAN panadapter via WDSP's display analyzer
    src/core/backends/anan/AnanRxDsp.cpp     # aetherd ANAN P2 Phase 1b (IQ -> WdspChannel demod + spectrum)
    src/core/backends/anan/AnanDroopCorrection.cpp # ANAN DDC0 droop compensation (pure apply math)
    src/core/backends/anan/AnanDroopCalibrator.cpp # live, in-app DDC0 droop calibration sweep
    src/core/backends/anan/AnanDroopDefaults.cpp   # derived per-gateware droop defaults (generated data)
    src/core/backends/anan/AnanBackend.cpp   # aetherd ANAN P2 Phase 1b (IRadioBackend impl)
    src/core/backends/ReconnectBusyProbe.cpp # automatic reconnect never takes a busy HPSDR radio
    src/core/backends/anan/AnanSettings.cpp  # owned config object, "Anan" root key (Principle V)
    src/core/backends/icom/IcomProtocol.cpp  # IcomCIV Phase 0 (RS-BA1 UDP transport)
    src/core/backends/icom/CivCodec.cpp      # IcomCIV Phase 1 (CI-V command plane, transport-free)
    src/core/backends/icom/IcomMemoryCodec.cpp # profile-gated Icom radio memories (1A 00)
    src/core/backends/icom/IcomStream.cpp    # IcomCIV Phase 0 (one UDP stream + ARQ)
    src/core/backends/icom/IcomSession.cpp   # IcomCIV Phase 0 (handshake orchestration)
    src/core/backends/icom/IcomScope.cpp     # IcomCIV Phase 2 (0x27 waveform -> panadapter)
    src/core/backends/icom/IcomAudio.cpp     # IcomCIV Phase 3 (codecs + the 1364/556 split)
    src/core/backends/icom/IcomMeters.cpp    # IcomCIV Phase 4 (calibration + poll scheduler)
    src/core/backends/icom/IcomCivScheduler.cpp # RFC #4983 shared CI-V pacing + causality
    src/core/backends/icom/IcomModels.cpp    # IcomCIV Phase 5 (per-model capability table)
    src/core/backends/icom/IcomControls.cpp  # the CI-V control registry (controls.map / controls.scrub)
    src/core/backends/icom/IcomCivBackend.cpp # IcomCIV (IRadioBackend impl)
    src/core/backends/icom/IcomCivBackend_DualReceiver.cpp
    src/core/backends/icom/IcomSettings.cpp  # owned config, "Icom" root key (Principle V)
    src/core/backends/icom/IcomCredentials.cpp # password -> keychain, NEVER settings
    # Remote aetherd engines (family "aetherd", docs/aetherd-remote-backend.md):
    # the socket-free pieces build everywhere; the backend needs Qt WebSockets.
    src/core/backends/aetherd/RemoteEngineCredentials.cpp
    src/core/backends/aetherd/RemoteEngineMapping.cpp
    src/core/backends/aetherd/RemoteEngineScheduler.cpp
    src/core/backends/aetherd/RemoteEngineStore.cpp      # paired engines: settings + keychain token
    src/core/backends/aetherd/RemoteEngineDiscovery.cpp  # AETHERD-DISCOVER 1 on UDP 4996
    src/core/dsp/FftwPlannerLock.cpp # the one process-global FFTW planner lock (#5895)
    src/core/dsp/SpectralEnvelope.cpp # FFT De-comb (cepstral true envelope)
    src/core/dsp/WdspChannel.cpp
    src/core/backends/rtl/RtlCaptureTransaction.cpp
    src/core/backends/rtl/RtlReceivePipeline.cpp
    src/core/backends/rtl/RtlAudioMixer.cpp
    src/core/backends/rtl/RtlRfExtractor.cpp
    src/core/backends/rtl/RtlReceiverRegistry.cpp # RFC #5468 prepared receiver ownership; no USB dependency
    src/core/TxLinearitySettings.cpp # owned config object, "TxLinearity" root key
    src/core/terrain/TerrainAnalysis.cpp
    src/core/terrain/TerrainElevationSource.cpp
    src/core/terrain/TerrainAntennaFile.cpp
    src/core/terrain/TerrainAntennaModel.cpp
    src/core/terrain/TerrainFullWave.cpp
    src/core/terrain/TerrainProfileFile.cpp
    src/core/terrain/TerrainSettings.cpp
    src/core/terrain/TerrainWireAntennas.cpp
    src/core/terrain/TerrainWireSolver.cpp
    src/core/txlinearity/SpectrumWindow.cpp
    src/core/txlinearity/TxSpectrumAnalyzer.cpp
    src/core/txlinearity/ImdAnalyzer.cpp
    src/core/txlinearity/TxLinearitySafety.cpp
    src/core/txlinearity/TwoToneEnvelope.cpp
    src/core/txlinearity/ReferenceLimits.cpp
    src/core/txlinearity/IqStreamCapture.cpp
    src/core/txlinearity/LiveAnalyzer.cpp
    src/core/txlinearity/LiveMonitor.cpp
    src/core/txlinearity/OnAirRecorder.cpp
    src/core/txlinearity/TxLinearityController.cpp
    ${AETHER_SETTINGS_SOURCES}
    src/core/SettingsCli.cpp        # AetherSDR --config
    src/core/RadioStateMemory.cpp   # RFC #4603 client-side radio memory
    src/core/RtlSliceSettings.cpp   # RFC #5468 persistence foundation
    src/core/RtlDeviceSettings.cpp  # accepted per-device calibration and IQ controls
    src/core/GpuSelector.cpp
    src/core/FatalSignalRelease.cpp   # termination signals release the radio, any family
    src/core/HostTransmitPolicy.cpp   # whether this process offers host-keyed transmit
    src/core/QtAudioBackendGuard.cpp  # pre-QApplication: keeps Qt 6.12 off a crashing PipeWire backend
    src/core/AetherAgcController.cpp
    src/core/AetherAgcHandoff.cpp
    src/core/AgcTCalibrator.cpp
    src/core/AdaptiveFilterEngine.cpp
    src/core/OccupiedRegion.cpp
    src/core/BandStackSettings.cpp
    src/core/RadioDiscovery.cpp
    src/core/NetworkPathResolver.cpp
    src/core/TgxlConnection.cpp
    src/core/AudioSummaryLogger.cpp
    src/core/AudioFormatNegotiator.cpp
    src/core/AudioDeviceNegotiator.cpp
    src/core/AudioOutputRouter.cpp
    src/core/AetherDspModePolicy.cpp
    src/core/SharedCapturePolicy.cpp
    src/core/RxClientEffects.cpp
    src/core/RxChainRunner.cpp
    src/core/AudioEngine.cpp
    src/core/TxCaptureBuffer.cpp
    src/core/TxMicChannelNormalizer.cpp
    src/core/OsInputVolume.cpp
    src/core/TxVoiceProcessor.cpp
    src/core/ChannelStripPresets.cpp
    src/core/AetherRxProfiles.cpp
    src/core/AetherTxProfiles.cpp
    src/core/Biquad.cpp
    src/core/StereoBiquad.cpp
    src/core/ClientEq.cpp
    src/core/dsp/NrTap.cpp
    src/core/dsp/AetherAgcStage.cpp
    src/core/dsp/StereoLevelMatch.cpp
    src/core/dsp/AutoAgcThreshold.cpp
    src/core/dsp/WcpAgc.cpp
    src/core/ClientComp.cpp
    src/core/ClientGate.cpp
    src/core/ClientTube.cpp
    src/core/ClientPudu.cpp
    src/core/ClientPuduMonitor.cpp
    src/core/ClientReverb.cpp
    src/core/ClientClarity.cpp  # network-steered clarity stage ahead of Final Output
    src/core/ClientClarityJson.cpp
    src/core/dsp/ClarityEngine.cpp
    src/core/ClientCfc.cpp  # WDSP CFC multiband compressor stage (RFC #4836)
    src/core/ClientCfcJson.cpp
    src/core/ClientMultiband.cpp  # four-band compressor stage (RFC #4836)
    src/core/ClientMultibandJson.cpp
    src/core/ClientPhaseRotator.cpp
    src/core/ClientFinalLimiter.cpp
    src/core/ClientTxTestTone.cpp
    src/core/WsprBeacon.cpp
    src/core/ClientQuindarTone.cpp
    src/core/QuindarLocalSink.cpp
    src/core/CwSidetoneGenerator.cpp
    src/core/CwSidetoneQAudioSink.cpp
    src/core/CwxLocalKeyer.cpp
    src/core/IambicKeyer.cpp
    src/core/TxCoordinator.cpp
    src/core/TxProcessingSettings.cpp   # per-radio TxProcessing document (HL2 voice stages)
    src/core/TxGrantManager.cpp
    src/core/SpectralNR.cpp
    src/core/TimeFrameVoter.cpp
    src/core/WwvDecoder.cpp
    src/core/WwvbDecoder.cpp
    src/core/AetherClockEngine.cpp
    src/core/DecoderPcmAdapter.cpp
    src/core/AetherClockSettings.cpp
    src/core/MiniPanSettings.cpp
    src/core/TxOffDelaySettings.cpp
    src/core/Ctr2RelaySettings.cpp
    src/core/GreenHeronProtocol.cpp
    src/core/MicrohamTrioProtocol.cpp
    src/core/MicrohamTrioWebSocket.cpp
    src/core/MicrohamTrioSession.cpp
    src/core/MicrohamTrioTcpTransport.cpp
    src/core/PacketLossConcealment.cpp
    src/core/PerfTelemetry.cpp
    src/core/MemoryTelemetry.cpp
    src/core/RigctlProtocol.cpp
    src/core/ByteRelay.cpp
    src/core/TcpByteProxy.cpp
    src/core/RigExpertHidTransport.cpp
    src/models/AntennaAnalyzerModel.cpp
    src/core/Ctr2FirmwareUpdater.cpp
    src/core/Ctr2MaxRegistration.cpp
    src/core/CappedDownload.cpp
    src/core/Ctr2DeviceLock.cpp
    src/core/Ctr2MaxStockCatalog.cpp
    src/core/Ctr2MaxStockFirmware.cpp
    src/core/EspFirmwareCatalog.cpp
    src/core/EspFirmwareInstaller.cpp
    src/core/EspFirmwareJob.cpp
    src/core/EspFirmwareManifest.cpp
    src/core/Ctr2HidFraming.cpp
    src/core/Ctr2HidPort.cpp
    src/core/Ctr2HidThreadPort.cpp
    src/core/Ctr2UsbRelay.cpp
    src/core/TciLocalClient.h
    src/core/SmartCatProtocol.cpp
    src/core/SmartCatSession.cpp
    src/core/OtrspProtocol.cpp
    src/core/CatPort.cpp
    src/core/KiwiSdrProtocol.cpp
    src/core/KiwiSdrRedirectPolicy.cpp
    src/core/KiwiSdrCredentialStore.cpp
    src/core/KiwiSdrClient.cpp
    src/core/KiwiSdrManager.cpp
    src/core/ReceivePresentationSync.cpp
    src/core/KiwiPublicDirectory.cpp
    src/core/DxClusterClient.cpp
    src/core/DxSpotLineParser.cpp
    src/core/GoClusterSettings.cpp
    src/core/WsjtxClient.cpp
    src/core/PotaClient.cpp
    src/core/EibiClient.cpp
    src/core/EibiCodeMaps.cpp
    src/core/N1MMSpotClient.cpp
    src/core/N1MMSpotParser.cpp
    src/core/PathForecast.cpp
    src/core/PathForecastSettings.cpp
    src/core/PathForecastView.cpp
    src/core/PathForecastWeights.cpp
    src/core/PathForecastModel.cpp
    src/core/PathReportCollector.cpp
    src/core/PathReportHistory.cpp
    src/core/PathReportStore.cpp
    src/core/PropForecastClient.cpp
    src/core/SatelliteLocal.cpp           # satellite passes and Doppler (RFC #8282)
    src/core/SatelliteElementsStore.cpp   # public orbit-element cache
    src/core/SatelliteSettings.cpp        # the satellite feature's own settings object
    src/core/satcore/satcore.cpp          # SGP4, plain C++17
    src/core/PskReporterClient.cpp
    src/core/LocationAddressResolver.cpp
    src/core/MqttAntennaAlias.cpp
    src/core/MqttRotorHeading.cpp
    src/core/MqttRadioState.cpp
    src/core/MqttSettings.cpp
    src/core/AutomationBridgeSettings.cpp
    src/core/SpotCommandPolicy.cpp
    src/core/SpotModeResolver.cpp
    src/core/TciIoWorker.cpp
    src/core/TciClient.h
    src/core/TciServer.cpp
    src/models/DaxReceiveModel.cpp
    src/core/TciRxConverter.cpp
    src/core/TciIqDecimator.cpp
    src/core/TciPeerProcess.cpp
    src/core/TciProtocol.cpp
    src/core/TciRoutingState.cpp
    src/core/TciExtensionSet.cpp
    src/core/TciHl2Extension.cpp
    src/core/TciExtensionNotice.cpp
    src/core/TciTxPassbandExtension.cpp
    src/core/TciRxGainExtension.cpp
    src/core/TciAntennaExtension.cpp
    src/core/TciSpanExtension.cpp
    src/core/TciTxPowerExtension.cpp
    src/core/RadioCertification.cpp
    src/core/TciTrxMap.cpp
    src/core/MqttClient.cpp
    src/core/PgxlConnection.cpp
    src/core/AcomProtocol.cpp
    src/core/AcomConnection.cpp
    src/core/SpeProtocol.cpp
    src/core/SpeLegacyProtocol.cpp
    src/core/SpeConnection.cpp
    src/models/Kxpa100RadioAssociation.cpp
    src/models/Kxpa100RadioAssociation.h
    src/models/Kat500TxController.cpp
    src/models/Kat500TxController.h
    src/models/TgxlTxController.cpp
    src/models/TgxlTxController.h
    src/models/Kxpa100Model.cpp
    src/models/Kxpa100Model_Maintenance.cpp
    src/models/Kat500Model.cpp
    src/core/Kxpa100Protocol.cpp
    src/core/Kxpa100Maintenance.cpp
    src/core/Kat500Protocol.cpp
    src/core/Kat500Maintenance.cpp
    src/core/Kpa500Protocol.cpp
    src/core/Kpa500Maintenance.cpp
    src/core/Kpa500FaultHistory.cpp
    src/core/Kpa500Connection.cpp
    src/core/VkampProtocol.cpp
    src/core/VkampConnection.cpp
    src/core/Kpa1500Protocol.cpp
    src/core/Kpa1500Connection.cpp
    src/core/Kpa1500Discovery.cpp
    src/core/RfkitProtocol.cpp
    src/core/RfkitConnection.cpp
    src/core/LpMeterProtocol.cpp
    src/core/LpMeterConnection.cpp
    src/core/Lp500Protocol.cpp
    src/core/Lp500Connection.cpp
    src/core/FirmwareUploader.cpp
    src/core/WaveformInstaller.cpp
    src/core/TailnetShimClient.cpp    # in-radio tailnet shim provisioning API (prototype)
    src/core/TailnetShimTokenStore.cpp
    src/core/TailnetShimDownloader.cpp  # pinned, SHA-256-verified image download (RFC #6271 D2)
    src/core/RadioHealthClient.cpp    # radio health agent readout (tools/radio-health)
    src/core/GpsdSkyClient.cpp        # AetherGPS sky view: gpsd on the radio (tools/aether-gps)
    src/core/AetherGpsPackage.cpp     # the bundled AetherGPS packages and their pins
    src/core/RadioAgentClient.cpp     # shared client + spot feed for the receivers below
    src/core/WsprAgent.cpp            # WSPR receiver on the radio (tools/wspr-agent)
    src/core/WsprAgentClient.cpp
    src/core/Ft8Agent.cpp             # FT8 receiver on the radio (tools/ft8-agent), RFC #7114
    src/core/Ft8AgentClient.cpp
    src/core/TailnetLinkTelemetry.cpp   # link telemetry from the shim, for Network Diagnostics
    src/core/WaveformUploadState.cpp
    src/core/LegacyWaveformPackage.cpp
    src/core/DiversityIqPair.cpp
    src/core/DiversitySteering.cpp
    src/core/EscAutopilot.cpp
    src/core/DigitalVoiceModeRegistry.cpp
    src/core/DigitalVoiceWaveformTelemetry.cpp
    src/core/DigitalVoiceWaveformProcess.cpp
    src/core/DvkWavConverter.cpp
    src/core/DvkWavTransfer.cpp
    src/core/weather/OperaRadarImage.cpp
    src/core/VoiceKeyerWavDecoder.cpp
    src/core/VoiceKeyerSettings.cpp
    src/core/LocalVoiceKeyerStore.cpp
    src/core/LocalWavPlayer.cpp
    src/core/GeneratedAudioTransmitter.cpp
    src/core/VoiceKeyerTxRoute.cpp
    src/core/ZipArchive.cpp
    src/core/ProfileTransfer.cpp
    src/core/QsoRecorder.cpp
    src/core/QsoPcmConverter.cpp
    src/core/QsoWavFormat.cpp
    src/core/QsoWavPlayback.cpp
    src/core/FirmwareStager.cpp
    src/core/MsiFirmwareMetadata.cpp
    src/core/UpdateChecker.cpp
    src/core/UpdateSettings.cpp
    src/core/UpdateReleaseNotes.cpp
    src/core/UpdateStager.cpp
    src/core/UpdateInstaller.cpp
    src/core/UpdateController.cpp
    src/core/LinuxInstall.cpp
    src/core/BundledRuntime.cpp
    src/core/MacInstall.cpp
    src/core/NetworkDiagnostics.cpp
    src/core/WindowsFirewall.cpp
    src/core/OleCompoundFile.cpp
    src/core/CabExtractor.cpp
    src/core/RNNoiseFilter.cpp
    src/core/SpecbleachFilter.cpp
    src/core/CwDecoder.cpp
    src/core/TuningEstimator.cpp # CW tuning indicator: tone offset + confidence (#1494)
    src/core/CwCallsignSpotter.cpp
    src/core/CallsignInfo.cpp
    src/core/QrzClient.cpp
    src/core/CallsignLookupService.cpp
    src/core/RttyDecoder.cpp
    src/core/FldigiRttyDemod.cpp
    src/core/FldigiRttyMod.cpp
    src/core/RttyTxStream.cpp
    src/core/RttyTxSettings.cpp
    src/core/RttyTxRoute.cpp
    src/core/DeepRttyEngine.cpp
    src/core/VoiceSignalDetector.cpp
    src/core/SpectrogramBuffer.cpp
    src/core/SignalClassifier.cpp
    src/core/Resampler.cpp
    src/core/ReceiverAudioMixer.cpp
    src/core/NvidiaAfxFilter.cpp
    src/core/NvidiaAfxPack.cpp
    src/core/DeepFilterFilter.cpp
    src/core/NnrFilter.cpp
    src/core/RADEV2Engine.cpp                # RADE V2 codec core (ENABLE_RADE_V2)
    src/core/RadeV2Controller.cpp            # RAD2 lifecycle + TX sequence (ENABLE_RADE_V2)
    src/core/AsyncLogWriter.cpp
    src/core/LogManager.cpp
    src/core/SupportBundle.cpp
    src/core/ExternalFilePath.cpp
    src/core/IssueReport.cpp
    src/core/SystemInfo.cpp
    src/core/SystemInfoCollector.cpp
    src/core/ThreadName.cpp
    src/core/SystemInventory.cpp
    src/core/DeviceDiagnostics.cpp
    src/core/SerialPortController.cpp
    src/core/SerialOpenError.cpp
    src/core/FlexControlManager.cpp
    src/core/OpusCodec.cpp
    src/core/CtyDatParser.cpp
    src/core/AdifParser.cpp
    src/core/DxccWorkedStatus.cpp
    src/core/WorkedBefore.cpp
    src/core/DxccColorProvider.cpp
    src/core/SleepInhibitor.cpp
    src/core/LocalMemoryBank.cpp
    src/core/LocalMemoryStore.cpp
    src/core/MemoryCsvCompat.cpp
    src/core/MemoryFieldValues.cpp
    src/core/NetRecurrence.cpp
    src/core/NetSchedulePlanner.cpp
    src/core/NetScheduleStore.cpp
    src/core/NetScheduleService.cpp
    src/core/NetScheduler.cpp
    src/core/CquamDemodulator.cpp
    src/core/WfmDemodulator.cpp
    src/core/WfmDsp.cpp
    src/core/CquamDsp.cpp
    src/core/WaveOutWriter.cpp
    src/core/tnc/Ax25AudioCapture.cpp
    src/core/tnc/AetherAx25LibmodemShim.cpp
    src/core/tnc/HdlcCodec.cpp
    src/core/tnc/Ax25FrameFormatter.cpp
    src/core/tnc/Ax25.cpp
    src/core/tnc/Ax25Connection.cpp
    src/core/tnc/HeardList.cpp
    src/core/tnc/KissFraming.cpp
    src/core/tnc/KissTncServer.cpp
    src/core/tnc/AnsiTerminalBuffer.cpp
    src/core/tnc/AgwpeFraming.cpp
    src/core/tnc/AgwpeServer.cpp
    src/core/tnc/AgwpeService.cpp
    src/core/tnc/TncTerminal.cpp
    src/core/hfgateway/ModemHostProtocol.cpp
    src/core/hfgateway/ModemHostSession.cpp
    src/core/hfgateway/ModemHostClient.cpp
    src/core/hfgateway/HfGatewayConfig.cpp
    src/core/hfgateway/HfGatewaySettings.cpp
    src/models/HfGatewayModemModel.cpp
    src/core/pms/PmsMailbox.cpp
    src/core/aprs/AprsPacket.cpp
    src/core/aprs/AprsStationList.cpp
    src/core/aprs/AprsMessenger.cpp
    src/core/aprs/AprsBeacon.cpp
    src/core/aprs/AprsSettings.cpp
    src/core/aprs/AprsFillInDigipeater.cpp
)
# ClarityEngine runs on the TX audio thread every 8 ms. GCC's -O2 cost model
# leaves its matrix and filter loops scalar, which doubles the time per hop;
# -O3 reassociates nothing, so the output is the same.
set_source_files_properties(src/core/dsp/ClarityEngine.cpp PROPERTIES COMPILE_OPTIONS
    "$<$<AND:$<CXX_COMPILER_ID:GNU>,$<NOT:$<CONFIG:Debug>>>:-O3>")

if(APPLE)
    list(APPEND CORE_SOURCES src/core/VirtualAudioBridge.cpp src/core/MacMicPermission.mm
                             src/core/AppActivity.mm)
elseif(UNIX)
    # Linux DAX uses PulseAudio pipe modules via pactl (works with PipeWire too).
    # When libpipewire-0.3 dev headers are present we additionally compile a
    # native pw_stream-based RX source for sub-100ms DAX RX latency.
    list(APPEND CORE_SOURCES src/core/PipeWireAudioBridge.cpp)
    set(HAVE_PIPEWIRE TRUE)
    pkg_check_modules(PIPEWIRE_NATIVE libpipewire-0.3)
    if(PIPEWIRE_NATIVE_FOUND)
        list(APPEND CORE_SOURCES
            src/core/PipeWireNativeContext.cpp
            src/core/PipeWireNativeRxSource.cpp
        )
        set(HAVE_PIPEWIRE_NATIVE TRUE)
    endif()
endif()
if(WIN32)
    list(APPEND CORE_SOURCES src/core/AppActivity_win.cpp)
endif()

set(MODEL_SOURCES
    src/models/RadioSwrValidityFilter.cpp
    src/models/DecoderAudioModel.cpp
    src/models/Ax25ReceiveModel.cpp
    src/models/TuningIndicatorModel.cpp # CW tuning indicator (#1494)
    src/models/Ft8FrequencyList.cpp
    src/models/Ft8ToolConfig.cpp
    src/models/Ft8HighlightSchemes.cpp
    src/models/Ft8FalseDecodeFilter.cpp
    src/models/Ft8DecodeFilter.cpp
    src/models/Ft8Highlighter.cpp
    src/models/Ft8Alerts.cpp
    src/models/Ft8AlertPlayer.cpp
    src/models/Ft8LotwUsers.cpp
    src/models/Ft8Saver.cpp
    src/models/Ft8ReplayFile.cpp
    src/models/Ft8Decoder.h
    src/models/Ft8Jt9Decoder.cpp
    src/models/Ft8Jt9Decoder.h
    src/models/Ft8Jt9Ipc.h
    src/models/Ft8ReceiveModel.cpp
    src/models/Ft8Jt9Version.cpp
    src/models/Data2gReceiveModel.cpp
    src/models/Data2gSessionModel.cpp
    src/models/AprsDigipeaterModel.cpp
    src/models/Nr2SettingsModel.cpp
    src/models/Rn2SettingsModel.cpp
    src/models/RadioModel_ReceiveData.cpp
    src/models/RadioModel.cpp
    src/models/RadioModel_DaxTx.cpp
    src/models/RadioModel_Setup.cpp
    src/models/RadioModel_TransmitServices.cpp
    src/models/RadioModel_SetupObservations.cpp
    src/models/RadioModel_SessionControls.cpp
    src/models/RadioModel_Administration.cpp
    src/models/RadioModel_Utilities.cpp
    src/models/MemoryAutomation.cpp
    src/models/RadioModel_StoredControls.cpp
    src/models/RadioModel_RadioObservations.cpp
    src/models/RadioModel_TransferControls.cpp
    src/models/RadioModel_WaveformEnv.cpp
    src/models/RadioModel_WaveformSession.cpp
    src/models/RadioModel_Predistortion.cpp
    src/models/RadioModel_NtpSources.cpp
    src/models/RadioModel_SliceLifecycle.cpp
    src/models/RadioModel_SliceObservations.cpp
    src/models/RadioModel_DigitalVoice.cpp
    src/models/RadioModel_DisplayObservations.cpp
    src/models/RadioModel_PanControls.cpp
    src/models/RadioModel_AudioControls.cpp
    src/models/RadioModel_TxCoordinator.cpp
    src/models/RadioModel_TxTimeout.cpp
    src/models/TxTimeoutGuard.cpp
    src/models/HostCwTextKeyer.cpp
    src/models/HostCwTextEngine.cpp
    src/models/TxController.cpp
    src/models/DeclaredBands.cpp
    src/models/RadioSession.cpp
    src/models/ReceiverSlotCount.cpp
    src/models/ModelCapabilities.cpp
    src/models/AntennaAliasStore.cpp
    src/models/SliceModel.cpp
    src/models/PanadapterModel.cpp
    src/models/MeterModel.cpp
    src/models/TunerModel.cpp
    src/models/AmpModel.cpp
    src/models/PassiveAmpModel.cpp
    src/models/TransmitModel.cpp
    src/models/EqualizerModel.cpp
    src/models/TnfModel.cpp
    src/models/UsbCableModel.cpp
    src/models/CquamModel.cpp
    src/models/TxLinearityModel.cpp
    src/models/AetherPDModel.cpp
    src/models/DiversityModel.cpp
    src/models/EscMemory.cpp
    src/models/OnAirMonitor.cpp
    src/models/RecordingSender.cpp
    src/models/TxLinearityRun.cpp
    src/models/DaxIqChannelLease.cpp
    src/models/DaxIqModel.cpp
    src/models/SpotModel.cpp
    src/models/PathForecastLayerModel.cpp
    src/models/TerrainAnalysisModel.cpp
    src/models/CwxModel.cpp
    src/models/DvkModel.cpp
    src/models/VoiceKeyer.cpp
    src/models/LocalVoiceKeyer.cpp
    src/models/VoiceKeyerController.cpp
    src/models/NavtexModel.cpp
    src/models/FlexWaveformModel.cpp
    src/models/DStarModel.cpp
    src/models/DigitalVoiceWaveformHistory.cpp
    src/models/BandSettings.cpp
    src/models/BandPlanManager.cpp
    src/models/ClientTransverter.cpp
    src/models/XvtrPolicy.cpp
    src/models/AntennaGeniusModel.cpp
    src/models/AntennaGeniusSettingsFile.cpp
    src/models/GreenHeronModel.cpp
    src/models/MicrohamTrioModel.cpp
    src/models/MicrohamTrioRadioLink.cpp
    src/models/AetherClockModel.cpp
    src/models/Ctr2ProxyModel.cpp
    src/models/FirmwareInstallModel.cpp
)

# Vendored QGeoView (LGPL-3.0) — slippy-map widget for the common
# mapping engine (PSK Reporter map, future APRS map). Patched per
# third_party/QGeoView/AETHERSDR-PATCHES.md.
add_subdirectory(third_party/QGeoView/lib EXCLUDE_FROM_ALL)

set(GUI_SOURCES
    src/gui/ControlAvailabilityRegistry.cpp
    src/gui/TxLinearityPanel.cpp
    src/gui/TxLinearityReport.cpp
    src/gui/TxLinearityReportView.cpp
    src/gui/TxPowerBar.cpp
    src/gui/TxLinearityLiveView.cpp
    src/gui/TxLinearitySpectrumView.cpp
    src/gui/MainWindow.cpp
    src/gui/MainWindowHelpers.cpp
    src/gui/WindowGeometryRestore.cpp
    src/gui/WindowShowState.cpp
    src/gui/MainWindow_Controllers.cpp
    src/gui/MainWindow_DspApplets.cpp
    src/gui/MainWindow_Menus.cpp
    src/gui/MainWindow_Session.cpp
    src/gui/MainWindow_Shortcuts.cpp
    src/gui/MainWindow_ControlActions.cpp
    src/gui/ControlActionRegistry.cpp
    src/gui/ShortcutTooltips.cpp
    src/gui/MainWindow_DigitalModes.cpp
    src/gui/MainWindow_Spots.cpp
    src/gui/MainWindow_SwrSweep.cpp
    src/gui/MainWindow_AetherClock.cpp
    src/gui/MainWindow_Wiring.cpp
    src/gui/MainWindow_Workspace.cpp
    src/gui/MainWindow_Nets.cpp
    src/gui/MainWindow_Callsign.cpp
    src/gui/MainWindow_ReceiveSync.cpp
    src/gui/MainWindow_KiwiSdr.cpp
    src/gui/map/CityLightsItem.cpp
    src/gui/map/CityLightsSource.cpp
    src/gui/map/OperaRadarNetwork.cpp
    src/gui/map/LibreRadarNetwork.cpp
    src/gui/map/RegionalRadarComposite.cpp
    src/gui/map/WeatherRadarController.cpp
    src/gui/map/WeatherRadarLegend.cpp
    src/gui/map/MapDisplayWidget.cpp
    src/gui/map/MapProviderNetworkAccessManager.cpp
    src/gui/map/GlobeMapView.cpp
    src/gui/map/MapView.cpp
    src/gui/map/MapMarkerBatchItem.cpp
    src/gui/map/MapMarkerItem.cpp
    src/gui/map/MapPathBatchItem.cpp
    src/gui/map/PathForecastHeat.cpp
    src/gui/map/PathForecastPathItem.cpp
    src/gui/map/PathForecastRoute.cpp
    src/gui/map/MapTerminatorItem.cpp
    src/gui/map/WeatherRadarPlaybackItem.cpp
    src/gui/map/WeatherRadarSource.cpp
    src/gui/map/WeatherRadarTileLayer.cpp
    src/gui/PathForecastCaption.cpp
    src/gui/PathForecastFeature.cpp
    src/gui/PathForecastTable.cpp
    src/gui/PskReporterMapDialog.cpp
    src/gui/GpsLocationDialog.cpp
    src/gui/GpsSkyPlot.cpp
    src/gui/AetherGpsTools.cpp
    src/gui/AgcCalibrationDialog.cpp
    src/gui/AudioDeviceChangeDialog.cpp
    src/gui/WfmDeviceDialog.cpp
    src/gui/ConnectionPanel.cpp
    src/gui/ClientDisconnectDialog.cpp
    src/gui/ConnectedStationsDialog.cpp
    src/gui/PanadapterMessageOverlay.cpp
    src/gui/PanadapterMessageOverlay.h
    src/gui/AgentControlBadge.h
    src/gui/StatusBarCompactLabel.h
    src/gui/StatusBarDateTimeWidget.cpp
    src/gui/StatusBarDateTimeWidget.h
    src/gui/StatusBarMessageOverlay.h
    src/gui/PanadapterRenderScheduler.cpp
    src/gui/WindowRepaintScheduler.cpp
    src/gui/SpectrumWidget.cpp
    src/gui/SpectrumWidget_TimeMarkers.cpp
    src/gui/WaterfallHistoryBuffer.cpp
    src/gui/FrontEndOverloadIndicator.cpp
    src/gui/SpectrumOverlayMenu.cpp
    src/gui/SpectrumOverlayWheelGuard.cpp
    src/gui/DssRenderer.cpp
    src/gui/FrequencyEntryParser.cpp
    src/gui/SliceColorManager.cpp
    src/gui/SliceLabel.cpp
    src/gui/VfoWidget.cpp
    src/gui/VfoFlagGlass.cpp
    src/gui/PanMenuGlass.cpp
    src/gui/DspAdvancedControls.cpp
    src/gui/TuningIndicatorBar.cpp # CW tuning indicator bar in the VFO flag (#1494)
    src/gui/VfoDisplayDefaults.cpp
    src/gui/SplitAudioProfile.cpp
    src/gui/SmartMtrWidget.cpp
    src/gui/SmartMtrConfig.cpp
    src/gui/MeterViewController.cpp
    src/gui/FirmwareUpdateCard.cpp
    src/gui/CanonPrompt.cpp
    src/gui/RadioSetupDialog.cpp
    src/gui/NtpSourcesPage.cpp
    src/gui/RtlReceiverSettingsWidget.cpp
    src/gui/RadioSetupDialog_Peripherals.cpp
    src/gui/NetworkDiagnosticsDialog.cpp
    src/gui/SystemInfoDialog.cpp
    src/gui/Ax25HfPacketDecodeDialog.cpp
    src/gui/TncTerminalWidget.cpp
    src/gui/AprsRateGraph.cpp
    src/gui/DStarAccessibility.cpp
    src/gui/DStarModemPage.cpp
    src/gui/Data2gMonitorPage.cpp
    src/gui/HfGatewayPage.cpp
    src/gui/AprsMessagesDialog.cpp
    src/gui/Ft8Window.cpp
    src/gui/Ft8InputMeter.cpp
    src/gui/Ft8ConfigDialog.cpp
    src/gui/Ft8WaterfallWidget.cpp
    src/gui/AprsSymbolIcons.cpp
    src/gui/FlexControlDialog.cpp
    src/gui/PropDashboardDialog.cpp
    src/gui/MemoryCommands.cpp
    src/gui/MemoryBrowsePanel.cpp
    src/gui/MemoryDialog.cpp
    src/gui/NetSchedulerDialog.cpp
    src/gui/NetReminderBanner.cpp
    src/gui/SpotSettingsDialog.cpp
    src/gui/AetherRxDialog.cpp
    src/gui/StagePage.cpp
    src/gui/StageTabBar.cpp
    src/gui/RxPlaybackTransmitter.cpp
    src/gui/AetherRxSettingsDialog.cpp
    src/gui/AetherTxSettingsDialog.cpp
    src/gui/AetherDspWidget.cpp
    src/gui/AetherDspWidgetLight.cpp
    src/gui/NrView.cpp
    src/gui/GateView.cpp
    src/gui/CompactMetrics.cpp
    src/gui/ModeFilterPresets.cpp
    src/gui/ModemChrome.cpp
    src/gui/NrGainStrip.cpp
    src/gui/UpdatesWindow.cpp
    src/gui/WaveformsDialog.cpp
    src/gui/WaveformEnvironmentDialog.cpp
    src/gui/TailnetShimDialog.cpp
    src/gui/WsprConfigureWindow.cpp
    src/gui/Ft8ConfigureWindow.cpp
    src/gui/ReceiverDaxCombo.cpp
    src/gui/QrCodeImage.cpp
    src/gui/ClientRxDspApplet.cpp
    src/gui/DragValuePopup.cpp
    src/gui/DspParamPopup.cpp
    src/gui/DxClusterDialog.cpp
    src/gui/DxClusterStartupCommandsDialog.cpp
    src/gui/CallsignCard.cpp
    src/gui/CallsignLookupDialog.cpp
    src/gui/TerrainAnalysisWindow.cpp
    src/gui/TerrainGainView.cpp
    src/gui/TerrainInstruments.cpp
    src/gui/TerrainSceneView.cpp
    src/gui/CwxPanel.cpp
    src/gui/BandStackPanel.cpp
    src/gui/BandscopeDialog.cpp
    src/gui/FramelessWindowTitleBar.cpp
    src/gui/FramelessResizer.cpp
    src/gui/PanFloatingWindow.cpp
    src/gui/DvkPanel.cpp
    src/gui/AmpApplet.cpp
    src/gui/AcomApplet.cpp
    src/gui/SpeApplet.cpp
    src/gui/Kxpa100Applet.cpp
    src/gui/Kat500Applet.cpp
    src/gui/Kxpa100AdvancedWidget.cpp
    src/gui/Kat500AdvancedWidget.cpp
    src/gui/Kpa500Applet.cpp
    src/gui/Kpa500AdvancedWidget.cpp
    src/gui/SpeLcdWidget.cpp
    src/gui/VkampApplet.cpp
    src/gui/PassiveAmpApplet.cpp
    src/gui/PassiveAmpSettingsWidget.cpp
    src/gui/Kpa1500Applet.cpp
    src/gui/RfkitApplet.cpp
    src/gui/LpMeterApplet.cpp
    src/gui/LpMeterSettingsDialog.cpp
    src/gui/Lp500MeterApplet.cpp
    src/gui/Ctr2ProxyPanel.cpp
    src/gui/FirmwareInstallDialog.cpp
    src/gui/MeterApplet.cpp
    src/gui/ProfileSwitcherApplet.cpp
    src/gui/RadeApplet.cpp
    src/gui/HealthApplet.cpp
    src/gui/PersistentDialog.cpp
    src/gui/GlassGround.cpp
    src/gui/GlassMenus.cpp
    src/gui/GlassControls.cpp
    src/gui/GlassPopups.cpp
    src/gui/AetherLabWidget.cpp
    src/gui/CanonWindow.cpp
    src/gui/CanonMessageBox.cpp
    src/gui/CanonSurface.cpp
    src/gui/PanadapterHeader.cpp
    src/gui/FramelessMessageBox.cpp
    src/gui/MicInputLevelController.cpp
    src/gui/ProfileManagerDialog.cpp
    src/gui/RadioMessagePresenter.cpp
    src/gui/SettingsBrowserDialog.cpp
    src/gui/ProfileImportExportDialog.cpp
    src/gui/TxBandDialog.cpp
    src/gui/PanadapterApplet.cpp
    src/gui/MiniPanScope.cpp
    src/gui/MiniPanApplet.cpp
    src/gui/MiniPanSettingsDialog.cpp
    src/gui/MiniPanTrace.cpp
    src/gui/RangeSlider.cpp
    src/gui/PanadapterStack.cpp
    src/gui/FloatingRestoreMarkers.cpp
    src/gui/PanLayoutDialog.cpp
    src/gui/AppletPanel.cpp
    src/gui/KiwiSdrApplet.cpp
    src/gui/KiwiPublicReceiverPicker.cpp
    src/gui/FavoritesPickerDialog.cpp
    src/gui/RxApplet.cpp
    src/gui/BandApplet.cpp
    src/gui/AdaptiveFilterControls.cpp
    src/gui/FilterPassbandWidget.cpp
    src/gui/AnalogMeterFaceTheme.cpp
    src/gui/MultiScaleMeterFace.cpp
    src/gui/SMeterGeometry.cpp
    src/gui/SMeterSettingsDialog.cpp
    src/gui/SMeterWidget.cpp
    src/gui/CrossNeedleMeterGeometry.cpp
    src/gui/CrossNeedleMeterWidget.cpp
    src/gui/CrossNeedleRangeSelector.cpp
    src/gui/CrossNeedleMeterApplet.cpp
    src/gui/CrossNeedleMeterSettings.cpp
    src/gui/VuMeterSettings.cpp
    src/gui/NewInstallDefaults.cpp
    src/gui/TunerApplet.cpp
    src/gui/AccessoryPanelWidgets.cpp
    src/gui/TxApplet.cpp
    src/gui/AtuPreTuneDialog.cpp
    src/gui/SwrSweepLicenseDialog.cpp
    src/gui/PhoneCwApplet.cpp
    src/gui/PhoneApplet.cpp
    src/gui/EqApplet.cpp
    src/gui/WaveApplet.cpp
    src/gui/WaveformScopeModel.cpp
    src/gui/WaveformWidget.cpp
    src/gui/AetherClockApplet.cpp
    src/gui/WfmApplet.cpp
    src/gui/PureSignalApplet.cpp
    src/gui/TxProcApplet.cpp
    src/gui/WfmLockScope.cpp
    src/gui/ClockAlignmentWidget.cpp
    src/gui/ClientEqApplet.cpp
    src/gui/ClientEqCurveWidget.cpp
    src/gui/ClientEqEditor.cpp
    src/gui/ClientEqEditorCanvas.cpp
    src/gui/StripEqPanel.cpp
    src/gui/ClientEqFftAnalyzer.cpp
    src/gui/Ctr2AudioSpectrumFeeder.cpp
    src/gui/ClientEqIconRow.cpp
    src/gui/ClientEqOutputFader.cpp
    src/gui/ClientLevelMeter.cpp
    src/gui/ClientEqParamRow.cpp
    src/gui/ClientChainApplet.cpp
    src/gui/ClientChainWidget.cpp
    src/gui/StripChainWidget.cpp
    src/gui/StripRxOutputPanel.cpp
    src/gui/ClientRxChainWidget.cpp
    src/gui/EditorFramelessTitleBar.cpp
    src/gui/StageEditorGlass.cpp
    src/gui/containers/ContainerManager.cpp
    src/gui/containers/ContainerTitleBar.cpp
    src/gui/containers/ContainerWidget.cpp
    src/gui/containers/FloatingContainerWindow.cpp
    src/gui/workspace/CanvasInteraction.cpp
    src/gui/workspace/CanvasItemFrame.cpp
    src/gui/workspace/CanvasLayout.cpp
    src/gui/workspace/ClassicLayout.cpp
    src/gui/workspace/WorkspaceCanvas.cpp
    src/gui/workspace/WorkspaceController.cpp
    src/gui/workspace/WorkspaceDocument.cpp
    src/gui/workspace/WorkspaceGeometry.cpp
    src/gui/workspace/WorkspaceMigration.cpp
    src/gui/workspace/WorkspaceStore.cpp
    src/gui/workspace/WorkspaceWindow.cpp
    src/gui/ClientCompApplet.cpp
    src/gui/ClientCompCurveWidget.cpp
    src/gui/ClientCompKnob.cpp
    src/gui/ClientGateApplet.cpp
    src/gui/DemoApplet.cpp                # demo mode — noise-scene control tile (RFC #4288)
    src/gui/ClientGateCurveWidget.cpp
    src/gui/ClientGateEditor.cpp
    src/gui/AetherAgcView.cpp
    src/gui/DiversityLevelsView.cpp
    src/gui/DiversityView.cpp
    src/gui/AgcKneeView.cpp
    src/gui/StripAgcPanel.cpp
    src/gui/StripDiversityPanel.cpp
    src/gui/StripGatePanel.cpp
    src/gui/ClientGateLevelView.cpp
    src/gui/ClientTubeApplet.cpp
    src/gui/ClientTubeCurveWidget.cpp
    src/gui/ClientTubeEditor.cpp
    src/gui/CfcView.cpp
    src/gui/CompView.cpp
    src/gui/OutputView.cpp
    src/gui/EqView.cpp
    src/gui/ExciterView.cpp
    src/gui/CrossoverStrip.cpp
    src/gui/MultibandView.cpp
    src/gui/ReverbView.cpp
    src/gui/StageControls.cpp
    src/gui/LightCombo.cpp
    src/gui/StageLight.cpp
    src/gui/StageView.cpp
    src/gui/TubeView.cpp
    src/gui/StripTubePanel.cpp
    src/gui/ClientPuduApplet.cpp
    src/gui/ClientPuduEditor.cpp
    src/gui/StripPuduPanel.cpp
    src/gui/ClientReverbApplet.cpp
    src/gui/StripReverbPanel.cpp
    src/gui/AetherVoiceDial.cpp
    src/gui/StripAetherVoicePanel.cpp
    src/gui/ClientCfcApplet.cpp
    src/gui/ClientCfcCurveWidget.cpp
    src/gui/StripCfcPanel.cpp
    src/gui/ClientMultibandApplet.cpp
    src/gui/StripMultibandPanel.cpp
    src/gui/StripWaveformPanel.cpp
    src/gui/StripFinalOutputPanel.cpp
    src/gui/AetherialAudioStrip.cpp
    src/gui/PooDooLogo.cpp
    src/gui/ClientCompLimiterButton.cpp
    src/gui/ClientCompMeter.cpp
    src/gui/ClientCompThresholdFader.cpp
    src/gui/ClientCompEditor.cpp
    src/gui/ClientCompEditorCanvas.cpp
    src/gui/StripCompPanel.cpp
    src/gui/CatControlApplet.cpp
    src/gui/DaxApplet.cpp
    src/gui/TciApplet.cpp
    src/gui/DaxIqApplet.cpp
    src/gui/MqttApplet.cpp
    src/gui/MqttSettingsDialog.cpp
    src/gui/MeterSlider.cpp
    src/gui/PhaseKnob.cpp
    src/gui/AntennaGeniusApplet.cpp
    src/gui/AntennaGeniusSetupDialog.cpp
    src/gui/TunerGeniusSetupDialog.cpp
    src/gui/PowerGeniusSetupDialog.cpp
    src/gui/ShackSwitchApplet.cpp
    src/gui/SatelliteApplet.cpp
    src/gui/GreenHeronApplet.cpp
    src/gui/TitleBar.cpp
    src/gui/CanonStatusBar.cpp
    src/gui/RoundedMenu.cpp
    src/gui/StatusIndicator.cpp
    src/gui/BrandMark.cpp
    src/gui/RadioTabBar.cpp
    src/gui/WindowCaptionButtons.cpp
    src/gui/SupportDialog.cpp
    src/gui/IssueReportDialog.cpp
    src/gui/ResetSettingsPrompts.cpp
    src/gui/SliceTroubleshootingDialog.cpp
    src/gui/RadioHealthDialog.cpp
    src/gui/KeyboardMapWidget.cpp
    src/gui/ShortcutDialog.cpp
    src/gui/MultiFlexDialog.cpp
    src/gui/Nr2WisdomDialog.cpp
    src/gui/HelpDialog.cpp
    src/gui/WhatsNewDialog.cpp
    src/gui/ThemeEditorDialog.cpp
    src/gui/ThemeInspector.cpp
    src/gui/GradientEditorDialog.cpp
    src/gui/TokenEditorWidget.cpp
    src/gui/CompactColorPicker.cpp
    src/gui/ImageFileDialog.cpp
)

# Bundled RNNoise (Mozilla/Xiph BSD-3) — client-side neural noise suppression
set(RNNOISE_DIR ${CMAKE_SOURCE_DIR}/third_party/rnnoise)
set(RNNOISE_SOURCES
    ${RNNOISE_DIR}/src/denoise.c
    ${RNNOISE_DIR}/src/celt_lpc.c
    ${RNNOISE_DIR}/src/kiss_fft.c
    ${RNNOISE_DIR}/src/pitch.c
    ${RNNOISE_DIR}/src/rnn.c
    ${RNNOISE_DIR}/src/nnet.c
    ${RNNOISE_DIR}/src/nnet_default.c
    ${RNNOISE_DIR}/src/rnnoise_data.c
    ${RNNOISE_DIR}/src/rnnoise_tables.c
    ${RNNOISE_DIR}/src/parse_lpcnet_weights.c
)
set(RNNOISE_INCLUDE_DIRS
    ${RNNOISE_DIR}/include
    ${RNNOISE_DIR}/src
)
if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64|i[3-6]86")
    list(APPEND RNNOISE_SOURCES
        ${RNNOISE_DIR}/src/x86/x86cpu.c
        ${RNNOISE_DIR}/src/x86/x86_dnn_map.c
        ${RNNOISE_DIR}/src/x86/nnet_sse4_1.c
        ${RNNOISE_DIR}/src/x86/nnet_avx2.c
    )
    list(APPEND RNNOISE_INCLUDE_DIRS ${RNNOISE_DIR}/src/x86)
endif()

# Suppress warnings and set include paths for bundled C code
set_source_files_properties(${RNNOISE_SOURCES} PROPERTIES
    INCLUDE_DIRECTORIES "${RNNOISE_INCLUDE_DIRS}"
)
# x86 RTCD (runtime CPU detection) + per-file SIMD flags
if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64|i[3-6]86")
    if(MSVC)
        # MSVC: uses _MSC_VER path in x86cpu.c (intrin.h), no CPU_INFO_BY_C needed
        # MSVC doesn't need -msse4.1/-mavx flags — intrinsics are always available
        set_source_files_properties(${RNNOISE_SOURCES} PROPERTIES
            COMPILE_FLAGS "/w /DRNN_ENABLE_X86_RTCD=1"
        )
        set_source_files_properties(${RNNOISE_DIR}/src/x86/nnet_sse4_1.c PROPERTIES
            COMPILE_FLAGS "/w /DRNN_ENABLE_X86_RTCD=1 /D__SSE4_1__"
        )
        set_source_files_properties(${RNNOISE_DIR}/src/x86/nnet_avx2.c PROPERTIES
            COMPILE_FLAGS "/w /DRNN_ENABLE_X86_RTCD=1 /arch:AVX2 /D__AVX2__"
        )
    else()
        # GCC/Clang: use cpuid.h intrinsic and per-file ISA flags
        set_source_files_properties(${RNNOISE_SOURCES} PROPERTIES
            COMPILE_FLAGS "-w -DRNN_ENABLE_X86_RTCD=1 -DCPU_INFO_BY_C=1"
        )
        set_source_files_properties(${RNNOISE_DIR}/src/x86/nnet_sse4_1.c PROPERTIES
            COMPILE_FLAGS "-w -DRNN_ENABLE_X86_RTCD=1 -DCPU_INFO_BY_C=1 -msse4.1"
        )
        set_source_files_properties(${RNNOISE_DIR}/src/x86/nnet_avx2.c PROPERTIES
            COMPILE_FLAGS "-w -DRNN_ENABLE_X86_RTCD=1 -DCPU_INFO_BY_C=1 -mavx -mfma -mavx2"
        )
    endif()
else()
    set_source_files_properties(${RNNOISE_SOURCES} PROPERTIES
        COMPILE_FLAGS "-w"
    )
endif()

# Bundled ggmorse (MIT) — CW Morse code decoder
set(GGMORSE_DIR ${CMAKE_SOURCE_DIR}/third_party/ggmorse)
set(GGMORSE_SOURCES
    ${GGMORSE_DIR}/src/ggmorse.cpp
    ${GGMORSE_DIR}/src/resampler.cpp
)
set_source_files_properties(${GGMORSE_SOURCES} PROPERTIES
    INCLUDE_DIRECTORIES "${GGMORSE_DIR}/include;${GGMORSE_DIR}/src"
)
if(MSVC)
    set_source_files_properties(${GGMORSE_SOURCES} PROPERTIES COMPILE_FLAGS "/w")
else()
    set_source_files_properties(${GGMORSE_SOURCES} PROPERTIES COMPILE_FLAGS "-w")
endif()

# Bundled esp-serial-flasher (Apache-2.0; its flasher stubs Apache-2.0 OR MIT):
# Espressif's protocol for an ESP32-family chip's ROM bootloader, used to
# install firmware on ESP32-based controllers in download mode. AetherSDR
# supplies the serial port (EspFlasher.cpp).
set(ESP_FLASHER_DIR ${CMAKE_SOURCE_DIR}/third_party/esp-serial-flasher)
file(GLOB ESP_FLASHER_STUBS ${ESP_FLASHER_DIR}/src/stubs/*.c)
add_library(aether_esp_flasher STATIC
    ${ESP_FLASHER_DIR}/src/esp_loader.c
    ${ESP_FLASHER_DIR}/src/esp_targets.c
    ${ESP_FLASHER_DIR}/src/md5_hash.c
    ${ESP_FLASHER_DIR}/src/protocol_serial.c
    ${ESP_FLASHER_DIR}/src/protocol_uart.c
    ${ESP_FLASHER_DIR}/src/protocol_spi.c
    ${ESP_FLASHER_DIR}/src/protocol_sdio.c
    ${ESP_FLASHER_DIR}/src/slip.c
    ${ESP_FLASHER_STUBS}
)
target_include_directories(aether_esp_flasher
    PUBLIC ${ESP_FLASHER_DIR}/include
    PRIVATE ${ESP_FLASHER_DIR}/private_include
)
target_compile_definitions(aether_esp_flasher PUBLIC
    SERIAL_FLASHER_LOG_LEVEL=1
    SERIAL_FLASHER_WRITE_BLOCK_RETRIES=3
    SERIAL_FLASHER_RESET_HOLD_TIME_MS=100
    SERIAL_FLASHER_BOOT_HOLD_TIME_MS=50
    SERIAL_FLASHER_RESET_INVERT=false
    SERIAL_FLASHER_BOOT_INVERT=false
)
set_target_properties(aether_esp_flasher PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON)
if(MSVC)
    target_compile_options(aether_esp_flasher PRIVATE /w)
else()
    target_compile_options(aether_esp_flasher PRIVATE -w)
endif()

# Bundled Monocypher (CC0-1.0 OR BSD-2-Clause): Ed25519 signature checks on
# downloaded firmware manifests, without depending on OpenSSL being present.
add_library(aether_monocypher STATIC
    ${CMAKE_SOURCE_DIR}/third_party/monocypher/monocypher.c
    ${CMAKE_SOURCE_DIR}/third_party/monocypher/monocypher-ed25519.c
)
target_include_directories(aether_monocypher PUBLIC ${CMAKE_SOURCE_DIR}/third_party/monocypher)
set_target_properties(aether_monocypher PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON
    POSITION_INDEPENDENT_CODE ON)
if(MSVC)
    target_compile_options(aether_monocypher PRIVATE /w)
else()
    target_compile_options(aether_monocypher PRIVATE -w)
endif()

# Bundled Nayuki QR Code generator (MIT): draws the Remote Access sign-in
# link as a QR code to scan with a phone.
add_library(aether_qrcodegen STATIC
    ${CMAKE_SOURCE_DIR}/third_party/qrcodegen/qrcodegen.cpp
)
target_include_directories(aether_qrcodegen PUBLIC ${CMAKE_SOURCE_DIR}/third_party/qrcodegen)
set_target_properties(aether_qrcodegen PROPERTIES POSITION_INDEPENDENT_CODE ON)
if(MSVC)
    target_compile_options(aether_qrcodegen PRIVATE /w)
else()
    target_compile_options(aether_qrcodegen PRIVATE -w)
endif()

# Bundled nec2++ 2.3.6 (GPL-2.0-or-later) with the Eigen 5.0.1 headers it needs
# (MPL-2.0): solves the antennas of Terrain Analysis that are made of wires. Its
# headers have names like common.h and config.h, so only the one file that calls
# it sees them. Without Eigen's vector code every CPU gives the same numbers, at
# the same speed.
file(GLOB AETHER_NECPP_SOURCES CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/third_party/necpp/src/*.cpp)
add_library(aether_necpp STATIC ${AETHER_NECPP_SOURCES})
set(AETHER_NECPP_INCLUDES
    ${CMAKE_SOURCE_DIR}/third_party/necpp/src
    ${CMAKE_SOURCE_DIR}/third_party/necpp/eigen)
target_include_directories(aether_necpp PRIVATE ${AETHER_NECPP_INCLUDES})
target_compile_definitions(aether_necpp PRIVATE EIGEN_DONT_VECTORIZE)
set_target_properties(aether_necpp PROPERTIES POSITION_INDEPENDENT_CODE ON)
set(AETHER_NECPP_CALLER src/core/terrain/TerrainWireSolver.cpp)
set_source_files_properties(${AETHER_NECPP_CALLER} PROPERTIES
    INCLUDE_DIRECTORIES "${AETHER_NECPP_INCLUDES}"
    COMPILE_DEFINITIONS "EIGEN_DONT_VECTORIZE")
if(MSVC)
    target_compile_options(aether_necpp PRIVATE /w /bigobj)
    target_compile_definitions(aether_necpp PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX)
    set_source_files_properties(${AETHER_NECPP_CALLER} PROPERTIES COMPILE_OPTIONS "/bigobj")
else()
    # Eigen is dozens of times slower without optimization.
    target_compile_options(aether_necpp PRIVATE -w $<$<CONFIG:Debug>:-O2>)
endif()

# Bundled zstd 1.5.7 (BSD), decompressor only: applies the in-app update's
# per-file --patch-from deltas (RFC #5304, docs/architecture/update-manifest.md)
# on every platform alike. Symbols are hidden so this copy can never interpose
# on the system libzstd the AppImage carries for Qt (AETHER_SHARED_CORE).
# USE_SYSTEM_LIBZSTD finds the library through pkg-config, as SQLite does:
# not every distro installs zstd's CMake package files. 1.4.0 is where the
# advanced decompression calls UpdateStager uses became stable.
if(USE_SYSTEM_LIBZSTD)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(libzstd REQUIRED IMPORTED_TARGET GLOBAL libzstd>=1.4.0)
    add_library(aether_zstd ALIAS PkgConfig::libzstd)
    message(STATUS "System zstd ${libzstd_VERSION} via pkg-config")
else()
    file(GLOB AETHER_ZSTD_SOURCES
        ${CMAKE_SOURCE_DIR}/third_party/zstd/lib/common/*.c
        ${CMAKE_SOURCE_DIR}/third_party/zstd/lib/decompress/*.c)
    add_library(aether_zstd STATIC ${AETHER_ZSTD_SOURCES})
    target_include_directories(aether_zstd PUBLIC ${CMAKE_SOURCE_DIR}/third_party/zstd/lib)
    target_compile_definitions(aether_zstd
        PUBLIC ZSTDLIB_VISIBLE= ZSTDLIB_HIDDEN= ZSTDERRORLIB_VISIBLE= ZSTDERRORLIB_HIDDEN=
        PRIVATE ZSTD_DISABLE_ASM=1 ZSTD_LEGACY_SUPPORT=0 ZSTD_TRACE=0 XXH_NAMESPACE=ZSTD_)
    set_target_properties(aether_zstd PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON
        POSITION_INDEPENDENT_CODE ON C_VISIBILITY_PRESET hidden)
    if(MSVC)
        target_compile_options(aether_zstd PRIVATE /w)
    else()
        target_compile_options(aether_zstd PRIVATE -w)
    endif()
endif()

# CTR2-Max registration check: the stock firmware's LittleFS volume, read
# with littlefs (BSD-3-Clause) built read-only (LFS_READONLY: no write path is
# compiled). src/core/ctr2max_reg.c is shared with the AetherCTR2 firmware.
add_library(aether_ctr2max_reg STATIC
    ${CMAKE_SOURCE_DIR}/src/core/ctr2max_reg.c
    ${CMAKE_SOURCE_DIR}/third_party/littlefs/lfs.c
    ${CMAKE_SOURCE_DIR}/third_party/littlefs/lfs_util.c
)
target_include_directories(aether_ctr2max_reg
    PUBLIC ${CMAKE_SOURCE_DIR}/src/core
    PRIVATE ${CMAKE_SOURCE_DIR}/third_party/littlefs)
target_compile_definitions(aether_ctr2max_reg PRIVATE
    LFS_READONLY LFS_NO_MALLOC LFS_NO_DEBUG LFS_NO_WARN LFS_NO_ERROR LFS_NO_ASSERT)
set_target_properties(aether_ctr2max_reg PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON
    POSITION_INDEPENDENT_CODE ON)
if(MSVC)
    target_compile_options(aether_ctr2max_reg PRIVATE /w)
else()
    target_compile_options(aether_ctr2max_reg PRIVATE -w)
endif()

add_library(aether_libmodem_core STATIC
    third_party/libmodem_core/bitstream.cpp
    third_party/libmodem_core/demodulator.cpp
)
target_include_directories(aether_libmodem_core PUBLIC
    ${CMAKE_SOURCE_DIR}/third_party/libmodem_core
)
target_compile_features(aether_libmodem_core PUBLIC cxx_std_20)
target_compile_definitions(aether_libmodem_core PUBLIC
    LIBMODEM_NAMESPACE=aether_libmodem_core
    "LIBMODEM_NAMESPACE_REFERENCE=aether_libmodem_core::"
)
if(MSVC)
    target_compile_options(aether_libmodem_core PRIVATE /w)
else()
    target_compile_options(aether_libmodem_core PRIVATE -w)
endif()

# AetherAFSKDemod — Direwolf profile-A AFSK demodulator.
# Vendored Dire Wolf source is GPL-2.0-or-later; the combined AetherSDR work is
# GPL-3.0-or-later (see THIRD_PARTY_LICENSES).
# Profile A: IQ-mix + RRC + AGC/multi-slicer (best for amplitude-imbalanced signals).
# VHF 1200 baud only; HF 300 baud stays on aether_libmodem_core.
# AX.25 framing (bitstream, HDLC, FCS) continues to use aether_libmodem_core.
add_library(aether_afskdemod STATIC
    third_party/direwolf_afsk/AetherAFSKDemod.cpp
)
target_include_directories(aether_afskdemod PUBLIC
    ${CMAKE_SOURCE_DIR}/third_party/direwolf_afsk
)
target_compile_features(aether_afskdemod PUBLIC cxx_std_20)
message(STATUS "AetherAFSKDemod: Direwolf profile-A (VHF 1200 baud), GPL-2.0-or-later")

# Data2G HF data modem core (RFC #7159). The data2g_core target's sources from
# upstream release v0.5.0, verbatim: see third_party/data2g/README.aethersdr.md.
# Artistic-2.0 with upstream's interface exception (LICENSE_exception), with
# pocketfft (BSD-3-Clause) vendored by upstream.
#
# The flags below are upstream's and are load-bearing: the on-air format is
# checked bit for bit against a Python reference, so no fast-math and no FMA
# contraction. GCC's -O2 cost model leaves three hot loops scalar, hence -O3
# on those files only (optimization never reassociates without fast-math).
#
# One definition is ours: POCKETFFT_NO_MULTITHREADING. pocketfft otherwise
# starts a pool of one thread per CPU core on the first batched transform and
# keeps it for the life of the process. Measured, the monitor decodes no
# faster with it. PUBLIC, because pocketfft is header-only and every
# translation unit that sees it must agree.
#
# aether_hfdata is the only consumer. It keeps the core's include root to
# itself: that root has audio/, tnc/, host/ and util/ directories that would
# shadow AetherSDR's own.
if(ENABLE_DATA2G)
    file(GLOB_RECURSE AETHER_DATA2G_CORE_SOURCES CONFIGURE_DEPENDS
        ${CMAKE_SOURCE_DIR}/third_party/data2g/core/*.cpp)
    # The core's rig bridge is a TCP socket client that only upstream's Android
    # app uses, and upstream already leaves it out on Windows. AetherSDR
    # leaves it out everywhere: nothing here calls it, and the vendored core
    # stays free of network code.
    list(FILTER AETHER_DATA2G_CORE_SOURCES EXCLUDE REGEX "/core/rig/bridged?\\.cpp$")
    add_library(aether_data2g_core STATIC ${AETHER_DATA2G_CORE_SOURCES})
    target_include_directories(aether_data2g_core PUBLIC
        ${CMAKE_SOURCE_DIR}/third_party/data2g/core)
    target_include_directories(aether_data2g_core SYSTEM PUBLIC
        ${CMAKE_SOURCE_DIR}/third_party/data2g/third_party/pocketfft)
    target_compile_features(aether_data2g_core PUBLIC cxx_std_20)
    target_compile_definitions(aether_data2g_core PUBLIC
        DATA2G_VERSION="0.5.0"
        POCKETFFT_NO_MULTITHREADING)
    set_target_properties(aether_data2g_core PROPERTIES
        POSITION_INDEPENDENT_CODE ON
        CXX_EXTENSIONS OFF)
    if(MSVC)
        target_compile_options(aether_data2g_core PRIVATE /fp:precise /w)
    else()
        target_compile_options(aether_data2g_core PRIVATE
            -fno-fast-math -ffp-contract=off -w)
    endif()
    set_source_files_properties(
        ${CMAKE_SOURCE_DIR}/third_party/data2g/core/polar/polar.cpp
        ${CMAKE_SOURCE_DIR}/third_party/data2g/core/arq/predictor.cpp
        ${CMAKE_SOURCE_DIR}/third_party/data2g/core/gfldpc/gfldpc.cpp
        PROPERTIES COMPILE_OPTIONS
        "$<$<AND:$<CXX_COMPILER_ID:GNU>,$<NOT:$<CONFIG:Debug>>>:-O3>")
    find_package(Threads REQUIRED)
    target_link_libraries(aether_data2g_core PUBLIC Threads::Threads)
    if(USE_SYSTEM_ZLIB)
        target_link_libraries(aether_data2g_core PUBLIC PkgConfig::zlib)
    else()
        target_link_libraries(aether_data2g_core PUBLIC zlibstatic)
    endif()

    # The AetherSDR side of the seam, Qt-free. Neither class has a radio: the
    # session adapter only asks to key, and nothing is wired to that request yet.
    add_library(aether_hfdata STATIC
        src/core/hfdata/Data2gMonitor.cpp
        src/core/hfdata/Data2gSession.cpp
    )
    target_include_directories(aether_hfdata PUBLIC ${CMAKE_SOURCE_DIR}/src)
    target_compile_features(aether_hfdata PUBLIC cxx_std_20)
    set_target_properties(aether_hfdata PROPERTIES POSITION_INDEPENDENT_CODE ON)
    target_link_libraries(aether_hfdata PRIVATE aether_data2g_core)
    message(STATUS "Data2G: vendored core 0.5.0 (receive-only monitor), Artistic-2.0")
else()
    message(STATUS "Data2G: disabled (-DENABLE_DATA2G=OFF)")
endif()

# Vendored SQLite amalgamation (public domain) — the client settings store
# (RFC #4603). Deliberately NOT Qt6::Sql: the amalgamation needs no runtime
# driver plugin in any deployment artifact and is usable before QApplication
# exists (the pre-QApplication bootstrap reads in main.cpp / GpuSelector).
# The ONLY permitted consumer is src/core/SettingsDatabase.cpp — see
# third_party/sqlite/README.md.
if(USE_SYSTEM_SQLITE)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(sqlite3 REQUIRED IMPORTED_TARGET GLOBAL sqlite3>=3.33)

    add_library(aether_sqlite3 ALIAS PkgConfig::sqlite3)
    # The distro library doesn't carry the vendored target's hardening
    # (below) at compile time; SettingsDatabase::open() re-establishes the
    # two that matter — DQS rejection and owner-only file permissions — at
    # runtime instead, unconditionally, on both paths. See third_party/sqlite/README.md.
    message(STATUS "System SQLite ${sqlite3_VERSION} via pkg-config (settings store, RFC #4603)")
else()
    add_library(aether_sqlite3 STATIC
        third_party/sqlite/sqlite3.c
    )
    target_include_directories(aether_sqlite3 PUBLIC
        ${CMAKE_SOURCE_DIR}/third_party/sqlite
    )
    target_compile_definitions(aether_sqlite3 PRIVATE
        SQLITE_THREADSAFE=1              # serialized mode; AppSettings adds its own cache lock
        SQLITE_DQS=0                     # no double-quoted string literals
        SQLITE_DEFAULT_WAL_SYNCHRONOUS=1 # NORMAL is durability-sufficient under WAL
        SQLITE_DEFAULT_FILE_PERMISSIONS=0600  # settings dir is user-private (unix)
        SQLITE_LIKE_DOESNT_MATCH_BLOBS
        SQLITE_MAX_EXPR_DEPTH=0
        SQLITE_OMIT_DEPRECATED
        SQLITE_OMIT_LOAD_EXTENSION
        SQLITE_OMIT_SHARED_CACHE
    )
    if(MSVC)
        target_compile_options(aether_sqlite3 PRIVATE /w)
    else()
        target_compile_options(aether_sqlite3 PRIVATE -w)
    endif()
    message(STATUS "Vendored SQLite ${CMAKE_SOURCE_DIR}/third_party/sqlite (settings store, RFC #4603)")
endif()

set(DFNR_RESOURCES "")
if(ENABLE_DFNR AND AETHER_EMBED_DFNR_MODEL)
    if(EXISTS "${DFNR_MODEL}")
        file(TO_CMAKE_PATH "${DFNR_MODEL}" DFNR_MODEL_QRC_PATH)
        set(DFNR_MODEL_QRC "${CMAKE_CURRENT_BINARY_DIR}/dfnr_model.qrc")
        file(WRITE "${DFNR_MODEL_QRC}"
"<RCC>
    <qresource prefix=\"/models\">
        <file alias=\"${DFNR_EMBEDDED_MODEL_NAME}\">${DFNR_MODEL_QRC_PATH}</file>
    </qresource>
</RCC>
")
        qt_add_resources(DFNR_RESOURCES "${DFNR_MODEL_QRC}")
        message(STATUS "DFNR model will be embedded in Qt resources")
    else()
        message(WARNING "AETHER_EMBED_DFNR_MODEL is ON, but DFNR model not found at ${DFNR_MODEL}")
    endif()
endif()

qt_add_resources(RESOURCES resources/resources.qrc resources/radar.qrc)

# WDSP 2.00 is an engine-only dependency for raw-IQ radio backends. Its C API,
# platform shims, and FFTW dependency remain private to aethercore.
add_subdirectory(third_party/wdsp EXCLUDE_FROM_ALL)

# Checked against a Python reference: a fused multiply-add can put an input on
# the other side of a tree's threshold. MSVC's default (/fp:precise) has none.
if(NOT MSVC)
    set_source_files_properties(src/core/PathForecast.cpp
        PROPERTIES COMPILE_OPTIONS -ffp-contract=off)
endif()

# aetherd RFC step 1: engine static library — src/core + src/models
# plus the vendored C/C++ sources those engine files compile against
# (rnnoise, ggmorse, RADE, specbleach; mosquitto/rtmidi are appended below in
# their feature blocks). Qt resources (resources.qrc, DFNR model qrc) stay on
# the executable: rcc registration runs from the exe's static initializers and
# is process-global, so core code reading ":/..." keeps working.
add_library(aethercore ${_aether_core_library_type}
    ${CORE_SOURCES}
    ${MODEL_SOURCES}
    ${RNNOISE_SOURCES}
    ${GGMORSE_SOURCES}
    ${RADE_SOURCES}
    ${SPECBLEACH_SOURCES}
)
# No -Daethercore_EXPORTS in a shared build: nothing reads it, and it would make
# the compile flags differ from a static build's.
set_target_properties(aethercore PROPERTIES DEFINE_SYMBOL "")
# The acquisition worker uses POSIX unnamed semaphores and PI mutexes.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_subdirectory(src/core/aetherpd)
    target_link_libraries(aethercore PRIVATE aether_pd_dsp)
    target_sources(aethercore PRIVATE src/core/aetherpd/DesktopPd.cpp
        src/core/backends/flex/FlexPdWorker.cpp
        src/core/backends/flex/FlexDesktopPd.cpp
        src/core/backends/flex/pd_stream_guard.c
        src/core/backends/flex/pd_tx_guard.c)
endif()
target_link_libraries(aethercore PRIVATE aether::wdsp)
target_link_libraries(aethercore PRIVATE aether_monocypher)   # core: EspFirmwareCatalog, UpdateStager
target_link_libraries(aethercore PRIVATE aether_zstd)         # core: UpdateStager
target_link_libraries(aethercore PRIVATE aether_necpp)        # core: TerrainWireSolver
target_compile_definitions(aethercore PRIVATE
    AETHER_FIRMWARE_DEV_OVERRIDES=$<BOOL:${AETHER_FIRMWARE_DEV_OVERRIDES}>
    AETHER_UPDATE_DEV_OVERRIDES=$<BOOL:${AETHER_UPDATE_DEV_OVERRIDES}>)
target_link_libraries(aethercore PRIVATE aether_ctr2max_reg)  # core: Ctr2MaxRegistration
if(ENABLE_DATA2G)
    # models: Data2gReceiveModel, Data2gSessionModel. Without it the models
    # still build and report themselves unavailable.
    target_link_libraries(aethercore PRIVATE aether_hfdata)
    target_compile_definitions(aethercore PRIVATE HAVE_DATA2G)
endif()

# Desktop-only implementations kept out of libaethercore. Their public headers
# remain temporarily in src/core while call sites migrate. A library keeps the
# desktop executable and the automation test harnesses on the same linkage path
# without pulling QtWidgets into the headless engine.
add_library(aetherdesktop_support STATIC
    src/gui/PeripheralAuthStore.cpp
    src/gui/TxPointerAction.cpp
    src/core/AutomationServer.cpp
    src/core/SettingsHelpers.cpp
    src/core/ShortcutManager.cpp
    src/core/ThemeManager.cpp
    src/core/ThemeSeedGenerated.cpp
)
target_link_libraries(aetherdesktop_support PUBLIC
    aethercore
    Qt6::Widgets
)

add_executable(AetherSDR
    src/main.cpp
    src/QtPlatformChoice.cpp  # start-up log lines: the Qt platform plugin and any fallback
    ${GUI_SOURCES}
    ${RESOURCES}
    ${DFNR_RESOURCES}
)
target_link_libraries(AetherSDR PRIVATE
    aetherdesktop_support
    aether_qrcodegen   # QrCodeImage: the Remote Access sign-in QR code
)

add_executable(aetherd
    src/aetherd/main.cpp
    src/aetherd/CredentialStartup.cpp
    src/aetherd/GracefulStop.cpp
    src/aetherd/GrantAdminClient.cpp
)
target_link_libraries(aetherd PRIVATE
    aethercore
    Qt6::Core
    Qt6::Network
)
if(WIN32)
    # ole32/oleaut32: WindowsFirewall reads the firewall policy over COM;
    # shell32: its Fix runs netsh through a UAC prompt.
    # uuid: ExternalFilePath's Windows known-folder identifiers.
    target_link_libraries(aethercore PRIVATE advapi32 ole32 oleaut32 shell32 uuid)
endif()

# --- ASR engine: vendored whisper.cpp (RFC #4333, Phase 1) -------------------
# whisper.cpp is a self-contained CMake project exposing a `whisper` target
# (which pulls in `ggml`). We build it static and CPU-only, then link it into
# libaethercore — engine code only (no gui/ include), so EB1/EB2 stay clean.
# The GPU/accelerator ggml backends are trimmed from the vendored tree for now;
# force every backend option OFF so the missing directories are never referenced
# and builds are deterministic across platforms (incl. no -march=native, which
# would break portable/Pi/CI binaries). GPU backends land in a later phase.
#
# USE_SYSTEM_LIBWHISPER=ON swaps that vendored tree for a distro libwhisper found
# through pkg-config — the packagers' path, off by default so CI, releases, and
# contributor laptops all build the pinned snapshot.
if (ENABLE_ASR)
    # GPU acceleration for ASR: the native GPU backend per platform — Metal on
    # Apple (macOS has no native Vulkan), Vulkan elsewhere (cross-platform
    # NVIDIA/AMD/Intel on Linux/Windows). Both are the only GPU backends vendored,
    # and both are gated so machines/CI without the toolchain build CPU-only,
    # exactly as before. At runtime ggml falls back to CPU when no GPU device is
    # found, so a GPU-enabled binary still runs on GPU-less hosts.
    #
    # Declared ahead of the engine branch below so they always reach the cache: an
    # option() that exists on only one branch turns a user's -DENABLE_ASR_VULKAN=OFF
    # into a bare "unused variable" warning on the other.
    set(_asr_vulkan OFF)
    set(_asr_metal  OFF)
    # Only the vendored-whisper branch can precompile the Metal kernels, so this
    # stays OFF when USE_SYSTEM_LIBWHISPER=ON — where the distro's libwhisper
    # decides how its own shaders are built.
    set(_asr_metal_precompile OFF)
    if (APPLE)
        # Metal uses the Metal framework + the `metal` shader compiler from full
        # Xcode (present on macOS CI); no external SDK to install.
        option(ENABLE_ASR_METAL "Enable Metal GPU acceleration for ASR (macOS)" ON)
    else()
        option(ENABLE_ASR_VULKAN "Enable Vulkan GPU acceleration for ASR (auto-detected)" ON)
    endif()

    if(USE_SYSTEM_LIBWHISPER)
        # Distro-packaged libwhisper, for packagers who link everything dynamically.
        # Which ggml backends it carries is the packager's call and is not visible
        # from here, so this path never claims a GPU backend.
        #
        # Release guard: for that same reason it can never satisfy REQUIRE_ASR_GPU.
        # Fail here rather than let a release image quietly lose GPU inference —
        # the whole point of the guard.
        if (REQUIRE_ASR_GPU)
            message(FATAL_ERROR "REQUIRE_ASR_GPU is set but USE_SYSTEM_LIBWHISPER=ON. The GPU "
                "backends compiled into a distro libwhisper are the packager's choice and cannot "
                "be verified at configure time; build release images against the vendored engine "
                "(-DUSE_SYSTEM_LIBWHISPER=OFF).")
        endif()
        find_package(PkgConfig REQUIRED)
        if(PkgConfig_FOUND)
            # 1.8.0 is the real floor: WhisperAsrBackend.cpp enumerates devices with
            # GGML_BACKEND_DEVICE_TYPE_IGPU, which whisper.cpp only gained in 1.8.0.
            # Against 1.7.x this configures cleanly and then fails to compile.
            pkg_check_modules(whisper REQUIRED IMPORTED_TARGET whisper>=1.8.0)
        endif()
        # That same code calls ggml directly (<ggml-backend.h>, ggml_backend_dev_*),
        # so take ggml as a dependency of our own instead of leaning on whisper.pc's
        # transitive "-lggml -lggml-base" and flat "-I${includedir}". Upstream ggml
        # ships a CMake package config and Debian additionally ships ggml.pc; use
        # whichever exists, and fall back to whisper's own flags where neither does
        # (that fallback is what carries the build on Debian today).
        pkg_check_modules(ggml QUIET IMPORTED_TARGET ggml)
        if (TARGET PkgConfig::ggml)
            set(_asr_ggml_target PkgConfig::ggml)
        else()
            find_package(ggml QUIET CONFIG)
            if (TARGET ggml::ggml)
                set(_asr_ggml_target ggml::ggml)
            endif()
        endif()
        message(STATUS "ASR: system libwhisper ${whisper_VERSION} "
            "(ggml: ${_asr_ggml_target}; backends per distro, GPU unverifiable)")
    else()
        set(WHISPER_BUILD_TESTS    OFF CACHE BOOL "" FORCE)
        set(WHISPER_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
        set(WHISPER_BUILD_SERVER   OFF CACHE BOOL "" FORCE)
        set(GGML_BUILD_TESTS       OFF CACHE BOOL "" FORCE)
        set(GGML_BUILD_EXAMPLES    OFF CACHE BOOL "" FORCE)
        set(GGML_NATIVE            OFF CACHE BOOL "" FORCE)  # portable binaries (Pi/CI/release)
        set(GGML_CPU               ON  CACHE BOOL "" FORCE)

        if (APPLE)
            if (ENABLE_ASR_METAL)
                set(_asr_metal ON)
                message(STATUS "ASR: Metal GPU backend enabled (Apple)")
            endif()
        else()
            if (ENABLE_ASR_VULKAN)
                # Prebuilt Windows path: skips the glslc + SPIRV-Headers requirement
                # because the shaders are already compiled INTO the shipped
                # ggml-vulkan.lib. Only the runtime Vulkan loader import lib is
                # needed to link the final exe.
                if (WIN32 AND MSVC AND ASR_USE_PREBUILT_WHISPER_GPU)
                    find_package(Vulkan QUIET)
                    if (Vulkan_FOUND)
                        set(_asr_vulkan ON)
                        set(_asr_use_prebuilt ON)
                        message(STATUS "ASR: Vulkan GPU backend enabled via prebuilt whisper-gpu pack")
                    else()
                        message(STATUS "ASR: ASR_USE_PREBUILT_WHISPER_GPU requested but Vulkan loader not found — CPU-only")
                    endif()
                else()
                    find_package(Vulkan QUIET COMPONENTS glslc)
                    find_package(SPIRV-Headers QUIET CONFIG)
                    if (Vulkan_FOUND AND Vulkan_glslc_FOUND AND SPIRV-Headers_FOUND)
                        set(_asr_vulkan ON)
                        message(STATUS "ASR: Vulkan GPU backend enabled (glslc: ${Vulkan_GLSLC_EXECUTABLE})")
                    else()
                        message(STATUS "ASR: Vulkan toolchain not found — CPU-only "
                            "(Vulkan=${Vulkan_FOUND} glslc=${Vulkan_glslc_FOUND} SPIRV-Headers=${SPIRV-Headers_FOUND})")
                    endif()
                endif()
            endif()
        endif()
        # Release guard: fail loudly rather than silently shipping a CPU-only build.
        if (REQUIRE_ASR_GPU AND NOT _asr_vulkan AND NOT _asr_metal)
            message(FATAL_ERROR "REQUIRE_ASR_GPU is set but no ASR GPU backend was enabled. "
                "Install the Vulkan SDK (glslc + Vulkan headers + SPIRV-Headers) on Linux/Windows, "
                "or full Xcode on macOS, then reconfigure.")
        endif()
        set(GGML_VULKAN ${_asr_vulkan} CACHE BOOL "" FORCE)
        set(GGML_METAL  ${_asr_metal}  CACHE BOOL "" FORCE)
        # Embed the compiled Metal shader source into the binary instead of relying on
        # a runtime file lookup (bundle Resources / cwd) for ggml-metal.metal — the
        # unembedded path fails whenever the app isn't launched from inside its own
        # bundle, silently disabling Metal and then crashing later via a confusing
        # ggml_abort() deep in the backend scheduler rather than a clear GPU-init
        # error. Fix diagnosed + verified by K5PTB on large-v3-turbo + Metal. Only
        # needs the assembler + sed/echo (already in play). (RFC #4333)
        set(GGML_METAL_EMBED_LIBRARY ${_asr_metal} CACHE BOOL "" FORCE)
        # Embed the library as a COMPILED .metallib (built by the offline `xcrun
        # metal` toolchain), not as .metal source. Embedded source forces a runtime
        # shader compile (newLibraryWithSource) at the first ggml touch of every
        # cold-cache launch — seconds on Apple Silicon, and on Intel-GPU Macs
        # Apple's runtime compiler can live-lock indefinitely, freezing the GUI
        # (#4535). The compiled embed keeps #4333's no-file-lookup property while
        # never invoking the runtime compiler. Needs the offline Metal toolchain,
        # which newer Xcode ships as a separate downloadable component — so keep it
        # opt-out: a host without the component can still build with
        # -DENABLE_ASR_METAL_PRECOMPILE=OFF (source embed + runtime compile).
        #
        # The whole decision lives here rather than in the vendored ggml CMakeLists:
        # which toolchain is required, what happens when it is missing, and which OS
        # the kernels are built for are all AetherSDR release policy. The vendored
        # file only consumes the result.
        option(ENABLE_ASR_METAL_PRECOMPILE
            "Compile the ASR Metal kernels at build time (needs the offline Metal toolchain)" ON)
        if (_asr_metal AND ENABLE_ASR_METAL_PRECOMPILE)
            # Probe the offline compiler at configure time so a missing toolchain is
            # caught here rather than as a mid-build pipe error. Fatal only under
            # REQUIRE_ASR_GPU (the fail-rather-than-ship-degraded flag); otherwise
            # warn — never silently — and fall back to the source embed.
            execute_process(COMMAND xcrun -sdk macosx metal --version
                            RESULT_VARIABLE _asr_metal_cc_rc
                            OUTPUT_QUIET ERROR_QUIET)
            if (_asr_metal_cc_rc EQUAL 0)
                set(_asr_metal_precompile ON)
            elseif (REQUIRE_ASR_GPU)
                message(FATAL_ERROR "ENABLE_ASR_METAL_PRECOMPILE is ON but the offline Metal "
                    "compiler is not runnable ('xcrun -sdk macosx metal --version' failed). "
                    "Install it with: xcodebuild -downloadComponent MetalToolchain, or "
                    "configure with -DENABLE_ASR_METAL_PRECOMPILE=OFF to embed shader source "
                    "and compile at runtime instead.")
            else()
                message(WARNING "The offline Metal compiler is not runnable "
                    "('xcrun -sdk macosx metal --version' failed) — embedding shader source "
                    "and compiling it at runtime instead of embedding a compiled .metallib. "
                    "This build carries the #4535 runtime-compile hazard, so ASR stays "
                    "CPU-only on Intel-GPU Macs (see asrMetalUsableHost() in "
                    "src/asr/WhisperAsrBackend.cpp). Install the toolchain with: "
                    "xcodebuild -downloadComponent MetalToolchain")
            endif()
        endif()
        set(GGML_METAL_EMBED_LIBRARY_COMPILED ${_asr_metal_precompile} CACHE BOOL "" FORCE)
        if (_asr_metal_precompile)
            # The kernels are frozen at build time now, so both halves of "which OS
            # can load this library" have to be pinned here. The runtime compile used
            # to answer both by construction, because it ran on the target machine.
            #
            # 1. Deployment target. Without -mmacosx-version-min the offline compiler
            #    targets the build host's SDK default, which would make the shipped
            #    binary's Metal floor a property of the CI runner image rather than of
            #    the release (macos-dmg.yml builds at 14.0 / 13.0). The vendored
            #    CMakeLists appends the flag when this is set. FORCEd both ways, so a
            #    reconfigure with a different deployment target cannot inherit the
            #    previous one out of the cache.
            if (CMAKE_OSX_DEPLOYMENT_TARGET)
                set(GGML_METAL_MACOSX_VERSION_MIN "${CMAKE_OSX_DEPLOYMENT_TARGET}" CACHE STRING "" FORCE)
            else()
                set(GGML_METAL_MACOSX_VERSION_MIN "" CACHE STRING "" FORCE)
            endif()
            # 2. Shader language. bf16 kernels need >= metal3.1 (== macOS 14) — below
            #    that ggml-metal.metal drops them itself — while props.has_bfloat stays
            #    a runtime device query, so a library built below 3.1 would be missing
            #    kernels the device then asks for. Pin 3.1 wherever the deployment
            #    target allows it; where it does not (the Intel DMG's 13.0) build 3.0
            #    and have the runtime clamp has_bfloat to match, the same way it
            #    already clamps has_tensor. This is not a preference: asking for 3.1
            #    against a 13.0 deployment target is a hard compile error.
            #
            #    The mapping is one shader-language version per macOS release —
            #    metal2.4 = macOS 12, metal3.0 = 13, metal3.1 = 14 — so the tier has
            #    to follow the deployment target exactly, and the same hard error
            #    applies at every step. The Intel DMG dropped to 12.0 once its Qt
            #    stopped being hand-built at 13.0 (its floor was the deployment
            #    target of that hand-built Qt, not a product decision), which is why
            #    a third tier exists here at all.
            #
            #    ggml's own shader carries exactly one version guard,
            #    `__METAL_VERSION__ < 310`, i.e. the bf16 kernels already handled by
            #    NO_BF16 — nothing in it distinguishes 3.0 from 2.4. That makes the
            #    2.4 build plausible but NOT proven: ggml may still use unguarded
            #    Metal-3 intrinsics. REQUIRE_ASR_GPU=ON on the DMG job means a wrong
            #    answer is a loud build failure rather than a silently CPU-only
            #    artifact, so this is safe to discover in CI.
            #
            #    Note the 2.x tier is spelled `macos-metal2.4`, NOT `metal2.4`.
            #    Metal 3 unified the platforms and dropped the prefix, so 3.0/3.1
            #    below are correct unqualified while everything at 2.x needs it.
            #    The unqualified 2.4 spelling is not a legacy alias — the compiler
            #    rejects it outright ("invalid value 'metal2.4' in '-std=metal2.4'")
            #    and lists ios-metal2.4 / macos-metal2.4 / metal3.0 / metal3.1 /
            #    metal3.2 as the accepted set. That killed the first Intel DMG
            #    build to reach this tier, at 32%, in run 30764239938.
            if (CMAKE_OSX_DEPLOYMENT_TARGET AND CMAKE_OSX_DEPLOYMENT_TARGET VERSION_LESS 13.0)
                set(GGML_METAL_STD "macos-metal2.4" CACHE STRING "" FORCE)
                set(GGML_METAL_EMBED_LIBRARY_NO_BF16 ON CACHE BOOL "" FORCE)
                message(STATUS "ASR: Metal kernels precompiled for macOS ${CMAKE_OSX_DEPLOYMENT_TARGET} "
                    "(macos-metal2.4, no bf16 — props.has_bfloat clamped to match)")
            elseif (CMAKE_OSX_DEPLOYMENT_TARGET AND CMAKE_OSX_DEPLOYMENT_TARGET VERSION_LESS 14.0)
                set(GGML_METAL_STD "metal3.0" CACHE STRING "" FORCE)
                set(GGML_METAL_EMBED_LIBRARY_NO_BF16 ON CACHE BOOL "" FORCE)
                message(STATUS "ASR: Metal kernels precompiled for macOS ${CMAKE_OSX_DEPLOYMENT_TARGET} "
                    "(metal3.0, no bf16 — props.has_bfloat clamped to match)")
            else()
                set(GGML_METAL_STD "metal3.1" CACHE STRING "" FORCE)
                set(GGML_METAL_EMBED_LIBRARY_NO_BF16 OFF CACHE BOOL "" FORCE)
                message(STATUS "ASR: Metal kernels precompiled at build time (metal3.1, bf16)")
            endif()
        endif()

        # Every other non-CPU backend OFF (their source dirs are not vendored):
        foreach(_ggml_backend
                ACCELERATE BLAS CUDA HIP MUSA WEBGPU SYCL OPENCL
                OPENVINO RPC CANN ZDNN ZENDNN HEXAGON)
            set(GGML_${_ggml_backend} OFF CACHE BOOL "" FORCE)
        endforeach()
        if (_asr_use_prebuilt)
            # Consume the prebuilt static libs from the whisper-gpu release asset.
            # See scripts/build/build-whisper-vulkan-windows.ps1 for the producer.
            # Public headers still come from the vendored source tree (in git); only
            # the compiled .libs come off GitHub. Everything else — dep graph,
            # target names — matches what add_subdirectory would have produced, so
            # the rest of this file is unchanged.
            include(FetchContent)
            set(_whisper_gpu_ver "1.9.1")
            set(_whisper_gpu_sha "7671384731bc286e8eacaab36d2d69e5ffad5a6458fb47fff8e8dec361f68ca7")
            FetchContent_Declare(whisper_gpu_prebuilt
                URL      "https://github.com/aethersdr/AetherSDR/releases/download/whisper-gpu-${_whisper_gpu_ver}/whisper-gpu-${_whisper_gpu_ver}-windows-x86_64.zip"
                URL_HASH SHA256=${_whisper_gpu_sha}
            )
            FetchContent_MakeAvailable(whisper_gpu_prebuilt)
            set(_wg_libs "${whisper_gpu_prebuilt_SOURCE_DIR}/libs")
            set(_wc_root "${CMAKE_SOURCE_DIR}/third_party/whisper.cpp")

            find_package(Threads REQUIRED)
            foreach(_tgt IN ITEMS ggml-base ggml ggml-cpu ggml-vulkan whisper)
                add_library(${_tgt} STATIC IMPORTED)
                set_target_properties(${_tgt} PROPERTIES
                    IMPORTED_LOCATION "${_wg_libs}/${_tgt}.lib"
                )
            endforeach()
            # Header search paths — mirror what the source targets propagate.
            set_target_properties(ggml-base   PROPERTIES INTERFACE_INCLUDE_DIRECTORIES "${_wc_root}/ggml/include")
            set_target_properties(ggml        PROPERTIES INTERFACE_INCLUDE_DIRECTORIES "${_wc_root}/ggml/include")
            set_target_properties(ggml-cpu    PROPERTIES INTERFACE_INCLUDE_DIRECTORIES "${_wc_root}/ggml/include")
            set_target_properties(ggml-vulkan PROPERTIES INTERFACE_INCLUDE_DIRECTORIES "${_wc_root}/ggml/include")
            set_target_properties(whisper     PROPERTIES INTERFACE_INCLUDE_DIRECTORIES "${_wc_root}/include;${_wc_root}/ggml/include")
            # Link graph — matches whisper.cpp/ggml's own target_link_libraries so
            # the final exe pulls in every transitive .lib and the Vulkan loader.
            set_target_properties(ggml-base   PROPERTIES INTERFACE_LINK_LIBRARIES "Threads::Threads")
            set_target_properties(ggml-cpu    PROPERTIES INTERFACE_LINK_LIBRARIES "ggml-base")
            set_target_properties(ggml-vulkan PROPERTIES INTERFACE_LINK_LIBRARIES "ggml-base;ggml-cpu;Vulkan::Vulkan")
            set_target_properties(ggml        PROPERTIES INTERFACE_LINK_LIBRARIES "ggml-base;ggml-cpu;ggml-vulkan")
            set_target_properties(whisper     PROPERTIES INTERFACE_LINK_LIBRARIES "ggml;Threads::Threads")
            message(STATUS "ASR: prebuilt whisper-gpu ${_whisper_gpu_ver} pack consumed (fallback; the vendored tree's local patches are absent until the pack is rebuilt)")
            # The pack is produced by a stock in-tree build (GGML_NATIVE=OFF →
            # ggml's fixed x86-64 feature set; MSVC /arch:AVX2 additionally
            # implies FMA+F16C). Recorded here for the startup inventory
            # (#4986) because the GGML_* options that would say so only exist
            # when ggml's own CMake runs — which this branch skips. Re-derive
            # if the pack is ever rebuilt with different ISA settings.
            set(_aether_prebuilt_ggml_baseline "SSE42,AVX,AVX2,FMA,F16C,BMI2")
        else()
            # Build whisper/ggml as static objects, not .so's.
            set(_aether_saved_shared_libs ${BUILD_SHARED_LIBS})
            set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
            add_subdirectory(third_party/whisper.cpp EXCLUDE_FROM_ALL)
            set(BUILD_SHARED_LIBS ${_aether_saved_shared_libs} CACHE BOOL "" FORCE)

            if (MSVC)
                # MSVC's optimizer is pathologically slow on ggml's SIMD/quant kernels
                # (ggml-cpu/ops.cpp, ggml.c, ggml-quants.c, repack.cpp) — a cold Release
                # build of the vendored engine ran Windows CI from ~28 min to 3h+. These
                # kernels are explicitly vectorized (intrinsics) and memory-bandwidth-
                # bound, so /O1 keeps runtime fast enough while cutting MSVC compile time
                # dramatically. Scoped to the vendored ASR targets only; the rest of
                # AetherSDR keeps its normal optimization. (/O1 intentionally overrides
                # the config's /O2 — the D9025 override notice is expected.)
                foreach(_asr_msvc_target ggml-base ggml ggml-cpu ggml-vulkan whisper)
                    if (TARGET ${_asr_msvc_target})
                        target_compile_options(${_asr_msvc_target} PRIVATE /O1)
                    endif()
                endforeach()
            endif()
        endif()
    endif()

    # One name for "the whisper we link", resolved once above, so aetherasr and the
    # whisper-linked tests can't drift apart on the system/vendored split
    # (asr_whisper_backend_test, asr_gpu_probe_test).
    if (USE_SYSTEM_LIBWHISPER)
        set(_asr_whisper_link PkgConfig::whisper ${_asr_ggml_target})
    else()
        set(_asr_whisper_link whisper)
    endif()

    # ASR ships as its OWN static library, deliberately NOT part of libaethercore.
    # Per the aetherd direction (RFC #3849/#4333), speech processing belongs on
    # the engine/headless side and streams only the resulting text to a thin UI;
    # the base engine and any thin client must not carry whisper/ggml. aetherasr
    # depends on nothing but Qt Core/Network + whisper, so it can be linked by the
    # processing host today (the monolith app) and by aetherd tomorrow — while
    # aethercore stays whisper-free. AsrEngine::finalText is the stream seam the
    # UI subscribes to (a direct signal now; over the wire later).
    add_library(aetherasr STATIC
        src/asr/AsrModelCatalog.cpp
        src/asr/AsrModelManager.cpp
        src/asr/AsrSegmenter.cpp
        src/asr/AsrEngine.cpp
        src/asr/SileroVad.cpp    # ONNX Silero VAD (inert stub unless HAVE_ONNX)
        src/asr/Fbank.cpp        # kaldi-style fbank for the speaker embedder
        src/asr/SpeakerEmbedder.cpp # ONNX speaker embedding (stub unless HAVE_ONNX)
        src/asr/SpeakerClusterer.cpp # online A/B/C speaker clustering
        src/asr/WhisperAsrBackend.cpp
        src/asr/RemoteAsrBackend.cpp
        src/asr/SherpaOnnxBackend.cpp # sherpa-onnx offline models (stub unless HAVE_SHERPA)
        src/asr/LivePreviewAssembler.cpp # live-preview results -> per-segment text
        src/asr/SherpaLivePreview.cpp # sherpa-onnx streaming preview (stub unless HAVE_SHERPA)
        src/core/Resampler.cpp   # standalone r8brain wrapper (24k->16k on the ASR worker)
    )
    target_include_directories(aetherasr PUBLIC src PRIVATE ${CMAKE_SOURCE_DIR}/third_party/r8brain)
    target_link_libraries(aetherasr PUBLIC Qt6::Core Qt6::Network PRIVATE Qt6::Concurrent ${_asr_whisper_link})
    target_compile_definitions(aetherasr PUBLIC AETHER_ASR_ENABLED=1)
    if (_asr_vulkan OR _asr_metal)
        target_compile_definitions(aetherasr PRIVATE AETHER_ASR_GPU=1)
    endif()
    if (_asr_metal_precompile)
        target_compile_definitions(aetherasr PRIVATE AETHER_ASR_METAL_PRECOMPILED=1)
    endif()
    set_target_properties(aetherasr PROPERTIES AUTOMOC ON)

    # The desktop app links ASR today; the compile define propagates PUBLICly so
    # the GUI can conditionally compile the audio tap + Copy Assist wiring.
    target_link_libraries(AetherSDR PRIVATE aetherasr)
    # App-layer glue (Phase 4 audio tap): connects AudioEngine's post-NR RX audio
    # to AsrEngine. Plus the Phase 5 Copy Assist UI (panel + controller + window).
    # Gated here so they only build when ASR is enabled.
    target_sources(AetherSDR PRIVATE
        src/gui/AsrAudioTap.cpp
        src/gui/CopyAssistPanel.cpp
        src/gui/CopyAssistSettings.cpp
        src/gui/CopyAssistSettingsDialog.cpp
        src/gui/CopyAssistController.cpp
    )

    message(STATUS "ASR: whisper.cpp enabled (CPU backend), separate aetherasr lib; weights download-on-demand")
else()
    message(STATUS "ASR: disabled (-DENABLE_ASR=OFF)")
endif()
# ----------------------------------------------------------------------------

if (USE_SYSTEM_ZLIB)
    target_link_libraries(aethercore PRIVATE PkgConfig::zlib)      # core: ZipArchive
else()
    target_link_libraries(aethercore PRIVATE zlibstatic) # bundled third_party/zlib 1.3.1
endif()

if (USE_SYSTEM_MSPACK)
    target_link_libraries(aethercore PRIVATE PkgConfig::libmspack) # core: CabExtractor
else()
    target_link_libraries(aethercore PRIVATE mspack_static)
endif()

# Link the system libmosquitto target only when MQTT is enabled — the
# pkg_check_modules() call that defines PkgConfig::libmosquitto lives
# inside the ENABLE_MQTT block above, so without this guard the combo
# (ENABLE_MQTT=OFF + USE_SYSTEM_LIBMOSQUITTO=ON) would configure cleanly
# then fail at link time with a missing target.
if (ENABLE_MQTT AND USE_SYSTEM_LIBMOSQUITTO)
    target_link_libraries(aethercore PRIVATE PkgConfig::libmosquitto) # core: MqttClient
endif()

# Optionally change binary name to lower case on Linux
if (LINUX AND LOWER_CASE_BINARY_NAME)
    set_target_properties(AetherSDR PROPERTIES OUTPUT_NAME aethersdr)

    set(AETHERSDR_OUTPUT_BINARY_NAME aethersdr)
else()
    set(AETHERSDR_OUTPUT_BINARY_NAME AetherSDR)
endif()
configure_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/packaging/linux/AetherSDR.desktop.in
    ${CMAKE_CURRENT_BINARY_DIR}/packaging/linux/AetherSDR.desktop
    @ONLY
)

# The short SHA at configure time, for the configure LOG only. It is not
# compiled into anything: a configure-time value goes stale on the next
# `cmake --build` after a commit, so every consumer in the binary reads the
# build-time header below instead (#5804).
find_package(Git QUIET)
set(_aether_configure_sha "unknown")
if(Git_FOUND)
    execute_process(
        COMMAND ${GIT_EXECUTABLE} rev-parse --short HEAD
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        OUTPUT_VARIABLE _aether_git_sha_out
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
        RESULT_VARIABLE _aether_git_sha_rv
    )
    if(_aether_git_sha_rv EQUAL 0 AND NOT "${_aether_git_sha_out}" STREQUAL "")
        set(_aether_configure_sha "${_aether_git_sha_out}")
    endif()
endif()

if(Git_FOUND AND _aether_git_sha_rv EQUAL 0 AND NOT "${_aether_git_sha_out}" STREQUAL "")
    message(STATUS "Build SHA: ${_aether_configure_sha}")
else()
    message(STATUS "Build SHA: ${_aether_configure_sha} (git unavailable or not a git checkout)")
endif()

# ---- Build identity, captured at BUILD time (#5804) -----------------------
# The ONE build identity in the binary. A configure-time capture keeps the
# previous value when `cmake --build` runs after a new commit; this target
# re-evaluates on every build and writes a generated header. configure_file()
# only rewrites it when the content changes, so an unchanged HEAD recompiles
# nothing.
#
# `git describe --tags --always --dirty` carries the release baseline AND the
# hash in one token ("v26.9.3-68-g7e841682"). The automation bridge's `ping`
# reports it, so a harness can tell which build it is talking to.
set(AETHER_BUILD_ID_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated/build-identity")
set(AETHER_BUILD_ID_HEADER "${AETHER_BUILD_ID_DIR}/AetherBuildIdentity.h")
add_custom_target(aether_build_identity ALL
    BYPRODUCTS "${AETHER_BUILD_ID_HEADER}"
    COMMAND ${CMAKE_COMMAND}
        -DAETHER_SRC_DIR=${CMAKE_SOURCE_DIR}
        -DAETHER_IN_FILE=${CMAKE_SOURCE_DIR}/src/core/AetherBuildIdentity.h.in
        -DAETHER_OUT_FILE=${AETHER_BUILD_ID_HEADER}
        -P ${CMAKE_SOURCE_DIR}/cmake/AetherBuildIdentity.cmake
    COMMENT "Capturing build identity (git describe)"
    VERBATIM)
# AutomationServer.cpp (ping) lives in aetherdesktop_support; the About dialog
# and Copy Assist's ASR fault stamp are in the executable.
foreach(_aether_build_id_consumer aetherdesktop_support AetherSDR)
    add_dependencies(${_aether_build_id_consumer} aether_build_identity)
    target_include_directories(${_aether_build_id_consumer} PRIVATE "${AETHER_BUILD_ID_DIR}")
endforeach()

# Reproducible-builds.org SOURCE_DATE_EPOCH support.  When a distro
# packager (Debian, Arch, NixOS, openSUSE, Fedora, etc.) sets
#   export SOURCE_DATE_EPOCH=$(git log -1 --format=%ct)
# before invoking cmake, GCC 7.2+ and Clang automatically substitute
# __DATE__ and __TIME__ with that fixed timestamp.  Many archive tools
# (ar, tar, zip, objcopy) honour the same variable, so the built binary
# becomes byte-reproducible across hosts.
#
# No source-tree changes needed — this block just surfaces a configure-
# time status line so packagers can confirm at a glance that their
# env-var actually reached the build.  Originally proposed as
# https://github.com/aethersdr/AetherSDR/pull/3139 (closed in favour
# of this ecosystem-standard approach).
if(DEFINED ENV{SOURCE_DATE_EPOCH})
    message(STATUS "Reproducible build: honoring SOURCE_DATE_EPOCH=$ENV{SOURCE_DATE_EPOCH}")
endif()

# main.cpp: AETHER_UPDATE_PRETEND_VERSION.
target_compile_definitions(AetherSDR PRIVATE
    AETHER_UPDATE_DEV_OVERRIDES=$<BOOL:${AETHER_UPDATE_DEV_OVERRIDES}>)

if((UNIX OR WIN32) AND ENABLE_DSTAR)
    target_compile_definitions(AetherSDR PRIVATE AETHER_ENABLE_DIGITAL_VOICE_HELPER)

    set(DIGITAL_VOICE_WAVEFORM_DIR "${CMAKE_SOURCE_DIR}/third_party/smartsdr-dsp")
    set(CRDV_DIR "${CMAKE_SOURCE_DIR}/third_party/crdv")
    add_library(aether_crdv STATIC
        ${CRDV_DIR}/src/air.c
        ${CRDV_DIR}/src/config.c
        ${CRDV_DIR}/src/control.c
        ${CRDV_DIR}/src/dv3000.c
        ${CRDV_DIR}/src/modem.c
        ${CRDV_DIR}/src/vita.c)
    add_library(crdv::crdv ALIAS aether_crdv)
    target_include_directories(aether_crdv PUBLIC ${CRDV_DIR}/include)
    target_compile_features(aether_crdv PUBLIC c_std_17)
    set_target_properties(aether_crdv PROPERTIES
        C_EXTENSIONS OFF
        AUTOMOC OFF
        AUTOUIC OFF
        AUTORCC OFF)
    if(MSVC)
        target_compile_options(aether_crdv PRIVATE /W4 /permissive-)
    else()
        target_compile_options(aether_crdv PRIVATE
            -Wall -Wextra -Wpedantic -Wconversion -Wshadow)
        target_link_libraries(aether_crdv PUBLIC m)
    endif()
    set(DIGITAL_VOICE_WAVEFORM_SOURCES
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/aether_dstar_protocol.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/cmd_basics.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/cmd_engine.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/aether_buffer_queue.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/aether_ipv4_source_filter.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/aether_smartsdr_command.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/aether_tcp_frame_buffer.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/aether_vita_packet_validator.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/digital_voice_mode_registry.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/digital_voice_slice_ownership.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/digital_voice_tx_gate.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/dstar_transmit_state.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/dstar_tx_output.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/dstar_tx_stream.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/dstar_waveform_metrics.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/hal_buffer.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/hal_listener.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/hal_vita.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/io_utils.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/sched_waveform.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/smartsdr_dsp_api.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/status_processor.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/traffic_cop.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/utils.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/vita_packet_sequence.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface/vita_output.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/ThumbDV/gmsk_modem.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/ThumbDV/thumbDV.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/aether_vocoder_backend.cpp
        ${DIGITAL_VOICE_WAVEFORM_DIR}/aether_sem_compat.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/aether_serial_compat.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/circular_buffer.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/main.c
        ${DIGITAL_VOICE_WAVEFORM_DIR}/resampler.c
    )

    add_executable(aether-dv-waveform ${DIGITAL_VOICE_WAVEFORM_SOURCES})
    set_target_properties(aether-dv-waveform PROPERTIES
        C_STANDARD 11
        C_STANDARD_REQUIRED ON
        CXX_STANDARD 20
        CXX_STANDARD_REQUIRED ON
    )
    target_compile_definitions(aether-dv-waveform PRIVATE _DEFAULT_SOURCE)
    if(WIN32)
        target_compile_definitions(aether-dv-waveform PRIVATE
            _CRT_SECURE_NO_WARNINGS
            _WINSOCK_DEPRECATED_NO_WARNINGS)
    endif()
    target_include_directories(aether-dv-waveform BEFORE PRIVATE
        $<$<BOOL:${WIN32}>:${DIGITAL_VOICE_WAVEFORM_DIR}/compat/windows>
        ${DIGITAL_VOICE_WAVEFORM_DIR}/compat
        ${DIGITAL_VOICE_WAVEFORM_DIR}/include
        ${DIGITAL_VOICE_WAVEFORM_DIR}
        ${DIGITAL_VOICE_WAVEFORM_DIR}/SmartSDR_Interface
        ${DIGITAL_VOICE_WAVEFORM_DIR}/ThumbDV
        ${CMAKE_SOURCE_DIR}/third_party/crdv/include
    )
    find_package(Threads REQUIRED)
    target_link_libraries(aether-dv-waveform PRIVATE Threads::Threads crdv::crdv)
    if(NOT WIN32)
        target_link_libraries(aether-dv-waveform PRIVATE m)
    endif()
    if(WIN32)
        target_link_libraries(aether-dv-waveform PRIVATE ws2_32)
    endif()
    if(APPLE)
        target_link_libraries(aether-dv-waveform PRIVATE "-framework IOKit")
        set(DIGITAL_VOICE_WAVEFORM_RUNTIME_DIR "${CMAKE_BINARY_DIR}/AetherSDR.app/Contents/MacOS")
        # AetherDV.cfg is a metadata manifest, not a Mach-O, so it must live in
        # Contents/Resources/ — codesign rejects a non-executable in MacOS/
        # ("code object is not signed at all"). The helper is env-var driven and
        # never reads the .cfg, so this is purely its packaging location.
        set(DIGITAL_VOICE_WAVEFORM_CONFIG_DIR "${CMAKE_BINARY_DIR}/AetherSDR.app/Contents/Resources")
    else()
        set(DIGITAL_VOICE_WAVEFORM_RUNTIME_DIR "${CMAKE_BINARY_DIR}")
        set(DIGITAL_VOICE_WAVEFORM_CONFIG_DIR "${CMAKE_BINARY_DIR}")
    endif()
    set_target_properties(aether-dv-waveform PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${DIGITAL_VOICE_WAVEFORM_RUNTIME_DIR}"
    )
    if(NOT MSVC)
        # The vendor command and thread callbacks have fixed signatures.
        target_compile_options(aether-dv-waveform PRIVATE
            -Wall -Wextra -Wno-unused-parameter)
    endif()
    add_custom_command(TARGET aether-dv-waveform POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "${DIGITAL_VOICE_WAVEFORM_CONFIG_DIR}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${DIGITAL_VOICE_WAVEFORM_DIR}/config/AetherDV.cfg"
            "${DIGITAL_VOICE_WAVEFORM_CONFIG_DIR}/AetherDV.cfg"
        COMMAND ${CMAKE_COMMAND} -E rm -f
            "$<TARGET_FILE_DIR:aether-dv-waveform>/aether-dstar-waveform"
            "$<TARGET_FILE_DIR:aether-dv-waveform>/aether-dstar-waveform.exe"
            "$<TARGET_FILE_DIR:aether-dv-waveform>/ThumbDV.cfg"
        COMMENT "Copying AetherDV waveform manifest"
    )
    if(APPLE)
        # Clear a stale AetherDV.cfg left in the OLD Contents/MacOS/ location by
        # an incremental build tree from before the move to Contents/Resources/.
        # Apple-only: elsewhere RUNTIME_DIR == CONFIG_DIR == ${CMAKE_BINARY_DIR},
        # so removing it there would delete the manifest just staged above.
        add_custom_command(TARGET aether-dv-waveform POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E rm -f
                "${DIGITAL_VOICE_WAVEFORM_RUNTIME_DIR}/AetherDV.cfg"
        )
    endif()

    add_dependencies(AetherSDR aether-dv-waveform)
endif()

# AetherSDRUpdater.exe (RFC #5304 Phase 3): swaps a staged release into place
# after AetherSDR exits and rolls back when its self-test fails. It runs while
# the install folder it came from is being renamed, so it may load nothing
# from there: no Qt, and the static MSVC runtime (vcruntime140.dll lives in
# the install). Built with AetherSDR, so every Windows build compiles it.
if(WIN32)
    add_executable(AetherSDRUpdater WIN32
        src/updater/main_win.cpp
        src/updater/UpdateSwap.cpp
    )
    target_include_directories(AetherSDRUpdater PRIVATE src/updater)
    target_compile_definitions(AetherSDRUpdater PRIVATE UNICODE _UNICODE NOMINMAX)
    target_link_libraries(AetherSDRUpdater PRIVATE shell32 user32 advapi32)   # advapi32: the RunOnce repair
    set_target_properties(AetherSDRUpdater PROPERTIES
        CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON
        MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    if(MSVC)
        target_compile_options(AetherSDRUpdater PRIVATE /utf-8)   # like the first-party targets
    endif()
    add_dependencies(AetherSDR AetherSDRUpdater)
endif()

# Windows: GUI app (no console window) + icon resource
if(WIN32)
    set_target_properties(AetherSDR PROPERTIES WIN32_EXECUTABLE TRUE)
    # MainWindow::applyWindowsFrameColor (DwmSetWindowAttribute).
    target_link_libraries(AetherSDR PRIVATE dwmapi)
endif()

# macOS app bundle
if(APPLE)
    set(AETHER_MACOS_BUNDLE_IDENTIFIER "com.aethersdr.AetherSDR" CACHE STRING
        "macOS app identity; use a distinct reverse-DNS identifier for a local development build")
    if(NOT AETHER_MACOS_BUNDLE_IDENTIFIER MATCHES "^[A-Za-z0-9][A-Za-z0-9.-]*$")
        message(FATAL_ERROR "AETHER_MACOS_BUNDLE_IDENTIFIER must contain only letters, digits, periods and hyphens")
    endif()
    target_sources(AetherSDR PRIVATE src/MacStartupAbortGuard.cpp)
    target_sources(AetherSDR PRIVATE src/gui/mac/NativeWindowTitle.mm)
    target_link_libraries(AetherSDR PRIVATE "-framework AppKit")
    set_target_properties(AetherSDR PROPERTIES
        MACOSX_BUNDLE TRUE
        MACOSX_BUNDLE_GUI_IDENTIFIER "${AETHER_MACOS_BUNDLE_IDENTIFIER}"
        MACOSX_BUNDLE_BUNDLE_NAME "AetherSDR"
        MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
        MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
        MACOSX_BUNDLE_ICON_FILE "AetherSDR.icns"
        MACOSX_BUNDLE_INFO_PLIST "${CMAKE_SOURCE_DIR}/packaging/macos/Info.plist.in"
    )
    target_link_libraries(aethercore PRIVATE "-framework AVFoundation" "-framework Accelerate" "-framework Foundation") # core: MacNRFilter/VirtualAudioBridge/AppActivity
    target_sources(aethercore PRIVATE src/core/MacNRFilter.cpp)

    # Generate AetherSDR.icns at build time from docs/assets/logo-circle.png so local
    # builds get an app icon without any extra setup (sips and iconutil are
    # part of macOS).
    set(ICON_SOURCE "${CMAKE_SOURCE_DIR}/docs/assets/logo-circle.png")
    set(ICNS_PATH "${CMAKE_BINARY_DIR}/AetherSDR.icns")
    set(ICONSET_PATH "${CMAKE_BINARY_DIR}/AetherSDR.iconset")
    add_custom_command(
        OUTPUT "${ICNS_PATH}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${ICONSET_PATH}"
        COMMAND sips -z 16  16  "${ICON_SOURCE}" --out "${ICONSET_PATH}/icon_16x16.png"
        COMMAND sips -z 32  32  "${ICON_SOURCE}" --out "${ICONSET_PATH}/icon_16x16@2x.png"
        COMMAND sips -z 32  32  "${ICON_SOURCE}" --out "${ICONSET_PATH}/icon_32x32.png"
        COMMAND sips -z 64  64  "${ICON_SOURCE}" --out "${ICONSET_PATH}/icon_32x32@2x.png"
        COMMAND sips -z 128 128 "${ICON_SOURCE}" --out "${ICONSET_PATH}/icon_128x128.png"
        COMMAND sips -z 256 256 "${ICON_SOURCE}" --out "${ICONSET_PATH}/icon_128x128@2x.png"
        COMMAND sips -z 256 256 "${ICON_SOURCE}" --out "${ICONSET_PATH}/icon_256x256.png"
        COMMAND sips -z 512 512 "${ICON_SOURCE}" --out "${ICONSET_PATH}/icon_256x256@2x.png"
        COMMAND sips -z 512 512 "${ICON_SOURCE}" --out "${ICONSET_PATH}/icon_512x512.png"
        COMMAND sips -z 1024 1024 "${ICON_SOURCE}" --out "${ICONSET_PATH}/icon_512x512@2x.png"
        COMMAND iconutil -c icns "${ICONSET_PATH}" -o "${ICNS_PATH}"
        DEPENDS "${ICON_SOURCE}"
        COMMENT "Generating AetherSDR.icns"
    )
    target_sources(AetherSDR PRIVATE "${ICNS_PATH}")
    set_source_files_properties("${ICNS_PATH}" PROPERTIES MACOSX_PACKAGE_LOCATION "Resources")
elseif(WIN32)
    # Windows application icon (taskbar, Start Menu, Alt-Tab)
    set(WIN_RC "${CMAKE_SOURCE_DIR}/packaging/windows/AetherSDR.rc")
    if(EXISTS "${WIN_RC}")
        target_sources(AetherSDR PRIVATE "${WIN_RC}")
    endif()
    if(MSVC)
        # Embed the application manifest the CMake-native way: list it as a
        # source so CMake hands it to its own vs_link_exe/mt.exe embed step.
        # Passing /MANIFEST:EMBED + /MANIFESTINPUT directly fights that
        # machinery — link.exe embeds inline and emits no side-car manifest,
        # so CMake's mt.exe step runs with an empty --manifests list and dies
        # with c10100a7 (cmake 4.x) / LNK1220 the other way (#3237).
        target_sources(AetherSDR PRIVATE
            "${CMAKE_SOURCE_DIR}/packaging/windows/AetherSDR.exe.manifest")
    endif()
endif()

# PUBLIC: src/ is the project include root for both layers ("core/..." and
# "gui/..." includes); the vendored include dirs leak into headers used by
# gui translation units today (e.g. hidapi via MainWindow_Controllers.cpp).
target_include_directories(aethercore PUBLIC
    src/
    ${RNNOISE_DIR}/include
    ${RNNOISE_DIR}/src
    ${GGMORSE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party/r8brain
)

# Engine dependency surface. Desktop-only implementations are compiled by the
# AetherSDR executable, so aethercore must not link QtWidgets. Because aetherd
# links the engine archive, it currently inherits this runtime surface too;
# narrowing those transitive dependencies is later RFC burndown work.
target_link_libraries(aethercore PUBLIC
    aether_sqlite3
    Qt6::Core
    Qt6::Concurrent
    # Transitive aetherd debt: BandPlanManager and DxccColorProvider expose
    # QColor in their public data surfaces. Stage 3 forbids QtWidgets; moving
    # these presentation types out of aethercore is a later burndown step.
    Qt6::Gui
    Qt6::Network
    Qt6::Multimedia
    aether_libmodem_core
    aether_afskdemod
    ${CMAKE_DL_LIBS}   # NvidiaAfxFilter dlopen
)
if(WIN32)
    # TciPeerProcess: GetExtendedTcpTable (iphlpapi) + the exe version
    # resource (version) for the TCI client-identity log line (#5087).
    target_link_libraries(aethercore PRIVATE iphlpapi version)
endif()

target_link_libraries(AetherSDR PRIVATE
    qgeoview           # gui/map only
    Qt6::OpenGL
    Qt6::OpenGLWidgets
    ${CMAKE_DL_LIBS}   # dlopen/dlsym for tolerant X11 error handler (#1839)
)

if(Qt6SerialPort_FOUND)
    # PUBLIC: gui (MainWindow.cpp, RadioSetupDialog.cpp) uses QSerialPort and
    # #ifdef HAVE_SERIALPORT directly.
    target_compile_definitions(aethercore PUBLIC HAVE_SERIALPORT)
    target_link_libraries(aethercore PUBLIC Qt6::SerialPort)
    target_sources(aethercore PRIVATE src/core/EspFlasher.cpp)
    target_link_libraries(aethercore PRIVATE aether_esp_flasher)
endif()

if(Qt6WebSockets_FOUND)
    # PUBLIC: gui (MainWindow_Spots.cpp) uses QWebSocket directly.
    target_compile_definitions(aethercore PUBLIC HAVE_WEBSOCKETS)
    target_sources(aethercore PRIVATE
        src/core/FreeDvClient.cpp
        src/core/control/RemoteControlServer.cpp  # aetherd network listener (aetherd-remote-clients.md)
        src/core/backends/aetherd/RemoteEngineBackend.cpp  # family "aetherd" (aetherd-remote-backend.md)
        src/core/backends/aetherd/RemoteEnginePairing.cpp  # pairing.complete over wss://, code-pinned
    )
    target_sources(AetherSDR PRIVATE
        src/gui/FreeDvReporterDialog.cpp
        src/gui/FreeDvReporterModel.cpp
    )
    target_link_libraries(aethercore PUBLIC Qt6::WebSockets)
endif()

if(Qt6Keychain_FOUND)
    # PUBLIC (both): gui setup tabs test HAVE_KEYCHAIN *and* MqttApplet.cpp /
    # MqttSettingsDialog.cpp include <qt6keychain/keychain.h> directly, so the
    # exe's gui TUs need the imported target's INTERFACE_INCLUDE_DIRECTORIES.
    # A PRIVATE link on a static lib propagates only $<LINK_ONLY:...> — the
    # include dir would be lost and the gui TU fails to find the header on any
    # platform where qtkeychain is not on a default include path (e.g. the
    # bundled third_party/qtkeychain on Windows). Matches Qt6::SerialPort /
    # Qt6::WebSockets, which are PUBLIC for the same reason.
    target_compile_definitions(aethercore PUBLIC HAVE_KEYCHAIN)
    target_link_libraries(aethercore PUBLIC Qt6Keychain::Qt6Keychain)
    # Local Windows builds run straight from the build dir with no packaging
    # step — windeployqt, which stages qt6keychain.dll for the installer, isn't
    # involved — so the DLL needs to land next to the exe or the app fails to
    # start with "qt6keychain.dll was not found".
    if(WIN32 AND EXISTS "${CMAKE_SOURCE_DIR}/third_party/qtkeychain/bin/qt6keychain.dll")
        add_custom_command(TARGET AetherSDR POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_SOURCE_DIR}/third_party/qtkeychain/bin/qt6keychain.dll"
                "$<TARGET_FILE_DIR:AetherSDR>"
        )
    endif()
    # Same problem on macOS: a staged third_party/qtkeychain dylib is found
    # via an absolute rpath into THIS checkout, so a bundle copied to another
    # Mac (SFTP test deploys) fails to load it.  Ship the dylib inside the
    # bundle and add the standard Frameworks rpath at link time (linker-added
    # rpath keeps the ad-hoc signature valid — no install_name_tool).
    # macdeployqt still handles release DMGs; copy_if_different is a no-op
    # for it.
    if(APPLE AND EXISTS "${CMAKE_SOURCE_DIR}/third_party/qtkeychain/lib/libqt6keychain.1.dylib")
        set_property(TARGET AetherSDR APPEND PROPERTY
            BUILD_RPATH "@executable_path/../Frameworks")
        add_custom_command(TARGET AetherSDR POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory
                "$<TARGET_BUNDLE_CONTENT_DIR:AetherSDR>/Frameworks"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_SOURCE_DIR}/third_party/qtkeychain/lib/libqt6keychain.1.dylib"
                "$<TARGET_BUNDLE_CONTENT_DIR:AetherSDR>/Frameworks"
        )
    endif()
endif()

if(Qt6DBus_FOUND)
    target_compile_definitions(aethercore PUBLIC HAVE_DBUS)
    target_link_libraries(aethercore PRIVATE Qt6::DBus)
endif()

if(AETHER_GPU_SPECTRUM)
    # Desktop-only: SpectrumWidget and AutomationServer's grab paths compile
    # QRhiWidget code. The headless engine has no GPU-widget surface.
    target_compile_definitions(AetherSDR PRIVATE AETHER_GPU_SPECTRUM)
    target_compile_definitions(aetherdesktop_support PRIVATE AETHER_GPU_SPECTRUM)

    # Apply the manual private-include paths now that AetherSDR exists. Covers
    # Debian multi-arch and Windows/macOS aqt installs that lack the Qt6::GuiPrivate
    # target (headers present on disk — located during detection above).
    if(DEBIAN_GPU_FIX_REQUIRED)
        message(STATUS "Applying private QtGui include paths to AetherSDR (${DEBIAN_PRIVATE_INC})")
        target_include_directories(AetherSDR PRIVATE
            "${DEBIAN_PRIVATE_INC}/QtGui/${Qt6_VERSION}"
            "${DEBIAN_PRIVATE_INC}/QtGui/${Qt6_VERSION}/QtGui"
        )
        target_include_directories(aetherdesktop_support PRIVATE
            "${DEBIAN_PRIVATE_INC}/QtGui/${Qt6_VERSION}"
            "${DEBIAN_PRIVATE_INC}/QtGui/${Qt6_VERSION}/QtGui"
        )
    elseif(QT_FRAMEWORK_PRIVATE_INC)
        # macOS framework layout located during detection. Both dirs, matching
        # what Qt's own Qt6::Gui generator expression adds when the private
        # module is available: <ver>/ resolves QtGui/private/... spellings,
        # <ver>/QtGui/ resolves the <rhi/qrhi.h> the spectrum widgets include.
        message(STATUS "Applying framework private QtGui include paths to AetherSDR (${QT_FRAMEWORK_PRIVATE_INC})")
        target_include_directories(AetherSDR PRIVATE
            "${QT_FRAMEWORK_PRIVATE_INC}"
            "${QT_FRAMEWORK_PRIVATE_INC}/QtGui"
        )
        target_include_directories(aetherdesktop_support PRIVATE
            "${QT_FRAMEWORK_PRIVATE_INC}"
            "${QT_FRAMEWORK_PRIVATE_INC}/QtGui"
        )
    endif()

    if(TARGET Qt6::GuiPrivate)
        target_link_libraries(AetherSDR PRIVATE Qt6::GuiPrivate)
        target_link_libraries(aetherdesktop_support PRIVATE Qt6::GuiPrivate)
    elseif(NOT DEBIAN_GPU_FIX_REQUIRED AND NOT QT_FRAMEWORK_PRIVATE_INC)
        # No GuiPrivate target and neither manual path applied — last resort:
        # locate the rhi/ headers within the Qt6::Gui include dirs. Qt's macOS
        # framework layout used to land here and no longer does (the branch
        # above handles it), so this now covers only distributions that expose
        # rhi/ directly on the Qt6::Gui include path.
        get_target_property(_qt_gui_inc Qt6::Gui INTERFACE_INCLUDE_DIRECTORIES)
        foreach(_dir IN LISTS _qt_gui_inc)
            if(EXISTS "${_dir}/rhi/qrhi.h")
                break() # already on the include path via Qt6::Gui
            endif()
            file(GLOB _priv_dirs "${_dir}/${Qt6_VERSION}/QtGui")
            foreach(_pd IN LISTS _priv_dirs)
                if(EXISTS "${_pd}/rhi/qrhi.h")
                    target_include_directories(AetherSDR PRIVATE "${_pd}")
                    target_include_directories(aetherdesktop_support PRIVATE "${_pd}")
                    message(STATUS "QRhi headers found at ${_pd}/rhi/")
                    break()
                endif()
            endforeach()
        endforeach()
    endif()

    # Shaders in this list get qsb's default GLSL set (100es/120/150). Anything
    # using GLSL 130+ syntax (e.g. the `flat` qualifier) must NOT go here — the
    # 120 slice would bake illegal code that only the driver rejects, on-device,
    # where CI can't see it. Put such shaders in the GLSL-130+ block below;
    # tools/check_shader_dialects.py fails the build-gate if they land here.
    qt_add_shaders(AetherSDR "aether_shaders"
        PREFIX "/shaders"
        FILES
            resources/shaders/texturedquad.vert
            resources/shaders/texturedquad.frag
            resources/shaders/texturedquad_rowframes.frag
            resources/shaders/texturedquad_rowvalues.frag
            resources/shaders/overlay.vert
            resources/shaders/overlay.frag
            resources/shaders/overlay_frequency_preview.frag
            resources/shaders/spectrum.vert
            resources/shaders/spectrum.frag
            resources/shaders/panscope.frag
            resources/shaders/wavescope.frag
    )

    # Shaders needing GLSL 130+. dss_mesh (3D-FFT stacked-trace) is the only one
    # today: it uses the `flat` interpolation qualifier — added for ridge
    # stability in #4539 — which is legal only in GLSL 130 / ES 300 and later.
    # SPIRV-Cross cannot lower an interpolation qualifier the way it lowers
    # explicit locations and UBO blocks, so `flat` reaches every baked slice
    # verbatim; the qsb default (100es, 120, 150) therefore bakes a 120 slice
    # containing `flat varying float …`, which is a syntax error, and a 100es
    # slice where `flat` is a reserved word. Both still BAKE — qsb exits 0 — so
    # the only symptom is a driver rejecting the shader at runtime.
    #
    # Bake instead the flat-capable slices our GL backends actually report:
    # 130 (OpenGL 3.0, e.g. Mesa compat-profile caps), 140 (desktop OpenGL 3.1 —
    # the Raspberry Pi's v3d driver, which is what #4746 hit: no 140 slice baked,
    # so QRhi fell back to 120 and the 3D FFT was silently disabled), 150
    # (OpenGL 3.2+, what desktop GPUs already selected — byte-identical to
    # before), and 300es (OpenGL ES 3, which previously matched only the illegal
    # 100es slice). HLSL 50 / MSL 12 / SPIR-V are untouched: only GLSL is
    # overridden, so the D3D11, Metal and Vulkan paths bake exactly as before.
    #
    # On an older GL<3.0 / GLES2 context no slice matches. QShader stays valid,
    # so this is NOT caught by the vs.isValid() guard — QRhi finds no GLSL code
    # and the m_dssMeshFillPipeline->create() call in
    # SpectrumWidget::initDssMeshPipeline fails, m_dssMeshReady stays false, and
    # the CPU image fallback still renders the 3D FFT. That is no worse than
    # before: those contexts previously selected 120/100es, which never
    # compiled. No shader-source change — #4539's `flat` is preserved.
    # Complementary to #4730 (OpenGL outline rendering).
    qt_add_shaders(AetherSDR "aether_shaders_glsl130"
        PREFIX "/shaders"
        GLSL "130,140,150,300es"
        FILES
            resources/shaders/dss_mesh.vert
            resources/shaders/dss_mesh.frag
    )
endif()

# Bundled libmspack (LGPL-2.1) — CAB+LZX decompression for the v4.2+ MSI
# firmware-installer extraction path. See third_party/libmspack/README.md.
if (USE_SYSTEM_MSPACK)
    find_package(PkgConfig REQUIRED)
    if(PkgConfig_FOUND)
        pkg_check_modules(libmspack REQUIRED IMPORTED_TARGET libmspack)
    endif()
else()
    add_subdirectory(third_party/libmspack)
endif()

# Bundled RtMidi (MIT license) — MIDI controller support on all platforms
message(STATUS "MIDI controller support enabled (RtMidi)")
target_compile_definitions(aethercore PUBLIC HAVE_MIDI) # gui MidiMappingDialog + MainWindow check it too
target_sources(aethercore PRIVATE
    src/core/MidiControlManager.cpp
    src/core/MidiSettings.cpp)
target_sources(AetherSDR PRIVATE
    src/gui/MidiMappingDialog.cpp)
if (USE_SYSTEM_RTMIDI)
    find_package(PkgConfig REQUIRED)
    if(PkgConfig_FOUND)
        pkg_check_modules(rtmidi REQUIRED IMPORTED_TARGET rtmidi)
    endif()
    target_link_libraries(aethercore PUBLIC PkgConfig::rtmidi)
else()
    target_sources(aethercore PRIVATE third_party/rtmidi/RtMidi.cpp)
    if(MSVC)
        set_source_files_properties(third_party/rtmidi/RtMidi.cpp PROPERTIES COMPILE_FLAGS "/w")
    else()
        set_source_files_properties(third_party/rtmidi/RtMidi.cpp PROPERTIES COMPILE_FLAGS "-w")
    endif()
    # PUBLIC: MidiControlManager.h includes RtMidi.h
    target_include_directories(aethercore PUBLIC third_party/rtmidi)
endif()

if(APPLE)
    # RtMidi backend selectors — PUBLIC because MidiControlManager.h includes
    # RtMidi.h (its class layout is backend-conditional in places).
    target_compile_definitions(aethercore PUBLIC __MACOSX_CORE__)
    target_link_libraries(aethercore PRIVATE "-framework CoreMIDI" "-framework CoreAudio" "-framework CoreFoundation" "-framework IOKit")
elseif(WIN32)
    target_compile_definitions(aethercore PUBLIC __WINDOWS_MM__)
    target_link_libraries(aethercore PRIVATE winmm)
    target_link_libraries(aethercore PRIVATE dxgi)  # GpuSelector adapter enumeration
else()
    target_compile_definitions(aethercore PUBLIC __LINUX_ALSA__)
    find_package(PkgConfig REQUIRED)
    if(PkgConfig_FOUND)
        pkg_check_modules(alsa REQUIRED IMPORTED_TARGET alsa)
    endif()
    target_link_libraries(aethercore PRIVATE PkgConfig::alsa)
endif()

# hidapi — USB HID encoder support (Stream Deck, Icom RC-28, Griffin PowerMate, Contour Shuttle)
# Windows: run scripts/setup/setup-hidapi.ps1 first to download and build hidapi
# Linux:   apt install libhidapi-dev
# macOS:   brew install hidapi
if(WIN32)
    set(HIDAPI_ROOT "${CMAKE_SOURCE_DIR}/third_party/hidapi")
    if(EXISTS "${HIDAPI_ROOT}/include/hidapi/hidapi.h")
        set(HIDAPI_FOUND TRUE)
        set(HIDAPI_INCLUDE_DIRS "${HIDAPI_ROOT}/include")
        set(HIDAPI_LIBRARIES "${HIDAPI_ROOT}/lib/hidapi.lib")
        set(HIDAPI_DLL "${HIDAPI_ROOT}/bin/hidapi.dll")
    else()
        message(WARNING "hidapi not found. Run scripts/setup/setup-hidapi.ps1 to download it. "
                        "USB HID device support (Stream Deck, etc.) will be disabled.")
    endif()
else()
    if(PkgConfig_FOUND)
        pkg_check_modules(HIDAPI hidapi-hidraw)
        if(NOT HIDAPI_FOUND)
            pkg_check_modules(HIDAPI hidapi-libusb)
        endif()
        if(NOT HIDAPI_FOUND)
            pkg_check_modules(HIDAPI hidapi)
        endif()
        if(HIDAPI_FOUND)
            set(HIDAPI_LIBRARIES ${HIDAPI_LINK_LIBRARIES})
        endif()
    endif()
endif()

# RTL-SDR hardware backend — IRadioBackend implementor (family "rtl")
if(PkgConfig_FOUND)
    pkg_check_modules(RTLSDR IMPORTED_TARGET librtlsdr)
    pkg_check_modules(RTL_FFTW3F IMPORTED_TARGET fftw3f)
endif()

# vcpkg / Homebrew / hand-built installs ship no .pc file. Fall back to a
# plain header+library probe so the switch below is reachable on every
# platform, not only the pkg-config ones.
if(ENABLE_RTL AND NOT RTLSDR_FOUND)
    find_path(RTLSDR_INCLUDE_DIR rtl-sdr.h HINTS "${CMAKE_SOURCE_DIR}/third_party/rtl-deps/include")
    find_library(RTLSDR_LIBRARY NAMES rtlsdr librtlsdr HINTS "${CMAKE_SOURCE_DIR}/third_party/rtl-deps/lib")
    if(RTLSDR_INCLUDE_DIR AND RTLSDR_LIBRARY)
        add_library(RtlSdr::RtlSdr UNKNOWN IMPORTED)
        set_target_properties(RtlSdr::RtlSdr PROPERTIES
            IMPORTED_LOCATION "${RTLSDR_LIBRARY}"
            INTERFACE_INCLUDE_DIRECTORIES "${RTLSDR_INCLUDE_DIR}")
        set(RTLSDR_FOUND TRUE)
        set(RTLSDR_TARGET RtlSdr::RtlSdr)
    endif()
else()
    set(RTLSDR_TARGET PkgConfig::RTLSDR)
endif()

if(ENABLE_RTL AND NOT RTL_FFTW3F_FOUND)
    find_path(RTL_FFTW3F_INCLUDE_DIR fftw3.h HINTS "${CMAKE_SOURCE_DIR}/third_party/fftw3/include")
    find_library(RTL_FFTW3F_LIBRARY NAMES fftw3f libfftw3f libfftw3f-3 HINTS "${CMAKE_SOURCE_DIR}/third_party/fftw3/lib")
    if(RTL_FFTW3F_INCLUDE_DIR AND RTL_FFTW3F_LIBRARY)
        add_library(RtlFftw3f::RtlFftw3f UNKNOWN IMPORTED)
        set_target_properties(RtlFftw3f::RtlFftw3f PROPERTIES
            IMPORTED_LOCATION "${RTL_FFTW3F_LIBRARY}"
            INTERFACE_INCLUDE_DIRECTORIES "${RTL_FFTW3F_INCLUDE_DIR}")
        set(RTL_FFTW3F_FOUND TRUE)
        set(RTL_FFTW3F_TARGET RtlFftw3f::RtlFftw3f)
    endif()
else()
    set(RTL_FFTW3F_TARGET PkgConfig::RTL_FFTW3F)
endif()

if(NOT ENABLE_RTL)
    message(STATUS "RTL-SDR ... disabled by ENABLE_RTL=OFF")
elseif(RTLSDR_FOUND AND RTL_FFTW3F_FOUND)
    message(STATUS "RTL-SDR ... found with fftw3f — RtlSdrBackend enabled")
    set(AETHER_BACKEND_RTL ON)
    target_compile_definitions(aethercore PUBLIC AETHER_BACKEND_RTL)
    target_link_libraries(aethercore PRIVATE ${RTLSDR_TARGET} ${RTL_FFTW3F_TARGET})
    target_sources(aethercore PRIVATE
        src/core/backends/rtl/RtlSdrBackend.cpp
        src/core/backends/rtl/RtlSdrBackend.h
        src/core/backends/rtl/RtlSdrWorker.cpp
        src/core/backends/rtl/RtlSdrWorker.h
        src/core/backends/rtl/RtlSdrDdc.cpp
        src/core/backends/rtl/RtlSdrDdc.h
        src/core/backends/rtl/RtlTcpDevice.cpp
        src/core/backends/rtl/RtlTcpDevice.h
        src/core/backends/rtl/RtlTcpPacer.h
        src/core/backends/rtl/RtlTcpStreamClock.h)
elseif(RTLSDR_FOUND AND NOT RTL_FFTW3F_FOUND)
    message(STATUS "RTL-SDR ... disabled — librtlsdr found but fftw3f missing. Install fftw3f (e.g. libfftw3-dev), or configure with -DENABLE_RTL=OFF.")
else()
    message(STATUS "RTL-SDR ... disabled — librtlsdr not found")
endif()

include(cmake/AetherRequireRtl.cmake)
aether_require_rtl()

# Stage RTL independently of the optional NR4 feature.
if(WIN32 AND AETHER_BACKEND_RTL)
    foreach(_rtl_dll
            "${CMAKE_SOURCE_DIR}/third_party/rtl-deps/bin/rtlsdr.dll"
            "${CMAKE_SOURCE_DIR}/third_party/rtl-deps/bin/libusb-1.0.dll"
            "${CMAKE_SOURCE_DIR}/third_party/fftw3/bin/libfftw3f-3.dll")
        if(EXISTS "${_rtl_dll}")
            foreach(_rtl_app AetherSDR aetherd)
                add_custom_command(TARGET ${_rtl_app} POST_BUILD
                    COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${_rtl_dll}" "$<TARGET_FILE_DIR:${_rtl_app}>")
            endforeach()
        elseif(REQUIRE_RTL)
            message(FATAL_ERROR "Required RTL runtime missing: ${_rtl_dll}; run scripts/setup/setup-rtl-deps.ps1 and setup-fftw.ps1")
        endif()
    endforeach()
endif()

# Ulanzi Dial backend — one per platform.  All three implementations
# expose the same Qt signal contract (see UlanziDialBackend.h); the
# mapper dialog and MainWindow dispatcher are unchanged across
# platforms.  See #3232 for the design.
target_sources(aethercore PRIVATE
    src/core/RtlSdrDiscovery.cpp    # RTL-SDR discovery — compiled unconditionally, stubbed internally when librtlsdr absent
    src/core/RtlSdrDiscovery.h
    src/core/UlanziDialBackend.h    # header-only Q_OBJECT — listed so AUTOMOC mocs it in the engine
    src/core/UlanziChordDecoder.cpp # chord decode shared by all three backends (ulanzi_chord_decoder_test)
    src/core/UlanziChordDecoder.h
    src/core/UlanziDialMappings.cpp # pill->action document owner (ulanzi_mapping_migration_test)
    src/core/UlanziDialMappings.h
    src/core/backends/IRadioBackend.h)  # aetherd RFC step 2.1: radio-facing seam (§5.5); header-only Q_OBJECT
target_sources(AetherSDR PRIVATE
    src/gui/UlanziDialMapperDialog.cpp
    src/gui/UlanziDialMapperDialog.h)
if(UNIX AND NOT APPLE)
    target_sources(aethercore PRIVATE
        src/core/EvdevEncoderManager.cpp
        src/core/EvdevEncoderManager.h)
endif()
if(WIN32)
    target_sources(aethercore PRIVATE
        src/core/UlanziDialWindowsManager.cpp
        src/core/UlanziDialWindowsManager.h)
endif()
if(APPLE)
    target_sources(aethercore PRIVATE
        src/core/UlanziDialMacOSManager.cpp
        src/core/UlanziDialMacOSManager.h)
    target_link_libraries(aethercore PRIVATE
        "-framework IOKit"
        "-framework CoreFoundation")
endif()

if(HIDAPI_FOUND)
    message(STATUS "hidapi found — USB HID encoder support enabled")
    # PUBLIC: gui (MainWindow_Controllers.cpp) includes hidapi.h and checks
    # HAVE_HIDAPI directly.
    target_compile_definitions(aethercore PUBLIC HAVE_HIDAPI)
    target_sources(aethercore PRIVATE
        src/core/HidDiscovery.cpp
        src/core/HidDiscovery.h
        src/core/HidEncoderManager.cpp
        src/core/HidEncoderManager.h
        src/core/HidDeviceParser.cpp
        src/core/HidDeviceParser.h
        src/core/Ctr2HidapiPort.cpp
        src/core/Ctr2HidapiPort.h
        src/core/ShuttleRateIntegrator.h)
    target_sources(AetherSDR PRIVATE
        src/gui/RC28MappingDialog.cpp
        src/gui/RC28MappingDialog.h)
    set(HIDAPI_NORMALIZED_INCLUDE_DIRS ${HIDAPI_INCLUDE_DIRS})
    foreach(hidapi_dir IN LISTS HIDAPI_INCLUDE_DIRS)
        if(EXISTS "${hidapi_dir}/hidapi.h")
            get_filename_component(hidapi_leaf "${hidapi_dir}" NAME)
            if(hidapi_leaf STREQUAL "hidapi")
                get_filename_component(hidapi_parent "${hidapi_dir}" DIRECTORY)
                list(APPEND HIDAPI_NORMALIZED_INCLUDE_DIRS "${hidapi_parent}")
            endif()
        endif()
    endforeach()
    list(REMOVE_DUPLICATES HIDAPI_NORMALIZED_INCLUDE_DIRS)
    target_include_directories(aethercore PUBLIC ${HIDAPI_NORMALIZED_INCLUDE_DIRS})
    # pkg_check_modules sets HIDAPI_LIBRARIES to a bare name ("hidapi"), so the
    # link needs the -L that HIDAPI_LIBRARY_DIRS carries — exactly as portaudio
    # and fftw3 do below. hidapi was the one dependency missing it, and it went
    # unnoticed because the only prefix it ever came from on macOS was
    # Homebrew's, already covered by the global link_directories() near the top
    # of this file. #4706 moved hidapi to a from-source prefix so it could be
    # built at the deployment target, which is off every default search path:
    # CMake still reported "Found hidapi, version 0.15.0" from the .pc file and
    # the DMG build then died at 100% with "ld: library 'hidapi' not found".
    # Empty on Windows, where HIDAPI_LIBRARIES is a full path — a no-op there.
    #
    # PUBLIC, not PRIVATE: aethercore is a STATIC library, so the link that has
    # to resolve -lhidapi is the AetherSDR executable's. PRIVATE link libraries
    # still reach it (CMake records them behind $<LINK_ONLY:>), but PRIVATE link
    # DIRECTORIES do not — which produces exactly one symptom, -lhidapi on the
    # exe link line with no -L to find it by. PRIVATE here was tried first and
    # failed the DMG build the same way.
    target_link_directories(aethercore PUBLIC ${HIDAPI_LIBRARY_DIRS})
    target_link_libraries(aethercore PRIVATE ${HIDAPI_LIBRARIES})
    # Copy DLL to build dir on Windows
    if(WIN32 AND HIDAPI_DLL)
        add_custom_command(TARGET AetherSDR POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${HIDAPI_DLL}" "$<TARGET_FILE_DIR:AetherSDR>"
            COMMENT "Copying hidapi.dll to build directory"
        )
    endif()
else()
    message(STATUS "hidapi not found — USB HID encoder support disabled")
endif()

# ONNX Runtime — powers the CNN signal classifier AND the ASR ONNX features
# (Silero VAD + speaker labeling). Release builds get a prebuilt drop under
# third_party/onnxruntime via the setup scripts (checked first, all platforms);
# dev boxes can also use a system install.
#   Linux/macOS: scripts/setup/setup-onnxruntime.sh   (or: brew install onnxruntime / apt)
#   Windows:     scripts/setup/setup-onnxruntime.ps1
set(ORT_ROOT "${CMAKE_SOURCE_DIR}/third_party/onnxruntime")
if(EXISTS "${ORT_ROOT}/include/onnxruntime_cxx_api.h")
    # Prebuilt drop from the setup scripts — used by the release builds.
    set(ORT_FOUND TRUE)
    set(ORT_INCLUDE_DIRS "${ORT_ROOT}/include")
    if(WIN32)
        set(ORT_LIBRARIES "${ORT_ROOT}/lib/onnxruntime.lib")
        file(GLOB ORT_DLLS "${ORT_ROOT}/bin/*.dll" "${ORT_ROOT}/lib/*.dll")
    else()
        # Link the unversioned symlink; keep every versioned object for packaging.
        file(GLOB ORT_RUNTIME_LIBS
            "${ORT_ROOT}/lib/libonnxruntime.so*" "${ORT_ROOT}/lib/libonnxruntime*.dylib")
        if(APPLE)
            set(ORT_LIBRARIES "${ORT_ROOT}/lib/libonnxruntime.dylib")
        else()
            set(ORT_LIBRARIES "${ORT_ROOT}/lib/libonnxruntime.so")
        endif()
    endif()
elseif(NOT WIN32)
    if(PkgConfig_FOUND)
        pkg_check_modules(ORT libonnxruntime)
    endif()
    if(NOT ORT_FOUND)
        find_library(ORT_LIB onnxruntime)
        find_path(ORT_INC onnxruntime_cxx_api.h)
        if(ORT_LIB AND ORT_INC)
            set(ORT_FOUND TRUE)
            set(ORT_LIBRARIES ${ORT_LIB})
            set(ORT_INCLUDE_DIRS ${ORT_INC})
        endif()
    endif()
endif()
if(ORT_FOUND)
    message(STATUS "ONNX Runtime found — ASR ONNX (Silero VAD, speaker labeling) + signal classifier enabled")
elseif(REQUIRE_ASR_ONNX)
    message(FATAL_ERROR "REQUIRE_ASR_ONNX is set but ONNX Runtime was not found. "
        "Run scripts/setup/setup-onnxruntime.sh (Linux/macOS) or setup-onnxruntime.ps1 (Windows) "
        "to stage a prebuilt runtime under third_party/onnxruntime, then reconfigure.")
else()
    message(STATUS "ONNX Runtime not found — ASR ONNX features + signal classifier disabled "
        "(set REQUIRE_ASR_ONNX=ON to make this a hard error in release builds)")
endif()

# sherpa-onnx (detected further below) bundles the SAME ONNX Runtime version we
# stage (1.27 — the setup scripts are pinned to match). If it's staged, link its
# libonnxruntime for our ORT code too, so the app ships/loads a single runtime
# instead of two identical copies, and there's no rpath ambiguity.
#
# macOS is the exception, and it goes the other way: same version, but NOT the
# same binary. k2-fsa build their copy on whatever macOS their runner happens to
# be, which stamps LC_BUILD_VERSION minos 15.5 into both slices of the
# universal2 archive; Microsoft's own 1.27.0 build is 14.0. dyld enforces that
# stamp on every dylib macdeployqt stages, so preferring sherpa's would set the
# DMG's real minimum macOS to 15.5 no matter what CMAKE_OSX_DEPLOYMENT_TARGET
# says — the app would not launch at all below it, which is #4532.
# setup-sherpa-onnx.sh deletes sherpa's copy on macOS for the same reason; the
# install name and C API are identical, so sherpa's own dylib resolves against
# the upstream runtime unchanged. Upstream publishes no x86_64 macOS build, so
# Intel Macs get no ORT and no sherpa backend at all — see macos-dmg.yml.
if(ORT_FOUND AND EXISTS "${CMAKE_SOURCE_DIR}/third_party/sherpa-onnx/lib")
    if(WIN32)
        # sherpa's Windows bundle carries onnxruntime.lib + onnxruntime.dll; link
        # its import lib and drop our ORT DLL copy (sherpa's onnxruntime.dll ships
        # via SHERPA_DLLS) so only one onnxruntime.dll lands next to the exe.
        if(EXISTS "${CMAKE_SOURCE_DIR}/third_party/sherpa-onnx/lib/onnxruntime.lib")
            set(ORT_LIBRARIES "${CMAKE_SOURCE_DIR}/third_party/sherpa-onnx/lib/onnxruntime.lib")
            set(ORT_DLLS "")
            message(STATUS "ONNX Runtime: sharing sherpa-onnx's bundled 1.27 runtime (one copy for the app)")
        endif()
    elseif(APPLE)
        message(STATUS "ONNX Runtime: keeping the upstream 1.27 runtime, not sherpa's "
            "(sherpa's macOS build is stamped minos 15.5 and would become the bundle's floor)")
    else()
        file(GLOB _sherpa_ort
            "${CMAKE_SOURCE_DIR}/third_party/sherpa-onnx/lib/libonnxruntime.so")
        if(_sherpa_ort)
            list(GET _sherpa_ort 0 ORT_LIBRARIES)
            message(STATUS "ONNX Runtime: sharing sherpa-onnx's bundled 1.27 runtime (one copy for the app)")
        endif()
    endif()
endif()

if(PORTAUDIO_FOUND)
    target_sources(aethercore PRIVATE src/core/CwSidetonePortAudioSink.cpp)
    target_compile_definitions(aethercore PUBLIC HAVE_PORTAUDIO)
    target_include_directories(aethercore PRIVATE ${PORTAUDIO_INCLUDE_DIRS})
    # PUBLIC for the reason spelled out at the hidapi block above: aethercore is
    # static, so a PRIVATE link directory never reaches the executable that does
    # the linking. portaudio has not failed yet only because its library has so
    # far always sat on a default search path; that stopped being guaranteed when
    # #4706 moved it into third_party/macos-deps.
    target_link_directories(aethercore PUBLIC ${PORTAUDIO_LIBRARY_DIRS})
    target_link_libraries(aethercore PRIVATE ${PORTAUDIO_LIBRARIES})
endif()

if(FFTW3_FOUND)
    target_compile_definitions(aethercore PUBLIC HAVE_FFTW3
        # On Windows lld-link (used by ClangCL) requires explicit dllimport
        # declarations; define FFTW_DLL so fftw3.h emits __declspec(dllimport)
        # and the linker can resolve __imp_fftwf_* symbols from the import lib.
        $<$<BOOL:${WIN32}>:FFTW_DLL>)
    # PUBLIC: core/SpectralNR.h includes <fftw3.h> under HAVE_FFTW3 (also
    # PUBLIC), and SpectralNR.h is pulled in by AudioEngine.h — a header many
    # gui TUs include. A PRIVATE include dir is lost to the exe, so those gui
    # TUs fail to find fftw3.h wherever it is off the default path (Windows
    # bundled third_party/fftw3). The library link stays PRIVATE (symbols reach
    # the exe transitively through the static lib).
    target_include_directories(aethercore PUBLIC ${FFTW3_INCLUDE_DIRS})
    # PUBLIC — same static-library propagation rule as hidapi and portaudio.
    target_link_directories(aethercore PUBLIC ${FFTW3_LIBRARY_DIRS})
    target_link_libraries(aethercore PRIVATE ${FFTW3_LIBRARIES})
    # Copy DLL to build dir on Windows
    if(WIN32 AND FFTW3_DLL)
        add_custom_command(TARGET AetherSDR POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${FFTW3_DLL}" "$<TARGET_FILE_DIR:AetherSDR>"
            COMMENT "Copying libfftw3-3.dll to build directory"
        )
    endif()
endif()

target_sources(aethercore PRIVATE src/models/CwRxModel.cpp src/models/CwRxModel.h)
target_sources(aethercore PRIVATE src/models/RttyRxModel.cpp src/models/RttyRxModel.h
    src/models/FldigiRttyRxBackend.cpp src/models/FldigiRttyRxBackend.h
    src/models/RttyTxModel.cpp src/models/RttyTxModel.h)

# Neural CW receive decoders (RFC #4817): built wherever ONNX Runtime is found
# (Apple Silicon, Linux, Windows; the pinned runtime has no Intel-macOS build).
# Their models are never shipped: each downloads on first use from its upstream
# release at a pinned size and SHA-256.
# Empty selects the published release; a value replaces it. Not a cache default,
# so build directories configured before the release keep downloading.
set(DEEPFIST_MODEL_BASE_URL "" CACHE STRING "DeepFist asset directory override (empty = the published release)")
set(_deepfist_model_url "https://github.com/n9bc/DeepFist/releases/download/exp27_bt-champion/")
if(DEEPFIST_MODEL_BASE_URL)
    set(_deepfist_model_url "${DEEPFIST_MODEL_BASE_URL}")
endif()
target_compile_definitions(aethercore PRIVATE DEEPFIST_MODEL_BASE_URL="${_deepfist_model_url}")

if(ORT_FOUND)
    target_compile_definitions(aethercore PUBLIC HAVE_ONNX)
    # Every CW receive backend beyond ggmorse needs ONNX Runtime, so this one
    # gate decides whether the CW panel offers a decoder selector (RFC #4817).
    target_compile_definitions(aethercore PUBLIC HAVE_DEEPFIST HAVE_DEEPCW HAVE_CW_RX_BACKENDS)
    target_sources(aethercore PRIVATE
        src/models/DeepFistCwModel.cpp src/models/DeepFistCwModel.h
        src/core/deepfist/DeepFistStream.cpp
        third_party/deepfist/DeepFistConditioner.cpp
        third_party/deepfist/DeepFistSpectrogram.cpp
        third_party/deepfist/DeepFistCtc.cpp
        third_party/deepfist/DeepFistModel.cpp
        src/core/DeepCwEngine.cpp src/core/DeepCwEngine.h
        src/core/DeepCwCommitter.cpp src/core/DeepCwCommitter.h
        src/models/DeepCwRxBackend.cpp src/models/DeepCwRxBackend.h
        src/models/DeepRttyRxBackend.cpp src/models/DeepRttyRxBackend.h
        src/core/CwModelAssets.cpp src/core/CwModelAssets.h)
    target_include_directories(aethercore PRIVATE "${CMAKE_SOURCE_DIR}/third_party/deepfist")
    # PUBLIC include dir: core/SignalClassifier.h includes onnxruntime under
    # HAVE_ONNX (PUBLIC) and is pulled in by gui/MainWindow.h. Same transitive
    # leak as FFTW3 above. Library link stays PRIVATE (transitive via the lib).
    target_include_directories(aethercore PUBLIC ${ORT_INCLUDE_DIRS})
    target_link_libraries(aethercore PRIVATE ${ORT_LIBRARIES})
    if(WIN32 AND ORT_DLLS)
        foreach(_ort_dll IN LISTS ORT_DLLS)
            add_custom_command(TARGET AetherSDR POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${_ort_dll}" "$<TARGET_FILE_DIR:AetherSDR>"
                COMMENT "Copying ONNX Runtime DLL to build directory")
        endforeach()
    endif()
    # Give aetherasr the same ONNX Runtime so SileroVad can run the learned VAD
    # (the segmenter falls back to energy VAD when this isn't built).
    if(TARGET aetherasr)
        target_compile_definitions(aetherasr PRIVATE HAVE_ONNX)
        target_include_directories(aetherasr PRIVATE ${ORT_INCLUDE_DIRS})
        target_link_libraries(aetherasr PRIVATE ${ORT_LIBRARIES})
    endif()
endif()

# sherpa-onnx — optional non-whisper ASR backend (offline models via its C API:
# transducer / Moonshine / Paraformer / CTC …). Staged under third_party/sherpa-onnx
# by scripts/setup/setup-sherpa-onnx.sh (Linux/macOS). Ships its own ONNX Runtime.
set(SHERPA_ROOT "${CMAKE_SOURCE_DIR}/third_party/sherpa-onnx")
if(EXISTS "${SHERPA_ROOT}/include/sherpa-onnx/c-api/c-api.h")
    set(SHERPA_FOUND TRUE)
    set(SHERPA_INCLUDE_DIRS "${SHERPA_ROOT}/include")
    if(WIN32)
        set(SHERPA_LIBRARIES "${SHERPA_ROOT}/lib/sherpa-onnx-c-api.lib")
        file(GLOB SHERPA_DLLS "${SHERPA_ROOT}/bin/*.dll" "${SHERPA_ROOT}/lib/*.dll")
    elseif(APPLE)
        set(SHERPA_LIBRARIES "${SHERPA_ROOT}/lib/libsherpa-onnx-c-api.dylib")
        file(GLOB SHERPA_RUNTIME_LIBS "${SHERPA_ROOT}/lib/*.dylib")
    else()
        set(SHERPA_LIBRARIES "${SHERPA_ROOT}/lib/libsherpa-onnx-c-api.so")
        file(GLOB SHERPA_RUNTIME_LIBS "${SHERPA_ROOT}/lib/*.so*")
    endif()
endif()
if(SHERPA_FOUND AND TARGET aetherasr)
    message(STATUS "sherpa-onnx found — non-whisper ASR backend enabled")
    target_compile_definitions(aetherasr PRIVATE HAVE_SHERPA)
    target_include_directories(aetherasr PRIVATE ${SHERPA_INCLUDE_DIRS})
    target_link_libraries(aetherasr PRIVATE ${SHERPA_LIBRARIES})
    if(WIN32 AND SHERPA_DLLS)
        foreach(_sh_dll IN LISTS SHERPA_DLLS)
            add_custom_command(TARGET AetherSDR POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${_sh_dll}" "$<TARGET_FILE_DIR:AetherSDR>"
                COMMENT "Copying sherpa-onnx DLL to build directory")
        endforeach()
    endif()
elseif(REQUIRE_ASR_SHERPA)
    message(FATAL_ERROR "REQUIRE_ASR_SHERPA is set but sherpa-onnx was not found. "
        "Run scripts/setup/setup-sherpa-onnx.sh to stage it under third_party/sherpa-onnx.")
else()
    message(STATUS "sherpa-onnx not found — non-whisper ASR backend disabled "
        "(run scripts/setup/setup-sherpa-onnx.sh to enable)")
endif()

# RADE V2 (docs/architecture/rade-v2-waveform-design.md). The codec and the
# RAD2 wiring are wrapped in #ifdef AETHER_ENABLE_RADE_V2; the Flex
# client-hosted waveform seam under src/core/backends/flex/ is codec-neutral
# and always built, so its tests run with the option OFF. The option is ON by
# default.
if(ENABLE_RADE_V2)
    target_compile_definitions(aethercore PUBLIC AETHER_ENABLE_RADE_V2)

    # Bench taps. PUBLIC so the definition reaches every target that compiles
    # RADEV2Engine.cpp or includes RadeV2Tap.h — a tap enabled for the library
    # but not for a tool would write half a chain and look like a broken stage.
    if(ENABLE_RADE_V2_TAP)
        target_compile_definitions(aethercore PUBLIC RADE_V2_WAV_TAP)
    endif()
    if(ENABLE_RADE_V2_TAP_RX)
        target_compile_definitions(aethercore PUBLIC RADE_V2_WAV_TAP_RX)
    endif()
    if(RADE_V2_TAP_DIR)
        target_compile_definitions(aethercore PUBLIC RADE_V2_TAP_DIR="${RADE_V2_TAP_DIR}")
    endif()

    # Say out loud what was actually enabled. The whole point of these options
    # is that a silent no-op is expensive here: the cost of getting it wrong is
    # an on-air transmission that cannot be repeated, discovered only by finding
    # an empty directory afterwards.
    if(ENABLE_RADE_V2_TAP OR ENABLE_RADE_V2_TAP_RX)
        message(STATUS "RADE V2 bench taps: TX=${ENABLE_RADE_V2_TAP} RX=${ENABLE_RADE_V2_TAP_RX} dir=${RADE_V2_TAP_DIR}")
    endif()
    message(STATUS "RADE V2 in-process waveform provider ENABLED")
endif()

if(RADE_V2_FOUND)
    # HAVE_OPUS: SmartLink compressed audio uses the same vendored Opus.
    target_compile_definitions(aethercore PUBLIC HAVE_RADE_V2 HAVE_OPUS IS_BUILDING_RADE_API=1)
    target_include_directories(aethercore PRIVATE ${RADE_V2_DIR}/src)
    # rade_text.h, the V2 callsign channel's public API (vendored from
    # freedv-backend). PRIVATE: only RADEV2Engine.cpp needs it, and keeping it
    # off the interface stops it leaking into every consumer of aethercore.
    target_include_directories(aethercore PRIVATE ${RADE_V2_TEXT_DIR}/pipeline)
    if(WIN32)
        target_link_libraries(aethercore PRIVATE opus)
    else()
        target_link_libraries(aethercore PRIVATE opus m)
    endif()
elseif(OPUS_FOUND)
    target_compile_definitions(aethercore PUBLIC HAVE_OPUS)
    target_include_directories(aethercore PRIVATE ${OPUS_INCLUDE_DIRS})
    target_link_libraries(aethercore PRIVATE ${OPUS_LIBRARIES})
endif()

if(ENABLE_SPECBLEACH)
    target_compile_definitions(aethercore PUBLIC HAVE_SPECBLEACH)
    target_include_directories(aethercore PRIVATE
        ${CMAKE_SOURCE_DIR}/third_party/libspecbleach/include
        ${CMAKE_SOURCE_DIR}/third_party/libspecbleach/src)
    if(MSVC AND SPECBLEACH_STATIC_LIB)
        # Link pre-built clang-cl static lib
        add_dependencies(aethercore specbleach_build)
        target_link_libraries(aethercore PRIVATE ${SPECBLEACH_STATIC_LIB})
        # fftw3f (float precision) for Windows
        set(FFTW3F_LIB "${CMAKE_SOURCE_DIR}/third_party/fftw3/lib/fftw3f.lib")
        if(EXISTS ${FFTW3F_LIB})
            target_link_libraries(aethercore PRIVATE ${FFTW3F_LIB})
            set(FFTW3F_DLL "${CMAKE_SOURCE_DIR}/third_party/fftw3/bin/libfftw3f-3.dll")
            add_custom_command(TARGET AetherSDR POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${FFTW3F_DLL}" "$<TARGET_FILE_DIR:AetherSDR>"
                COMMENT "Copying libfftw3f-3.dll to build directory")
        else()
            message(WARNING "fftw3f.lib not found — run scripts/setup/setup-fftw.ps1 and gen-fftw3f-lib.bat")
        endif()
    else()
        # libspecbleach C sources include <fftw3.h> directly — ensure it's
        # findable. PUBLIC for the same transitive reason as the main FFTW3
        # block above (AudioEngine.h -> SpectralNR.h -> <fftw3.h> reaches gui).
        if(FFTW3_INCLUDE_DIRS)
            target_include_directories(aethercore PUBLIC ${FFTW3_INCLUDE_DIRS})
        else()
            find_path(FFTW3_H_DIR fftw3.h HINTS ${CMAKE_SOURCE_DIR}/third_party/fftw3/include)
            if(FFTW3_H_DIR)
                target_include_directories(aethercore PUBLIC ${FFTW3_H_DIR})
            endif()
        endif()
        # libspecbleach uses fftwf (float precision FFTW3)
        if(RTL_FFTW3F_TARGET AND TARGET "${RTL_FFTW3F_TARGET}")
            # NR4 and RTL must use the same float FFTW, including its prefix.
            set(FFTW3F_LIB "${RTL_FFTW3F_TARGET}")
        else()
            find_library(FFTW3F_LIB fftw3f HINTS /opt/homebrew/lib /usr/local/lib ${CMAKE_SOURCE_DIR}/third_party/fftw3/lib)
        endif()
        if(FFTW3F_LIB)
            target_link_libraries(aethercore PRIVATE ${FFTW3F_LIB})
        else()
            message(WARNING "fftw3f not found — NR4 will fail to link")
        endif()
        # Suppress warnings from third-party C code
        set_source_files_properties(${SPECBLEACH_SOURCES} PROPERTIES COMPILE_FLAGS "-w")
    endif()
endif()

# QtAudioBackendGuard loads libpipewire at runtime (dlopen), the way Qt itself
# does, so it has no build-time PipeWire dependency. libdl is part of libc on
# every glibc this tree supports; linked explicitly so the guard does not ride
# on the DFNR or AFX blocks below happening to pull it in.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_libraries(aethercore PRIVATE ${CMAKE_DL_LIBS})
endif()

if(ENABLE_DFNR)
    target_compile_definitions(aethercore PUBLIC HAVE_DFNR)
    target_include_directories(aethercore PRIVATE ${DEEPFILTER_DIR}/include)
    target_link_libraries(aethercore PRIVATE ${DFNR_LIB})
    if(WIN32)
        target_link_libraries(aethercore PRIVATE ws2_32 bcrypt userenv ntdll)
    elseif(APPLE)
        # Rust runtime deps on macOS
        target_link_libraries(aethercore PRIVATE "-framework Security" "-framework CoreFoundation")
    else()
        # Rust runtime deps on Linux
        target_link_libraries(aethercore PRIVATE pthread dl m)
    endif()
    # Copy DLL and model to build directory
    if(DFNR_DLL AND EXISTS ${DFNR_DLL})
        add_custom_command(TARGET AetherSDR POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${DFNR_DLL}" "$<TARGET_FILE_DIR:AetherSDR>"
            COMMENT "Copying deepfilter.dll to build directory")
    endif()
    if(EXISTS "${DFNR_MODEL}" AND NOT AETHER_EMBED_DFNR_MODEL)
        if(APPLE)
            # macOS: place in Resources/ so notarization doesn't reject a
            # non-Mach-O file inside Contents/MacOS/
            add_custom_command(TARGET AetherSDR POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E make_directory
                    "$<TARGET_BUNDLE_DIR:AetherSDR>/Contents/Resources"
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${DFNR_MODEL}" "$<TARGET_BUNDLE_DIR:AetherSDR>/Contents/Resources/"
                COMMENT "Copying DeepFilterNet3 model to app bundle Resources")
        else()
            add_custom_command(TARGET AetherSDR POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${DFNR_MODEL}" "$<TARGET_FILE_DIR:AetherSDR>"
                COMMENT "Copying DeepFilterNet3 model to build directory")
        endif()
    endif()
    # Install the model alongside the binary for cmake --install
    if(NOT APPLE AND NOT AETHER_EMBED_DFNR_MODEL)
        install(FILES "${DFNR_MODEL}"
            DESTINATION "${CMAKE_INSTALL_DATAROOTDIR}/AetherSDR"
            OPTIONAL)
    endif()
endif()

# Optional NVIDIA Maxine AFX GPU denoiser. The AFX runtime (libnv_audiofx +
# the ~2 GB CUDA/TensorRT libs) is NOT linked here — it is dlopen'd at runtime
# from a downloaded/cached pack, so the shipped binary carries none of it.
# We only compile the wrapper (it uses its own minimal NvAFX_* declarations,
# so no NVIDIA headers are vendored) and link the dynamic loader.
if(ENABLE_NVIDIA_AFX)
    # x86_64 ONLY: NVIDIA Maxine AFX ships no ARM runtime, so aarch64 (Raspberry
    # Pi etc. — which also have no NVIDIA GPU) and macOS get the DFNR fallback,
    # not BNR. The arch guard means BNR is simply absent there (no dead button).
    if(((UNIX AND NOT APPLE) OR WIN32) AND CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64")
        # PUBLIC: gui surfaces the BNR button under #ifdef HAVE_NVIDIA_AFX.
        target_compile_definitions(aethercore PUBLIC HAVE_NVIDIA_AFX)
        # Linux loads the AFX runtime via libdl; Windows uses the Win32
        # LoadLibrary family from kernel32 (linked by default).
        if(UNIX)
            target_link_libraries(aethercore PRIVATE ${CMAKE_DL_LIBS})
        endif()
        message(STATUS "NVIDIA AFX GPU denoiser enabled (runtime-loaded)")
    else()
        message(STATUS "NVIDIA AFX GPU denoiser not built (x86_64 Linux/Windows only; macOS/aarch64 use DFNR)")
    endif()
endif()

if(ENABLE_MQTT)
    # HAVE_MQTT gates the project's MQTT client code (MqttApplet,
    # RadioModel plumbing) — must be set regardless of whether
    # libmosquitto is the bundled or the system copy.
    target_compile_definitions(aethercore PUBLIC HAVE_MQTT) # gui MqttApplet checks it
    if (USE_SYSTEM_LIBMOSQUITTO)
        # System libmosquitto is conventionally built with TLS support on
        # distro packages — assume HAVE_MQTT_TLS unless the packager
        # explicitly opted out via -DMQTT_TLS=OFF.
        if(MQTT_TLS)
            target_compile_definitions(aethercore PUBLIC HAVE_MQTT_TLS)
        endif()
    else()
        target_include_directories(aethercore SYSTEM PRIVATE
            ${MOSQUITTO_DIR}/include
            ${MOSQUITTO_DIR}/src)
        target_sources(aethercore PRIVATE ${MOSQUITTO_SOURCES})
        if(OpenSSL_FOUND)
            set(MQTT_TLS_FLAG " -DWITH_TLS")
            target_compile_definitions(aethercore PUBLIC HAVE_MQTT_TLS)
            target_link_libraries(aethercore PRIVATE OpenSSL::SSL OpenSSL::Crypto)
        else()
            set(MQTT_TLS_FLAG "")
        endif()
        if(WIN32)
            set_source_files_properties(${MOSQUITTO_SOURCES} PROPERTIES
                COMPILE_FLAGS "-w -DLIBMOSQUITTO_STATIC -DLIBMOSQCOMMON_STATIC${MQTT_TLS_FLAG}")
            target_compile_definitions(aethercore PRIVATE LIBMOSQUITTO_STATIC LIBMOSQCOMMON_STATIC)
        else()
            set_source_files_properties(${MOSQUITTO_SOURCES} PROPERTIES
                COMPILE_FLAGS "-w -DWITH_THREADING${MQTT_TLS_FLAG}")
        endif()
    endif()
    if(NOT WIN32)
        target_link_libraries(aethercore PRIVATE pthread)
    endif()
endif()

if(HAVE_PIPEWIRE)
    target_compile_definitions(aethercore PUBLIC HAVE_PIPEWIRE) # gui checks HAVE_PIPEWIRE too
    message(STATUS "Linux DAX bridge enabled (PulseAudio pipe modules)")
endif()

if(HAVE_PIPEWIRE_NATIVE)
    target_compile_definitions(aethercore PUBLIC HAVE_PIPEWIRE_NATIVE)
    # SYSTEM: the SPA headers use GNU C extensions -Wpedantic flags in C++.
    target_include_directories(aethercore SYSTEM PRIVATE ${PIPEWIRE_NATIVE_INCLUDE_DIRS})
    target_link_libraries(aethercore PRIVATE ${PIPEWIRE_NATIVE_LIBRARIES})
    target_compile_options(aethercore PRIVATE ${PIPEWIRE_NATIVE_CFLAGS_OTHER})
    message(STATUS "Linux DAX RX uses native pw_stream (libpipewire-0.3 ${PIPEWIRE_NATIVE_VERSION})")
endif()

# Pass project version to code — PUBLIC so main.cpp and gui (About dialog,
# Ax25HfPacketDecodeDialog) see it as before.
target_compile_definitions(aethercore PUBLIC
    AETHERSDR_VERSION="${PROJECT_VERSION}"
)

# Expose the vendored ggml CPU ISA baseline to code (#4986) so the startup
# inventory can compare it against the running CPU: GGML_NATIVE is forced OFF
# above, which in ggml's build system enables this fixed feature set on
# x86-64 (third_party/whisper.cpp/ggml/CMakeLists.txt, INS_ENB). On MSVC,
# FMA/F16C have no separate options — /arch:AVX2 implies both — so the list
# names only the options that exist. Left undefined on system-libwhisper
# builds (their baseline is the distro's choice and unknowable here) and on
# non-x86 hosts (all options default OFF there), which the code reports as
# "unknown"/skips.
set(_aether_ggml_baseline_str "")
if (NOT ENABLE_ASR)
    # No speech engine in this binary — never record a baseline, even if a
    # stale cache still carries GGML_* entries from an earlier ASR configure
    # (which would otherwise arm an ASR warning in an ASR-less build).
elseif (DEFINED _aether_prebuilt_ggml_baseline)
    # Prebuilt whisper-gpu pack (the ASR_USE_PREBUILT_WHISPER_GPU fallback):
    # ggml's CMake never ran, so the baseline comes from the pack's recorded
    # build settings above.
    set(_aether_ggml_baseline_str "${_aether_prebuilt_ggml_baseline}")
elseif (USE_SYSTEM_LIBWHISPER)
    # Distro libwhisper: its ISA baseline is the packager's choice and not
    # knowable here. Explicit, not implied by GGML_* being unset — those are
    # cache entries and survive a reconfigure from the vendored engine.
elseif (CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64|i[3-6]86")
    # x86 targets only: ggml defines these options unguarded on every
    # architecture (INS_ENB defaults them ON whenever GGML_NATIVE is forced
    # OFF on a native build), so on ARM they sit ON in the cache while the
    # compile ignores them — scanning them there would stamp an x86 baseline
    # into an ARM binary.
    set(_aether_ggml_baseline "")
    foreach(_aether_isa SSE42 AVX AVX2 FMA F16C BMI2)
        if (DEFINED GGML_${_aether_isa} AND GGML_${_aether_isa})
            list(APPEND _aether_ggml_baseline ${_aether_isa})
        endif()
    endforeach()
    list(JOIN _aether_ggml_baseline "," _aether_ggml_baseline_str)
else()
    set(_aether_ggml_baseline_str "")
endif()
if (NOT _aether_ggml_baseline_str STREQUAL "")
    target_compile_definitions(aethercore PUBLIC
        AETHER_GGML_CPU_BASELINE="${_aether_ggml_baseline_str}"
    )
endif()

# Compiler warnings — same flags for both first-party targets. Vendored
# sources compiled into aethercore keep their per-source -w COMPILE_FLAGS,
# which land after these target options and win (unchanged from monolith).
foreach(_aether_tgt aethercore aetherdesktop_support AetherSDR aetherd)
    if(MSVC)
        target_compile_options(${_aether_tgt} PRIVATE /W3 /Zc:__cplusplus /permissive- /utf-8 /bigobj)
    else()
        # No -fsanitize here: sanitizers are a tree-wide switch now
        # (AETHERSDR_SANITIZER, near the top of this file). Instrumenting these
        # four targets and not the test targets that link them is what made a
        # plain Debug build fail to link (#4833, #5406).
        target_compile_options(${_aether_tgt} PRIVATE
            -Wall -Wextra -Wpedantic
            $<$<CONFIG:Debug>:-g3>
            $<$<CONFIG:Debug>:-fno-omit-frame-pointer>
        )
    endif()
endforeach()

# Development-only, opt-in signing runs after all resource/helper copies.
# Release CI leaves it OFF and retains its Apple signing/notarization workflow.
include(cmake/MacOSDevelopmentSigning.cmake)
if(APPLE)
    set(_aether_development_nested_code)
    if(TARGET aether-dv-waveform)
        list(APPEND _aether_development_nested_code "$<TARGET_FILE:aether-dv-waveform>")
    endif()
    if(Qt6Keychain_FOUND AND EXISTS "${CMAKE_SOURCE_DIR}/third_party/qtkeychain/lib/libqt6keychain.1.dylib")
        list(APPEND _aether_development_nested_code
            "$<TARGET_BUNDLE_CONTENT_DIR:AetherSDR>/Frameworks/libqt6keychain.1.dylib")
    endif()
    aether_sign_macos_development_bundle(AetherSDR ${_aether_development_nested_code})
    unset(_aether_development_nested_code)
endif()

# ── Unit test harnesses ──────────────────────────────────────────────────────
# MOVED: every test target is now declared in tests/tests.cmake, which cut this
# file roughly in half. Do NOT declare a test target here — tests/tests.cmake
# fails the configure step if you do, and tools/check_test_registration.py fails
# the PR in CI.
#
# It is include()d rather than add_subdirectory()'d so that relative paths inside
# it keep resolving against the repository root. The header of that file explains
# why that matters and why it should not be "tidied up" into a subdirectory.
enable_testing()
# DeepCW offline replay harness (RFC #4817 regression take): not built by default.
if(ORT_FOUND)
    add_executable(deepcw_replay EXCLUDE_FROM_ALL
        tools/deepcw_replay.cpp src/core/DeepCwEngine.cpp src/core/DeepCwCommitter.cpp
        src/core/Resampler.cpp)
    target_compile_definitions(deepcw_replay PRIVATE HAVE_ONNX)
    target_include_directories(deepcw_replay PRIVATE src
        ${CMAKE_SOURCE_DIR}/third_party/r8brain ${ORT_INCLUDE_DIRS})
    target_link_libraries(deepcw_replay PRIVATE Qt6::Widgets ${ORT_LIBRARIES})
endif()
include(tests/tests.cmake)


# ── Install rules ────────────────────────────────────────────────────────────
include(GNUInstallDirs)

if(LINUX AND NOT DEFINED CMAKE_INSTALL_RPATH_USE_LINK_PATH)
    # Keep pinned or non-system Qt loadable after install; explicit builder overrides win.
    set_property(TARGET AetherSDR aetherd PROPERTY INSTALL_RPATH_USE_LINK_PATH TRUE)
endif()

if(APPLE)
    install(TARGETS AetherSDR
        BUNDLE DESTINATION .
    )
    # BUNDLE installation copies the existing app directory. Remove the
    # superseded helper if an incremental build tree still contains it.
    install(CODE [[
        file(REMOVE
            "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/AetherSDR.app/Contents/MacOS/aether-dstar-waveform"
            "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/AetherSDR.app/Contents/MacOS/aether-dstar-waveform.exe"
            "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/AetherSDR.app/Contents/MacOS/ThumbDV.cfg"
            "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/AetherSDR.app/Contents/MacOS/AetherDV.cfg")
    ]])
    if(TARGET aether-dv-waveform)
        install(PROGRAMS "$<TARGET_FILE:aether-dv-waveform>"
            DESTINATION AetherSDR.app/Contents/MacOS
        )
        # The manifest is not a Mach-O; keep it out of MacOS/ (codesign) — see
        # the POST_BUILD note above.
        install(FILES third_party/smartsdr-dsp/config/AetherDV.cfg
            DESTINATION AetherSDR.app/Contents/Resources
        )
    endif()
else()
    install(TARGETS AetherSDR
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    )
    if(TARGET aether-dv-waveform)
        install(TARGETS aether-dv-waveform
            RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
        )
        install(FILES third_party/smartsdr-dsp/config/AetherDV.cfg
            DESTINATION ${CMAKE_INSTALL_BINDIR}
        )
        if(LINUX)
            install(FILES packaging/linux/70-aethersdr-thumbdv.rules
                DESTINATION lib/udev/rules.d
            )
        endif()
    endif()
    # The headless engine ships beside the app on Linux, so the AppImage (and
    # an install made from it) can run it: `AetherSDR --aetherd [options]`.
    # aetherd is always a target, but a build of the app alone (the x86_64
    # AppImage builds only named targets) leaves no binary: OPTIONAL then
    # installs without it.
    if(LINUX)
        install(TARGETS aetherd
            RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
            OPTIONAL
        )
    endif()
    if(LINUX AND HIDAPI_FOUND)
        install(FILES packaging/linux/70-aethersdr-ctr2.rules
            DESTINATION lib/udev/rules.d
        )
    endif()
    if(LINUX AND AETHER_BACKEND_RTL)
        install(FILES packaging/linux/70-rtl-sdr.rules
            DESTINATION lib/udev/rules.d
        )
    endif()
    install(FILES ${CMAKE_CURRENT_BINARY_DIR}/packaging/linux/AetherSDR.desktop
        DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/applications
    )
    install(FILES docs/assets/logo-circle-256.png
        DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/icons/hicolor/256x256/apps
        RENAME aethersdr.png
    )
    install(FILES packaging/linux/io.github.aethersdr.aethersdr.metainfo.xml
        DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/metainfo
    )
    # Install the man page uncompressed; distro packaging compresses man pages
    # per its own policy (Debian/Arch re-gzip, so shipping a .gz would clash).
    install(FILES packaging/linux/aethersdr.1
        DESTINATION ${CMAKE_INSTALL_MANDIR}/man1
    )
endif()

# Stage 3's headless boundary is structural: neither the engine library nor
# its daemon may acquire the desktop widget dependency. Walk the complete
# target graph so an interface/helper library cannot hide QtWidgets from a
# direct LINK_LIBRARIES property check.
function(aether_assert_no_qtwidgets root_target)
    set(_pending_targets "${root_target}")
    set(_visited_targets)
    while(_pending_targets)
        list(POP_FRONT _pending_targets _current_target)
        if(_current_target IN_LIST _visited_targets)
            continue()
        endif()
        list(APPEND _visited_targets "${_current_target}")

        # Imported packages are leaves for this project-ownership assertion.
        # Their generator-expression metadata can mention consumer targets and
        # is not a reliable forward dependency graph. Qt6::Widgets is still
        # caught when a project target links it directly; project-owned helper
        # and interface targets are traversed recursively.
        get_target_property(_target_is_imported "${_current_target}" IMPORTED)
        if(_target_is_imported)
            continue()
        endif()

        foreach(_link_property LINK_LIBRARIES INTERFACE_LINK_LIBRARIES)
            get_target_property(_target_links "${_current_target}" "${_link_property}")
            if(NOT _target_links OR "${_target_links}" MATCHES "-NOTFOUND$")
                continue()
            endif()
            foreach(_target_link IN LISTS _target_links)
                if("${_target_link}" MATCHES "(^|[^A-Za-z0-9_])Qt6::Widgets([^A-Za-z0-9_]|$)")
                    message(FATAL_ERROR
                        "${root_target} must not link Qt6::Widgets "
                        "(reached through ${_current_target})")
                endif()

                # Follow real target-valued entries only. Tokenizing arbitrary
                # generator expressions can manufacture reverse edges from
                # TARGET_PROPERTY metadata. LINK_ONLY is the one wrapper CMake
                # adds for a static library's private link dependencies.
                set(_candidate_target "${_target_link}")
                if("${_target_link}" MATCHES "^\\$<LINK_ONLY:([^>]+)>$")
                    set(_candidate_target "${CMAKE_MATCH_1}")
                endif()
                if(TARGET "${_candidate_target}"
                        AND NOT _candidate_target IN_LIST _visited_targets)
                    list(APPEND _pending_targets "${_candidate_target}")
                endif()
            endforeach()
        endforeach()
    endwhile()
endfunction()

aether_assert_no_qtwidgets(aethercore)
aether_assert_no_qtwidgets(aetherd)

# CPack Configuration
string(TOLOWER ${PROJECT_NAME} PROJECT_NAME_LOWER)

set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "FlexRadio transceiver client")
set(CPACK_PACKAGE_DESCRIPTION "AetherSDR brings FlexRadio operation to Linux without Wine or virtual machines.
Built from the ground up with Qt6 and C++20,
it speaks the SmartSDR protocol natively and aims to
replicate the full SmartSDR experience.")
set(CPACK_PACKAGE_CONTACT "Jeremy KK7GWY <info@aethersdr.com>")
set(CPACK_PACKAGE_VENDOR "AetherSDR Development Team")
set(CPACK_RESOURCE_FILE_LICENSE "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE")
set(CPACK_PACKAGE_HOMEPAGE_URL "https://www.aethersdr.com/")
# Deb
set(CPACK_DEBIAN_FILE_NAME DEB-DEFAULT)
set(CPACK_DEBIAN_PACKAGE_SECTION "hamradio")
set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
# RPM
set(CPACK_RPM_PACKAGE_NAME ${PROJECT_NAME_LOWER})
set(CPACK_RPM_PACKAGE_LICENSE "GPL-3.0-or-later")
set(CPACK_RPM_FILE_NAME RPM-DEFAULT)
set(CPACK_RPM_PACKAGE_AUTOREQ ON)

include(CPack)
