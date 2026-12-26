message(STATUS "Will build opus with FARGAN")

# A release tarball comes with configure and the model data. A git snapshot
# has neither: autogen.sh makes configure, and downloads the model data.
# Without maintainer mode, the build never tries to rerun automake, which a
# copied source directory's timestamps would otherwise set off.
set(CONFIGURE_COMMAND sh -c "test -f configure || ./autogen.sh" && ./configure --disable-maintainer-mode --with-pic --enable-osce --enable-dred --disable-shared --disable-doc --disable-extra-programs)

if (CMAKE_CROSSCOMPILING)
# Opus's configure needs to be told what it's building for, as a GNU triplet
# (--host), or it tries to run what it compiles and stops. A toolchain file
# may give one as CMAKE_C_COMPILER_TARGET (cmake/toolchain-mingw64.cmake
# does), but most cross builds (Debian's and Yocto's, for instance) only name
# a cross compiler such as aarch64-linux-gnu-gcc: ask that compiler, with the
# flags it was given (clang's --target=, say).
set(OPUS_HOST "${CMAKE_C_COMPILER_TARGET}")
if (NOT OPUS_HOST)
    separate_arguments(OPUS_DUMPMACHINE_FLAGS UNIX_COMMAND "${CMAKE_C_FLAGS}")
    execute_process(
        COMMAND ${CMAKE_C_COMPILER} ${OPUS_DUMPMACHINE_FLAGS} -dumpmachine
        OUTPUT_VARIABLE OPUS_HOST
        RESULT_VARIABLE OPUS_DUMPMACHINE_RESULT
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET)
    if (NOT OPUS_DUMPMACHINE_RESULT EQUAL 0 OR NOT OPUS_HOST)
        message(FATAL_ERROR
            "Cross-compiling, but ${CMAKE_C_COMPILER} -dumpmachine didn't say "
            "what for. Set CMAKE_C_COMPILER_TARGET to the target's GNU "
            "triplet (e.g. -DCMAKE_C_COMPILER_TARGET=aarch64-linux-gnu).")
    endif ()
endif ()
message(STATUS "Opus: --host=${OPUS_HOST}")
set(CONFIGURE_COMMAND ${CONFIGURE_COMMAND} --host=${OPUS_HOST} --target=${OPUS_HOST})
endif (CMAKE_CROSSCOMPILING)

# Build Opus with the compiler, flags and target CMake was given, as rade's
# own sources are: otherwise configure picks its own compiler and flags
# (e.g. cc, -g -O2, the build machine's macOS version), and packagers'
# settings (hardening flags, a chosen compiler, an older minimum macOS)
# would reach rade but not the Opus linked into it.
set(OPUS_CC "${CMAKE_C_COMPILER}")
if (CMAKE_C_COMPILER_LAUNCHER)
    list(JOIN CMAKE_C_COMPILER_LAUNCHER " " OPUS_CC_LAUNCHER)
    set(OPUS_CC "${OPUS_CC_LAUNCHER} ${CMAKE_C_COMPILER}")
endif ()

set(OPUS_CFLAGS "${CMAKE_C_FLAGS}")
if (CMAKE_BUILD_TYPE)
    string(TOUPPER "${CMAKE_BUILD_TYPE}" OPUS_BUILD_TYPE)
    string(APPEND OPUS_CFLAGS " ${CMAKE_C_FLAGS_${OPUS_BUILD_TYPE}}")
else ()
    # No build type means CMake adds no optimisation; Opus runs in real time,
    # so give it what its configure would have.
    string(APPEND OPUS_CFLAGS " -g -O2")
endif ()
# What CMake adds itself rather than through CMAKE_C_FLAGS.
if (CMAKE_C_COMPILER_TARGET AND CMAKE_C_COMPILE_OPTIONS_TARGET)
    string(APPEND OPUS_CFLAGS " ${CMAKE_C_COMPILE_OPTIONS_TARGET}${CMAKE_C_COMPILER_TARGET}")
endif ()
if (CMAKE_SYSROOT AND CMAKE_C_COMPILE_OPTIONS_SYSROOT)
    string(APPEND OPUS_CFLAGS " ${CMAKE_C_COMPILE_OPTIONS_SYSROOT}${CMAKE_SYSROOT}")
endif ()
if (APPLE)
    if (CMAKE_OSX_SYSROOT AND IS_ABSOLUTE "${CMAKE_OSX_SYSROOT}")
        string(APPEND OPUS_CFLAGS " -isysroot ${CMAKE_OSX_SYSROOT}")
    endif ()
    if (CMAKE_OSX_DEPLOYMENT_TARGET)
        string(APPEND OPUS_CFLAGS " -mmacosx-version-min=${CMAKE_OSX_DEPLOYMENT_TARGET}")
    endif ()
