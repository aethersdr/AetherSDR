# Run in the Opus source directory (ExternalProject's PATCH_COMMAND).
#
# The RADE V2 decoder's conv layers take up to 1792 inputs (896 channels *
# kernel size 2), more than the scratch buffer Opus sizes for its own
# models (MAX_CONV_INPUTS_ALL), so raise it. Replacing the whole #define
# works whatever Opus defines it as (1.6.1: IMAX(DRED_MAX_CONV_INPUTS, 1024);
# earlier snapshots: DRED_MAX_CONV_INPUTS).

set(file dnn/nnet.c)
file(READ ${file} text)
string(REGEX MATCHALL "#define MAX_CONV_INPUTS_ALL [^\n]*" found "${text}")
list(LENGTH found count)
if(NOT count EQUAL 1)
    message(FATAL_ERROR "${file}: expected one MAX_CONV_INPUTS_ALL #define, found ${count}")
endif()
string(REGEX REPLACE "#define MAX_CONV_INPUTS_ALL [^\n]*"
    "/* Raised for RADE V2's decoder, whose conv layers need up to 1792 inputs. */\n#define MAX_CONV_INPUTS_ALL 2048"
    text "${text}")
file(WRITE ${file} "${text}")
message(STATUS "Patched ${file}: MAX_CONV_INPUTS_ALL 2048")
