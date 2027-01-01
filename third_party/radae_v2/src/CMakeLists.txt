include_directories(${CMAKE_CURRENT_SOURCE_DIR})

# Executables that link opus directly (not just via librade) also need ssp on
# Windows for opus's use of MinGW's _FORTIFY_SOURCE-wrapped string functions.
set(RADE_EXE_OPUS_LIBS opus m)
if(WIN32)
    list(APPEND RADE_EXE_OPUS_LIBS ssp)
endif(WIN32)

# LPCNet feature extraction tool
add_executable(lpcnet_demo lpcnet_demo.c)
target_link_libraries(lpcnet_demo opus m)
if(WIN32)
    target_link_libraries(lpcnet_demo ssp)
endif(WIN32)

# DSP source files
set(RADE_DSP_SOURCES
    rade_dsp.c
    rade_ofdm.c
    rade_bpf.c
    rade_acq.c
    rade_tx.c
    rade_rx.c
)

# RADE V2 ML inference sources (encoder, decoder, frame-sync)
set(RADE_V2_ML_SOURCES
    rade_enc_v2.c
    rade_dec_v2.c
    rade_sync.c
    rade_enc_v2_data.c
    rade_dec_v2_data.c
    rade_sync_data.c
)

# RADE V2 DSP sources (OFDM modulator, transmitter, receiver)
set(RADE_V2_DSP_SOURCES
    rade_v2_ofdm.c
    rade_tx_v2.c
    rade_rx_v2.c
)

# Installed for callers; everything else in src/ is private to the library.
set(RADE_PUBLIC_HEADERS rade_api.h rade_speech.h)

# RADE library. The objects are built once, for librade and for the static
# copy below that the in-tree tools reaching into rade's internals link.
add_library(rade_objects OBJECT
    rade_api.c
    rade_speech.c
    rade_enc.c
    rade_dec.c
    rade_enc_data.c
    rade_dec_data.c
    ${RADE_DSP_SOURCES}
    ${RADE_V2_ML_SOURCES}
    ${RADE_V2_DSP_SOURCES}
)
target_compile_definitions(rade_objects PRIVATE -DIS_BUILDING_RADE_API=1)
# Only what's marked RADE_EXPORT (the public headers) is visible outside
# librade, as on Windows, where only dllexport'd functions leave the DLL.
set_target_properties(rade_objects PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    C_VISIBILITY_PRESET hidden
)
add_dependencies(rade_objects opus)

add_library(rade SHARED $<TARGET_OBJECTS:rade_objects>)
target_link_libraries(rade PRIVATE opus m)
if(WIN32)
    target_link_libraries(rade PRIVATE ssp)
endif(WIN32)

# librade's private copy of Opus mustn't be visible to callers either, or
# it would stand in for (or be replaced by) a system libopus loaded into the
# same process, e.g. by libsndfile. Opus marks its own API for export, so
# limit what librade exports to rade's functions. Windows needs nothing
# here: Opus is built without DLL_EXPORT, so it marks nothing for export.
if(APPLE)
    target_link_options(rade PRIVATE "LINKER:-exported_symbol,_rade_*")
elseif(NOT WIN32)
    set(RADE_VERSION_SCRIPT ${CMAKE_CURRENT_SOURCE_DIR}/rade.map)
    target_link_options(rade PRIVATE "LINKER:--version-script=${RADE_VERSION_SCRIPT}")
    set_target_properties(rade PROPERTIES LINK_DEPENDS ${RADE_VERSION_SCRIPT})
endif()

# The library's version is the API version (VERSION/VERSION_MINOR in
# rade_api.c), and its soname changes with the major version, which is
# bumped on breaking changes: librade.so.2 -> librade.so.2.5.
set_target_properties(rade PROPERTIES
    VERSION ${RADE_VERSION}
    SOVERSION ${RADE_VERSION_MAJOR}
    PUBLIC_HEADER "${RADE_PUBLIC_HEADERS}"
)
target_include_directories(rade INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/rade>
)

# For in-tree tools and tests that use rade's internal functions, which
# librade doesn't export. Not installed.
add_library(rade_internal STATIC $<TARGET_OBJECTS:rade_objects>)
target_link_libraries(rade_internal PUBLIC opus m)

