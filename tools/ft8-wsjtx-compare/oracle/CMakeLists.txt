# WSJT-X's own decode highlighting as a command-line program, for highlight.py. See ../README.md.
#   cmake -S tools/ft8-wsjtx-compare/oracle -B <build> -DWSJTX_SOURCE=<WSJT-X 3.0.2 tree> -DWSJTX_BUILD=<its build>
cmake_minimum_required(VERSION 3.25)
project(wsjtx_highlight_oracle CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_AUTOMOC ON)
if(NOT EXISTS "${WSJTX_SOURCE}/widgets/displaytext.cpp" OR NOT EXISTS "${WSJTX_BUILD}/libwsjt_fort.a")
  message(FATAL_ERROR "Set WSJTX_SOURCE to a WSJT-X 3.0.2 source tree and WSJTX_BUILD to a build of it")
endif()
find_package(Qt6 REQUIRED COMPONENTS Core Gui Network Sql Widgets)
find_package(Boost REQUIRED)
find_library(GFORTRAN gfortran PATHS /opt/homebrew/lib/gcc/current /usr/local/lib/gcc/current REQUIRED)
find_library(FFTW3F fftw3f REQUIRED)

set(W ${WSJTX_SOURCE})
set(SOURCES
  ${W}/widgets/displaytext.cpp ${W}/Decoder/decodedtext.cpp ${W}/models/DecodeHighlightingModel.cpp
  ${W}/logbook/logbook.cpp ${W}/logbook/WorkedBefore.cpp ${W}/logbook/AD1CCty.cpp ${W}/logbook/Multiplier.cpp
  ${W}/models/CabrilloLog.cpp ${W}/models/FoxLog.cpp ${W}/models/Bands.cpp ${W}/Network/LotWUsers.cpp ${W}/Radio.cpp)
set(SHIMS ${CMAKE_CURRENT_SOURCE_DIR}/shims)
set_source_files_properties(${SOURCES} PROPERTIES COMPILE_OPTIONS "-include;${SHIMS}/prelude.h")
set_source_files_properties(${W}/models/Bands.cpp PROPERTIES
  COMPILE_OPTIONS "-include;${SHIMS}/prelude.h;-include;${SHIMS}/alignment.h")
# Qt 6 declares this metatype itself.
file(READ ${W}/qt_helpers.hpp helpers)
string(REPLACE "Q_DECLARE_METATYPE (QHostAddress);" "" helpers "${helpers}")
file(WRITE ${CMAKE_BINARY_DIR}/shims/qt_helpers.hpp "${helpers}")

qt_wrap_cpp(MOC ${W}/Network/FileDownload.hpp)
add_executable(wsjtx_highlight_oracle main.cpp stubs.cpp ${MOC} ${SOURCES})
# The shims win over WSJT-X's headers of the same names.
target_include_directories(wsjtx_highlight_oracle PRIVATE
  ${SHIMS} ${CMAKE_BINARY_DIR}/shims ${W} ${W}/logbook ${W}/models ${W}/Network ${Boost_INCLUDE_DIRS})
target_link_libraries(wsjtx_highlight_oracle PRIVATE
  Qt6::Core Qt6::Gui Qt6::Network Qt6::Sql Qt6::Widgets ${WSJTX_BUILD}/libwsjt_fort.a ${GFORTRAN} ${FFTW3F})
