# The radio backends must not know RADE exists.
#
# FlexBackend hosts client waveforms (IRadioBackend::requestWaveformSession) and
# owns the Flex transport that carries them, so wire code stays below the seam
# as docs/agents/backends.md requires. What it hosts arrives as a WaveformSpec;
# the codec, its constants and its name live above the seam in RadeV2Controller
# and RADEV2Engine. If a backend ever learns what RADE is, every backend added
# after it inherits the question "and does this one do RADE?", which is not a
# question about radios.
#
# One rule, a grep: no file under src/core/backends/ references RADE in code.
# The GUI side, no file above the seam including the Flex waveform classes, is
# the engine-boundary check's job (they are tagged vendor(flex)).
#
# Runs unconditionally, NOT gated on ENABLE_RADE_V2: a guard that only runs when
# the feature is on cannot catch the commit that turns it off and leaves the
# coupling behind.

if(NOT DEFINED SOURCE_DIR)
    message(FATAL_ERROR "SOURCE_DIR is required")
endif()

set(backend_dir "${SOURCE_DIR}/src/core/backends")
if(NOT IS_DIRECTORY "${backend_dir}")
    message(FATAL_ERROR "backend tree not found: ${backend_dir}")
endif()

file(GLOB_RECURSE backend_files "${backend_dir}/*.h" "${backend_dir}/*.cpp")
if(backend_files STREQUAL "")
    message(FATAL_ERROR "no backend sources scanned — the guard would pass vacuously")
endif()

set(violations "")
set(scanned 0)

foreach(file IN LISTS backend_files)
    file(READ "${file}" contents)
    file(RELATIVE_PATH rel "${SOURCE_DIR}" "${file}")
    math(EXPR scanned "${scanned} + 1")

    # Strip comments before matching anything.
    #
    # Prose is not coupling, and this guard is worthless if it cannot tell the
    # difference. The transport's own header legitimately draws the dependency
    # arrow "RADEV2Engine -> FlexWaveformTransport -> command sink" in a comment
    # — documenting the rule is the opposite of breaking it, and a check that
    # punishes the documentation trains people to delete the documentation.
    #
    # This also matters for the guard's OWN mutation test: without stripping, a
    # commented-out `// FlexWaveformProvider* m_rade;` trips it, so the guard
    # looks like it works while actually only proving it can find a string.
    # Mutations must be real code.
    #
    # Block comments first (CMake regex has no non-greedy, hence the classic
    # /*-consuming form), then line comments.
    string(REGEX REPLACE "/\\*[^*]*\\*+([^/*][^*]*\\*+)*/" " " code "${contents}")
    string(REGEX REPLACE "//[^\n]*" " " code "${code}")

    # Rule 1 — nothing in the backend tree references RADE in code.
    # Any spelling counts, in identifiers and in strings: a log category named
    # after the codec is coupling too, and naming only the engine class and the
    # rade_*() calls let three of those through. Ordinary words that contain
    # the stem (upgrade, degrade, trade) are taken out first.
    string(TOLOWER "${code}" lowered)
    string(REGEX REPLACE "[gt]rade" "" lowered "${lowered}")
    # PanadapterStream names RADE V1 as one of the clients that can hold a DAX
    # channel (DaxConsumer::Rade). That predates this rule and goes with V1;
    # until then exactly those mentions are allowed there, and nothing else.
    if(rel MATCHES "flex/PanadapterStream\\.(h|cpp)$")
        string(REGEX REPLACE "daxconsumer::rade|rade[ \t]*=[ \t]*2|\"rade\"" "" lowered "${lowered}")
    endif()
    if(lowered MATCHES "rade|radae|rad2")
        list(APPEND violations
             "${rel}: references RADE in code; the backend tree must not know the codec exists")
    endif()
endforeach()

if(NOT violations STREQUAL "")
    string(REPLACE ";" "\n  " pretty "${violations}")
    message(FATAL_ERROR
        "RADE V2 backend-boundary violations:\n  ${pretty}\n\n"
        "A backend hosts a waveform from a WaveformSpec; the codec stays above the seam.")
endif()

message(STATUS "RADE V2 backend boundary: ${scanned} file(s) scanned, clean")
