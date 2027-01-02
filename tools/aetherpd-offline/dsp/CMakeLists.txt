# Dedicated candidate correction channel. The normal TXA and HL2 channel
# arrays must never alias the standalone calcc/iqc or their callbacks.
add_library(aether_pd_dsp STATIC
    pd_core.c pd_align.c pd_eq.c pd_acquire.c pd_calibration.c
    vendor/calcc.c vendor/iqc.c)
set_target_properties(aether_pd_dsp PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON
    POSITION_INDEPENDENT_CODE ON AUTOMOC OFF AUTOUIC OFF AUTORCC OFF)
target_include_directories(aether_pd_dsp PRIVATE . ${PROJECT_SOURCE_DIR}/third_party/wdsp/upstream
    ${PROJECT_SOURCE_DIR}/third_party/wdsp/port/include ${FFTW3_INCLUDE_DIRS})
target_compile_options(aether_pd_dsp PRIVATE
    "SHELL:-include ${PROJECT_SOURCE_DIR}/third_party/wdsp/port/include/wdsp_alloc_guard.h"
    "SHELL:-include ${CMAKE_CURRENT_SOURCE_DIR}/pd_wdsp_locks.h")
target_compile_definitions(aether_pd_dsp PRIVATE _POSIX_C_SOURCE=200809L _DEFAULT_SOURCE)
foreach(symbol IN ITEMS txa ch
    GetPSDisp GetPSHWPeak GetPSInfo GetPSMaxTX PSRestoreCorr PSSaveCorr
    SetPSAutomode SetPSControl SetPSFeedbackRate SetPSHWPeak SetPSLoopDelay
    SetPSMancal SetPSMox SetPSMoxDelay SetPSReset SetPSRunCal SetPSTXDelay SetPSTurnon
    create_calcc destroy_calcc doPSCorrChange flush_calcc print_EQ_Samples
    print_FitResult_and_Data print_OriginalAndFitSamples pscc GetTXAiqcValues
    SetTXAiqcEnd SetTXAiqcStart SetTXAiqcSwap calc_iqc create_iqc destroy_iqc
    flush_iqc setBuffers_iqc setSamplerate_iqc setSize_iqc xiqc)
    target_compile_definitions(aether_pd_dsp PRIVATE "${symbol}=aether_pd_${symbol}")
endforeach()
target_link_libraries(aether_pd_dsp PRIVATE aether::wdsp)
