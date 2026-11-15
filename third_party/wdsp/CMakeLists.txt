cmake_minimum_required(VERSION 3.25)

if(NOT FFTW3_FOUND)
    message(FATAL_ERROR "WDSP 2.2.0 requires FFTW3")
endif()

find_package(Threads REQUIRED)

file(GLOB WDSP_UPSTREAM_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/upstream/*.c")
# Upstream's platform layer: wdsp_platform.h alone on Windows, plus this file on
# Linux and macOS, as upstream's own CMakeLists.txt builds it.
if(WIN32)
    list(FILTER WDSP_UPSTREAM_SOURCES EXCLUDE REGEX "/wdsp_platform_posix\\.c$")
endif()

add_library(aether_wdsp STATIC
    ${WDSP_UPSTREAM_SOURCES}
    port/wdsp_port.c
    port/aether_cfc.c
    port/aether_leveler.c
    port/aether_cessb.c
)
add_library(aether::wdsp ALIAS aether_wdsp)

set_target_properties(aether_wdsp PROPERTIES
    C_STANDARD 11
    C_STANDARD_REQUIRED ON
    C_EXTENSIONS ON
    POSITION_INDEPENDENT_CODE ON
    C_VISIBILITY_PRESET hidden
    AUTOMOC OFF
    AUTOUIC OFF
    AUTORCC OFF
)

target_include_directories(aether_wdsp
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/upstream"
        ${FFTW3_INCLUDE_DIRS}
)

target_link_directories(aether_wdsp PRIVATE ${FFTW3_LIBRARY_DIRS})
target_link_libraries(aether_wdsp PRIVATE ${FFTW3_LIBRARIES} Threads::Threads)

# Every WDSP allocation goes through the host's counted allocator; see
# port/include/wdsp_alloc_guard.h. The portability surface is the build's job,
# not a patch to the snapshot.
if(MSVC)
    target_compile_options(aether_wdsp PRIVATE
        "/FI${CMAKE_CURRENT_SOURCE_DIR}/port/include/wdsp_alloc_guard.h")
else()
    target_compile_options(aether_wdsp PRIVATE
        -include "${CMAKE_CURRENT_SOURCE_DIR}/port/include/wdsp_alloc_guard.h")
endif()

if(WIN32)
    target_compile_definitions(aether_wdsp PRIVATE FFTW_DLL)
    target_link_libraries(aether_wdsp PRIVATE avrt)
else()
    target_link_libraries(aether_wdsp PRIVATE m)
endif()

# Upstream's flags: precise floating point (wdsp_platform.h refuses fast math,
# whose NaN checks it relies on) and no strict aliasing.
if(MSVC)
    target_compile_options(aether_wdsp PRIVATE /fp:precise /w)
else()
    target_compile_options(aether_wdsp PRIVATE -fno-strict-aliasing -w)
endif()