endif ()
string(REGEX REPLACE " +" " " OPUS_CFLAGS "${OPUS_CFLAGS}")
string(STRIP "${OPUS_CFLAGS}" OPUS_CFLAGS)
string(STRIP "${CMAKE_EXE_LINKER_FLAGS}" OPUS_LDFLAGS)

# A universal build runs configure once per architecture (below); otherwise
# it's run once, for the one architecture CMake is building.
list(LENGTH CMAKE_OSX_ARCHITECTURES OPUS_OSX_ARCH_COUNT)
if (APPLE AND OPUS_OSX_ARCH_COUNT GREATER 1 AND NOT BUILD_OSX_UNIVERSAL)
    message(FATAL_ERROR
        "Opus's configure can't build for several architectures at once "
        "(CMAKE_OSX_ARCHITECTURES is \"${CMAKE_OSX_ARCHITECTURES}\"): set "
        "BUILD_OSX_UNIVERSAL=1 to build arm64 and x86_64 separately and "
        "combine them.")
endif ()
set(OPUS_CFLAGS_THIS_ARCH "${OPUS_CFLAGS}")
if (APPLE AND OPUS_OSX_ARCH_COUNT EQUAL 1)
    string(PREPEND OPUS_CFLAGS_THIS_ARCH "-arch ${CMAKE_OSX_ARCHITECTURES} ")
endif ()
message(STATUS "Opus: CC=${OPUS_CC}")
message(STATUS "Opus: CFLAGS=${OPUS_CFLAGS}")

