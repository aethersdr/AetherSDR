# No local package selection in ordinary builds. Development pins are compiled
# into the application; adjacent runtime manifests and environment are ignored.
set(AETHERPD_DEVELOPMENT_SELECTION "" CACHE FILEPATH
    "Reviewed AetherPD local development selection JSON (never for shipping builds)")
set(_pd_selection_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/aetherpd")
set(_pd_selection_header "${_pd_selection_dir}/AetherPDDevelopmentSelection.h")
file(MAKE_DIRECTORY "${_pd_selection_dir}")
if(AETHERPD_DEVELOPMENT_SELECTION)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    get_filename_component(_pd_selection "${AETHERPD_DEVELOPMENT_SELECTION}" ABSOLUTE)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        "${_pd_selection}" "${CMAKE_SOURCE_DIR}/tools/pd-waveform/development_selection.py")
    execute_process(COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_SOURCE_DIR}/tools/pd-waveform/development_selection.py"
        "${_pd_selection}" "${_pd_selection_header}"
        RESULT_VARIABLE _pd_selection_result)
    if(NOT _pd_selection_result EQUAL 0)
        message(FATAL_ERROR "Invalid AetherPD development selection")
    endif()
    message(WARNING "AetherPD local development package enabled: this build must not ship")
else()
    configure_file("${CMAKE_SOURCE_DIR}/cmake/AetherPDDevelopmentSelection.h.in"
        "${_pd_selection_header}" COPYONLY)
endif()
target_include_directories(aethercore PRIVATE "${_pd_selection_dir}")

set(AETHERPD_FIRST_DEVELOPMENT_SELECTION "" CACHE FILEPATH
    "Reviewed AetherPD first-install development selection JSON (never for shipping builds)")
set(_pd_first_header "${_pd_selection_dir}/AetherPDFirstDevelopmentSelection.h")
if(AETHERPD_FIRST_DEVELOPMENT_SELECTION)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    get_filename_component(_pd_first_selection "${AETHERPD_FIRST_DEVELOPMENT_SELECTION}" ABSOLUTE)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        "${_pd_first_selection}" "${CMAKE_SOURCE_DIR}/tools/pd-waveform/development_selection.py")
    execute_process(COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_SOURCE_DIR}/tools/pd-waveform/development_selection.py"
        "${_pd_first_selection}" "${_pd_first_header}" --first
        RESULT_VARIABLE _pd_first_result)
    if(NOT _pd_first_result EQUAL 0)
        message(FATAL_ERROR "Invalid AetherPD first-install development selection")
    endif()
    message(WARNING "AetherPD first-install development package enabled: this build must not ship")
else()
    configure_file("${CMAKE_SOURCE_DIR}/cmake/AetherPDFirstDevelopmentSelection.h.in"
        "${_pd_first_header}" COPYONLY)
endif()

set(AETHERPD_REMOVAL_DEVELOPMENT_SELECTION "" CACHE FILEPATH
    "Reviewed AetherPD removal development selection JSON (never for shipping builds)")
set(_pd_removal_header "${_pd_selection_dir}/AetherPDRemovalDevelopmentSelection.h")
if(AETHERPD_REMOVAL_DEVELOPMENT_SELECTION)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    get_filename_component(_pd_removal_selection "${AETHERPD_REMOVAL_DEVELOPMENT_SELECTION}" ABSOLUTE)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        "${_pd_removal_selection}" "${CMAKE_SOURCE_DIR}/tools/pd-waveform/development_selection.py")
    execute_process(COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_SOURCE_DIR}/tools/pd-waveform/development_selection.py"
        "${_pd_removal_selection}" "${_pd_removal_header}" --removal
        RESULT_VARIABLE _pd_removal_result)
    if(NOT _pd_removal_result EQUAL 0)
        message(FATAL_ERROR "Invalid AetherPD removal development selection")
    endif()
    message(WARNING "AetherPD removal development package enabled: this build must not ship")
else()
    configure_file("${CMAKE_SOURCE_DIR}/cmake/AetherPDRemovalDevelopmentSelection.h.in"
        "${_pd_removal_header}" COPYONLY)
endif()
