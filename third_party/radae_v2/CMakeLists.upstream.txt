cmake_minimum_required(VERSION 3.16)
project(rade_c C)

# The API version rade_version()/rade_version_minor() report, which librade's
# version and soname and the installed packages (pkg-config, CMake) carry too.
file(STRINGS src/rade_api.c RADE_VERSION_LINES REGEX "^#define VERSION(_MINOR)? ")
string(REGEX REPLACE ".*#define VERSION +([0-9]+).*" "\\1" RADE_VERSION_MAJOR "${RADE_VERSION_LINES}")
string(REGEX REPLACE ".*#define VERSION_MINOR +([0-9]+).*" "\\1" RADE_VERSION_MINOR "${RADE_VERSION_LINES}")
set(RADE_VERSION "${RADE_VERSION_MAJOR}.${RADE_VERSION_MINOR}")
message(STATUS "RADE API version ${RADE_VERSION}")

include(GNUInstallDirs)

set(CMAKE_C_STANDARD 11)

# Build opus with FARGAN/LPCNet support
include(cmake/BuildOpus.cmake)

# Tests that need nothing outside this repository (see src/CMakeLists.txt);
# the radae-based ctests below are added only when RADAE_DIR is set.
enable_testing()

add_subdirectory(src)

# Optional ctests, they need a radae checkout and build (see test/ctests.cmake)
set(RADAE_DIR "" CACHE PATH "radae checkout, enables the ctests")
set(RADAE_BUILD_DIR "" CACHE PATH "radae build directory (default RADAE_DIR/build)")
if(RADAE_DIR)
    enable_testing()
    include(test/ctests.cmake)
endif()