# Opus is built from its release tarball, which has everything the build
# needs, so building rade needs no network once the tarball's here. To build
# offline (e.g. for a distribution package), point OPUS_URL at a local copy
# of the tarball, or at a directory it's been unpacked into:
#
#   -DOPUS_URL=/path/to/opus-1.6.1.tar.gz   (or /path/to/opus-1.6.1/)
#
# The default download is checked against the release's SHA-256; for any
# other OPUS_URL, pass OPUS_URL_HASH (e.g. SHA256=...) to check it.
set(RADE_OPUS_VERSION 1.6.1)
set(RADE_OPUS_SHA256 6ffcb593207be92584df15b32466ed64bbec99109f007c82205f0194572411a1)
if (NOT DEFINED OPUS_URL)
set(OPUS_URL https://downloads.xiph.org/releases/opus/opus-${RADE_OPUS_VERSION}.tar.gz)
set(OPUS_URL_HASH SHA256=${RADE_OPUS_SHA256})
endif (NOT DEFINED OPUS_URL)
message(STATUS "Using Opus from ${OPUS_URL}")
if (DEFINED OPUS_URL_HASH)
set(OPUS_URL_HASH_ARGS URL_HASH ${OPUS_URL_HASH})
endif ()

# Download a remote OPUS_URL now, while configuring, rather than during the
# build: a build without network access (or a bad download) then stops here
# with instructions, instead of partway through the build with a bare
# download error. A copy that's already been downloaded (and checks out) is
# reused.
set(OPUS_SOURCE ${OPUS_URL})
if (OPUS_URL MATCHES "^[A-Za-z][A-Za-z0-9+.-]*://")
    get_filename_component(OPUS_DOWNLOAD_NAME "${OPUS_URL}" NAME)
    set(OPUS_DOWNLOAD_FILE ${CMAKE_BINARY_DIR}/opus-download/${OPUS_DOWNLOAD_NAME})
    set(OPUS_OFFLINE_HELP
        "To build without downloading it, get ${OPUS_URL} "
        "some other way and point OPUS_URL at it, or at the directory it's "
        "been unpacked into, e.g.\n"
        "  cmake -DOPUS_URL=/path/to/opus-${RADE_OPUS_VERSION}.tar.gz "
        "-DOPUS_URL_HASH=SHA256=${RADE_OPUS_SHA256} ...\n"
        "  cmake -DOPUS_URL=/path/to/opus-${RADE_OPUS_VERSION} ...\n"
        "librade is built with Opus ${RADE_OPUS_VERSION}. See \"Opus\" in "
        "README.md.")

    if (DEFINED OPUS_URL_HASH)
        string(REGEX MATCH "^([A-Za-z0-9_]+)=([0-9A-Fa-f]+)$" OPUS_HASH_OK "${OPUS_URL_HASH}")
        if (NOT OPUS_HASH_OK)
            message(FATAL_ERROR "OPUS_URL_HASH must look like SHA256=<hex>, not \"${OPUS_URL_HASH}\".")
        endif ()
        set(OPUS_HASH_ALGO ${CMAKE_MATCH_1})
        string(TOLOWER "${CMAKE_MATCH_2}" OPUS_HASH_EXPECTED)
    endif ()

    # An earlier download is reused only when there's a hash to check it by.
    set(OPUS_HAVE_DOWNLOAD FALSE)
    if (EXISTS ${OPUS_DOWNLOAD_FILE} AND DEFINED OPUS_HASH_EXPECTED)
        file(${OPUS_HASH_ALGO} ${OPUS_DOWNLOAD_FILE} OPUS_HASH_ACTUAL)
        if (OPUS_HASH_ACTUAL STREQUAL OPUS_HASH_EXPECTED)
            set(OPUS_HAVE_DOWNLOAD TRUE)
        endif ()
    endif ()

    if (NOT OPUS_HAVE_DOWNLOAD)
        message(STATUS "Downloading ${OPUS_URL}")
        file(DOWNLOAD ${OPUS_URL} ${OPUS_DOWNLOAD_FILE}.part
            STATUS OPUS_DOWNLOAD_STATUS TLS_VERIFY ON)
        list(GET OPUS_DOWNLOAD_STATUS 0 OPUS_DOWNLOAD_CODE)
        list(GET OPUS_DOWNLOAD_STATUS 1 OPUS_DOWNLOAD_ERROR)
        if (NOT OPUS_DOWNLOAD_CODE EQUAL 0)
            file(REMOVE ${OPUS_DOWNLOAD_FILE}.part)
            string(JOIN "" OPUS_OFFLINE_HELP ${OPUS_OFFLINE_HELP})
            message(FATAL_ERROR
                "Couldn't download Opus, which librade is built with: "
                "${OPUS_DOWNLOAD_ERROR}.\n${OPUS_OFFLINE_HELP}")
        endif ()
        if (DEFINED OPUS_HASH_EXPECTED)
            file(${OPUS_HASH_ALGO} ${OPUS_DOWNLOAD_FILE}.part OPUS_HASH_ACTUAL)
            if (NOT OPUS_HASH_ACTUAL STREQUAL OPUS_HASH_EXPECTED)
                file(REMOVE ${OPUS_DOWNLOAD_FILE}.part)
                string(JOIN "" OPUS_OFFLINE_HELP ${OPUS_OFFLINE_HELP})
                message(FATAL_ERROR
                    "The Opus download from ${OPUS_URL} has ${OPUS_HASH_ALGO} "
                    "${OPUS_HASH_ACTUAL}, not ${OPUS_HASH_EXPECTED}; it may be "
                    "corrupt or incomplete. Configure again to retry.\n"
                    "${OPUS_OFFLINE_HELP}")
            endif ()
        endif ()
        file(RENAME ${OPUS_DOWNLOAD_FILE}.part ${OPUS_DOWNLOAD_FILE})
    endif ()
    set(OPUS_SOURCE ${OPUS_DOWNLOAD_FILE})
endif ()

# Raises MAX_CONV_INPUTS_ALL in dnn/nnet.c for the RADE V2 decoder.
set(OPUS_PATCH_COMMAND ${CMAKE_COMMAND} -P ${CMAKE_CURRENT_LIST_DIR}/PatchOpus.cmake)

include(ExternalProject)
if(APPLE AND BUILD_OSX_UNIVERSAL)
# Opus ./configure doesn't behave properly when built as a universal binary;
# build it twice and use lipo to create a universal libopus.a instead.
ExternalProject_Add(build_opus_x86
    DOWNLOAD_EXTRACT_TIMESTAMP YES
    BUILD_IN_SOURCE 1
    PATCH_COMMAND ${OPUS_PATCH_COMMAND}
    CONFIGURE_COMMAND ${CONFIGURE_COMMAND} --host=x86_64-apple-darwin --target=x86_64-apple-darwin "CC=${OPUS_CC}" "CFLAGS=-arch x86_64 ${OPUS_CFLAGS}" "LDFLAGS=-arch x86_64 ${OPUS_LDFLAGS}"
    BUILD_COMMAND $(MAKE)
    INSTALL_COMMAND ""
    URL ${OPUS_SOURCE}
    ${OPUS_URL_HASH_ARGS}
)
ExternalProject_Add(build_opus_arm
    DOWNLOAD_EXTRACT_TIMESTAMP YES
    BUILD_IN_SOURCE 1
    PATCH_COMMAND ${OPUS_PATCH_COMMAND}
    CONFIGURE_COMMAND ${CONFIGURE_COMMAND} --host=aarch64-apple-darwin --target=aarch64-apple-darwin "CC=${OPUS_CC}" "CFLAGS=-arch arm64 ${OPUS_CFLAGS}" "LDFLAGS=-arch arm64 ${OPUS_LDFLAGS}"
    BUILD_COMMAND $(MAKE)
    INSTALL_COMMAND ""
    URL ${OPUS_SOURCE}
    ${OPUS_URL_HASH_ARGS}
)

ExternalProject_Get_Property(build_opus_arm BINARY_DIR)
ExternalProject_Get_Property(build_opus_arm SOURCE_DIR)
set(OPUS_ARM_BINARY_DIR ${BINARY_DIR})
ExternalProject_Get_Property(build_opus_x86 BINARY_DIR)
set(OPUS_X86_BINARY_DIR ${BINARY_DIR})

add_custom_command(
    OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/libopus${CMAKE_STATIC_LIBRARY_SUFFIX}
    COMMAND lipo ${OPUS_ARM_BINARY_DIR}/.libs/libopus${CMAKE_STATIC_LIBRARY_SUFFIX} ${OPUS_X86_BINARY_DIR}/.libs/libopus${CMAKE_STATIC_LIBRARY_SUFFIX} -output ${CMAKE_CURRENT_BINARY_DIR}/libopus${CMAKE_STATIC_LIBRARY_SUFFIX} -create
    DEPENDS build_opus_arm build_opus_x86)

add_custom_target(
    libopus.a
    DEPENDS ${CMAKE_CURRENT_BINARY_DIR}/libopus${CMAKE_STATIC_LIBRARY_SUFFIX})

include_directories(${SOURCE_DIR}/dnn ${SOURCE_DIR}/celt ${SOURCE_DIR}/include ${SOURCE_DIR})

# rade is compiled once for both architectures, but each Opus build has its
# own config.h (which SIMD it may use: NEON on arm64, SSE/AVX on x86_64).
# Opus's headers act on it, so each slice must see its own: this config.h,
# found ahead of the arm64 tree's, picks the right one.
set(OPUS_UNIVERSAL_CONFIG_DIR ${CMAKE_CURRENT_BINARY_DIR}/opus_universal_config)
file(WRITE ${OPUS_UNIVERSAL_CONFIG_DIR}/config.h
"/* Generated by cmake/BuildOpus.cmake: Opus's config.h for the architecture
   being compiled, in a universal (arm64 + x86_64) build. */
#if defined(__aarch64__) || defined(__arm64__)
#include \"${OPUS_ARM_BINARY_DIR}/config.h\"
#elif defined(__x86_64__)
#include \"${OPUS_X86_BINARY_DIR}/config.h\"
#else
#error \"Opus was built for arm64 and x86_64 only\"
#endif
")
include_directories(BEFORE ${OPUS_UNIVERSAL_CONFIG_DIR})

add_library(opus STATIC IMPORTED)
add_dependencies(opus libopus.a)
set_target_properties(opus PROPERTIES
    IMPORTED_LOCATION "${CMAKE_CURRENT_BINARY_DIR}/libopus${CMAKE_STATIC_LIBRARY_SUFFIX}"
)

else(APPLE AND BUILD_OSX_UNIVERSAL)

# Disable Opus CPU feature detection when crosscompiling for ARM due to
# compiler issues building Windows for ARM version.
if (CMAKE_CROSSCOMPILING AND CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64")
set(CONFIGURE_COMMAND ${CONFIGURE_COMMAND} --disable-rtcd)
endif (CMAKE_CROSSCOMPILING AND CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64")

ExternalProject_Add(build_opus
    DOWNLOAD_EXTRACT_TIMESTAMP YES
    BUILD_IN_SOURCE 1
    PATCH_COMMAND ${OPUS_PATCH_COMMAND}
    CONFIGURE_COMMAND ${CONFIGURE_COMMAND} "CC=${OPUS_CC}" "CFLAGS=${OPUS_CFLAGS_THIS_ARCH}" "LDFLAGS=${OPUS_LDFLAGS}"
    BUILD_COMMAND $(MAKE)
    INSTALL_COMMAND ""
    URL ${OPUS_SOURCE}
    ${OPUS_URL_HASH_ARGS}
)

ExternalProject_Get_Property(build_opus BINARY_DIR)
ExternalProject_Get_Property(build_opus SOURCE_DIR)
add_library(opus STATIC IMPORTED)
add_dependencies(opus build_opus)

set_target_properties(opus PROPERTIES
    IMPORTED_LOCATION "${BINARY_DIR}/.libs/libopus${CMAKE_STATIC_LIBRARY_SUFFIX}"
    IMPORTED_IMPLIB   "${BINARY_DIR}/.libs/libopus${CMAKE_STATIC_LIBRARY_SUFFIX}"
)

include_directories(${SOURCE_DIR}/dnn ${SOURCE_DIR}/celt ${SOURCE_DIR}/include ${SOURCE_DIR})
endif(APPLE AND BUILD_OSX_UNIVERSAL)

# Where Opus's sources (and its licence, COPYING) end up, for install rules.
set(RADE_OPUS_SOURCE_DIR ${SOURCE_DIR})