# Fails if librade exports anything its public headers don't declare.
if(NOT WIN32)
    add_test(NAME rade_exports
        COMMAND ${CMAKE_COMMAND}
            -DLIBRARY=$<TARGET_FILE:rade>
            -DNM=${CMAKE_NM}
            -DAPPLE=${APPLE}
            "-DHEADERS=${CMAKE_CURRENT_SOURCE_DIR}/rade_api.h;${CMAKE_CURRENT_SOURCE_DIR}/rade_speech.h"
            -P ${PROJECT_SOURCE_DIR}/cmake/CheckExports.cmake)
endif()

# Callers get only the public headers, so each must compile with nothing else
# on the include path: no Opus, and none of rade's internal headers. Build a
# few files against a copy of just those headers to keep it that way.
set(RADE_PUBLIC_HEADERS_CHECK_DIR ${CMAKE_CURRENT_BINARY_DIR}/public_headers_check/include)
foreach(header ${RADE_PUBLIC_HEADERS})
    configure_file(${header} ${RADE_PUBLIC_HEADERS_CHECK_DIR}/${header} COPYONLY)
endforeach()
set(RADE_PUBLIC_HEADERS_CHECK_SOURCES
    public_headers_check/rade_api_only.c
    public_headers_check/rade_speech_only.c
)
include(CheckLanguage)
check_language(CXX)
if(CMAKE_CXX_COMPILER)
    enable_language(CXX)
    list(APPEND RADE_PUBLIC_HEADERS_CHECK_SOURCES public_headers_check/both.cpp)
endif()
add_library(rade_public_headers_check OBJECT ${RADE_PUBLIC_HEADERS_CHECK_SOURCES})
# Replaces the include directories this directory would otherwise pass down.
set_target_properties(rade_public_headers_check PROPERTIES
    INCLUDE_DIRECTORIES "${RADE_PUBLIC_HEADERS_CHECK_DIR}"
    C_STANDARD 99
    C_EXTENSIONS OFF
    CXX_STANDARD 11
    CXX_EXTENSIONS OFF
)

# The vocoder wrappers (and their test, which calls Opus directly to compare)
# need Opus's SILK headers for OSCE; nothing else in rade does.
set_source_files_properties(rade_speech.c rade_speech_test.c PROPERTIES
    INCLUDE_DIRECTORIES "${SOURCE_DIR}/silk")

# Checks rade_speech.h against calling the vocoders in Opus directly.
add_executable(rade_speech_test rade_speech_test.c)
target_link_libraries(rade_speech_test rade ${RADE_EXE_OPUS_LIBS})
add_test(NAME rade_speech_test COMMAND rade_speech_test)

# Standalone transmitter
add_executable(rade_tx_iq rade_tx_iq.c)
target_link_libraries(rade_tx_iq rade ${RADE_EXE_OPUS_LIBS})

# Standalone receiver
add_executable(rade_rx_iq rade_rx_iq.c)
target_link_libraries(rade_rx_iq rade ${RADE_EXE_OPUS_LIBS})

# Deprecated names for rade_tx_iq/rade_rx_iq, to be removed in a future release
add_executable(radae_tx rade_tx_iq.c)
target_link_libraries(radae_tx rade ${RADE_EXE_OPUS_LIBS})
target_compile_definitions(radae_tx PRIVATE RADE_DEPRECATED_NAME="radae_tx")
add_executable(radae_rx rade_rx_iq.c)
target_link_libraries(radae_rx rade ${RADE_EXE_OPUS_LIBS})
target_compile_definitions(radae_rx PRIVATE RADE_DEPRECATED_NAME="radae_rx")

# Utility: convert real baseband to complex IQ
add_executable(real2iq real2iq.c)
target_link_libraries(real2iq m)

# WAV demodulator: WAV in → demod → WAV out
add_executable(rade_rx_wav rade_rx_wav.c)
target_link_libraries(rade_rx_wav rade ${RADE_EXE_OPUS_LIBS})

# WAV modulator: WAV in → features → RADE encode → OFDM mod → WAV out
add_executable(rade_tx_wav rade_tx_wav.c)
target_link_libraries(rade_tx_wav rade ${RADE_EXE_OPUS_LIBS})

# V2 text round-trip test: stream "hello world" via BPSK data symbol channel
add_executable(rade_v2_text_test rade_v2_text_test.c)
target_link_libraries(rade_v2_text_test rade ${RADE_EXE_OPUS_LIBS})

# The tools below use rade's internal functions, so they link the static
# copy of rade rather than librade. They don't currently link on Windows.
if(NOT WIN32)

