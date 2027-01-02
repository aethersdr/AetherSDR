# liblzma 5.8.5 (0BSD), decoder only. See README.md.
# No encoder, no threads, and no BCJ or delta filters: .tar.xz theme downloads
# use plain LZMA2, and a file that needs more is refused.
add_library(aether_lzma STATIC
    common/alone_decoder.c common/auto_decoder.c common/block_decoder.c
    common/block_header_decoder.c common/block_util.c common/common.c
    common/filter_common.c common/filter_decoder.c common/filter_flags_decoder.c
    common/index_hash.c common/stream_decoder.c common/stream_flags_common.c
    common/stream_flags_decoder.c common/vli_decoder.c common/vli_size.c
    check/check.c check/crc32_fast.c check/crc64_fast.c check/sha256.c
    lz/lz_decoder.c lzma/lzma_decoder.c lzma/lzma2_decoder.c)
# BEFORE: the root adds include folders to every target, and opus has a common.h.
target_include_directories(aether_lzma BEFORE
    PUBLIC api
    PRIVATE common check lz lzma rangecoder simple delta sysdeps)
include(TestBigEndian)
test_big_endian(AETHER_LZMA_BIG_ENDIAN)
target_compile_definitions(aether_lzma
    PUBLIC LZMA_API_STATIC
    PRIVATE HAVE_STDINT_H=1 HAVE_INTTYPES_H=1 HAVE_STDBOOL_H=1 HAVE__BOOL=1
            HAVE_STRING_H=1 HAVE_LIMITS_H=1
            HAVE_DECODERS=1 HAVE_DECODER_LZMA1=1 HAVE_DECODER_LZMA2=1
            HAVE_CHECK_CRC32=1 HAVE_CHECK_CRC64=1 HAVE_CHECK_SHA256=1
            TUKLIB_SYMBOL_PREFIX=lzma_ SIZEOF_SIZE_T=${CMAKE_SIZEOF_VOID_P}
            ASSUME_RAM=128
            $<$<BOOL:${AETHER_LZMA_BIG_ENDIAN}>:WORDS_BIGENDIAN=1>)
set_target_properties(aether_lzma PROPERTIES
    C_STANDARD 11 POSITION_INDEPENDENT_CODE ON C_VISIBILITY_PRESET hidden
    AUTOMOC OFF AUTOUIC OFF AUTORCC OFF)
target_compile_options(aether_lzma PRIVATE $<IF:$<BOOL:${MSVC}>,/w,-w>)