# BPF test tool
add_executable(rade_bpf_test rade_bpf_test.c kiss_fft.c kiss_fftr.c)
target_link_libraries(rade_bpf_test rade_internal)

# BER test tool: QPSK symbol BER test for modem equalisation code
add_executable(rade_ber_test rade_ber_test.c)
target_link_libraries(rade_ber_test rade_internal)

# V1 text round-trip test: set callsign → EOO TX → OFDM demod → decode
add_executable(rade_v1_text_test rade_v1_text_test.c)
target_link_libraries(rade_v1_text_test rade_internal)

# V2 decoder test: reads latents from stdin, writes features to stdout
add_executable(rade_dec_v2_test rade_dec_v2_test.c)
target_link_libraries(rade_dec_v2_test rade_internal)

# V2 encoder test: reads features from stdin, writes latents to stdout
add_executable(rade_enc_v2_test rade_enc_v2_test.c)
target_link_libraries(rade_enc_v2_test rade_internal)

endif(NOT WIN32)

# ---- Installation ----
#
# librade and its two public headers, which need nothing else (no Opus), plus
# a pkg-config file and a CMake package so callers can find them, and the
# licences for rade and the Opus inside librade (in <docdir>):
#
#   pkg-config --cflags --libs rade
#   find_package(rade) ... target_link_libraries(app rade::rade)
#
# The headers go in <includedir>/rade; callers #include "rade_api.h" and
# "rade_speech.h" as before. With RADE_INSTALL_TOOLS, the command line tools
# the README's examples use are installed too (see below).

install(TARGETS rade
    EXPORT radeTargets
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    PUBLIC_HEADER DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/rade
)

# The command line tools, for a package that ships them: the WAV tools, and
# the IQ pipeline's (rade_tx_iq and rade_rx_iq, which carry vocoder features
# that lpcnet_demo makes from speech and turns back into it). lpcnet_demo is
# installed as rade_lpcnet_demo, as LPCNet installs a program of that name.
# The deprecated radae_tx/radae_rx names, real2iq and the test tools aren't.
option(RADE_INSTALL_TOOLS "Install the command line tools too" OFF)
if(RADE_INSTALL_TOOLS)
    add_executable(rade_lpcnet_demo lpcnet_demo.c)
    target_link_libraries(rade_lpcnet_demo ${RADE_EXE_OPUS_LIBS})

    set(RADE_INSTALLED_TOOLS rade_tx_wav rade_rx_wav rade_tx_iq rade_rx_iq)
    if(APPLE)
        # librade's install name is @rpath/librade.<major>.dylib.
        set_target_properties(${RADE_INSTALLED_TOOLS} PROPERTIES
            INSTALL_RPATH "@loader_path/../${CMAKE_INSTALL_LIBDIR}")
    endif()
    install(TARGETS ${RADE_INSTALLED_TOOLS} rade_lpcnet_demo
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

configure_file(rade.pc.in ${CMAKE_CURRENT_BINARY_DIR}/rade.pc @ONLY)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/rade.pc
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/pkgconfig)

# librade contains Opus, so a copy of it has to come with Opus's licence as
# well as rade's (see "Licence" in README.md).
install(FILES ${PROJECT_SOURCE_DIR}/LICENSE
    DESTINATION ${CMAKE_INSTALL_DOCDIR})
install(FILES ${RADE_OPUS_SOURCE_DIR}/COPYING
    DESTINATION ${CMAKE_INSTALL_DOCDIR}
    RENAME COPYING.opus)

include(CMakePackageConfigHelpers)
set(RADE_CMAKE_DIR ${CMAKE_INSTALL_LIBDIR}/cmake/rade)
install(EXPORT radeTargets
    NAMESPACE rade::
    DESTINATION ${RADE_CMAKE_DIR})
configure_package_config_file(radeConfig.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/radeConfig.cmake
    INSTALL_DESTINATION ${RADE_CMAKE_DIR})
# A new major version is an API break (see rade_version()).
write_basic_package_version_file(${CMAKE_CURRENT_BINARY_DIR}/radeConfigVersion.cmake
    VERSION ${RADE_VERSION}
    COMPATIBILITY SameMajorVersion)
install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/radeConfig.cmake
    ${CMAKE_CURRENT_BINARY_DIR}/radeConfigVersion.cmake
    DESTINATION ${RADE_CMAKE_DIR})
