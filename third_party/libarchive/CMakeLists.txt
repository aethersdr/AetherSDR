# libarchive 3.8.12 (BSD-2-Clause), reading only: tar and zip, with gzip and xz.
# Nothing else is compiled: no writer, no other format or filter, and no code
# that touches the file system. See README.md.
set(_aether_archive_sources
    archive_acl archive_check_magic archive_cryptor archive_digest archive_entry
    archive_entry_sparse archive_entry_stat archive_entry_strmode
    archive_entry_xattr archive_hmac archive_options archive_pack_dev
    archive_ppmd8 archive_random archive_crc32 archive_rb archive_read
    archive_read_add_passphrase archive_read_open_memory
    archive_read_set_options archive_read_support_filter_gzip
    archive_read_support_filter_xz archive_read_support_format_tar
    archive_read_support_format_zip archive_string archive_string_sprintf
    archive_time archive_util archive_version_details archive_virtual)
if(WIN32)
    list(APPEND _aether_archive_sources archive_windows)
endif()
list(TRANSFORM _aether_archive_sources PREPEND libarchive/)
list(TRANSFORM _aether_archive_sources APPEND .c)
add_library(aether_archive STATIC ${_aether_archive_sources})
# BEFORE: the root adds include folders to every target, and opus has a common.h.
target_include_directories(aether_archive BEFORE PUBLIC libarchive PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_definitions(aether_archive
    PUBLIC LIBARCHIVE_STATIC
    PRIVATE PLATFORM_CONFIG_H="aether_archive_config.h" __LIBARCHIVE_BUILD=1)
target_link_libraries(aether_archive PRIVATE aether_lzma)
if(USE_SYSTEM_ZLIB)
    target_link_libraries(aether_archive PRIVATE PkgConfig::zlib)
else()
    target_link_libraries(aether_archive PRIVATE zlibstatic)
endif()
if(WIN32)
    target_link_libraries(aether_archive PRIVATE bcrypt)
endif()
set_target_properties(aether_archive PROPERTIES
    C_STANDARD 11 POSITION_INDEPENDENT_CODE ON C_VISIBILITY_PRESET hidden
    AUTOMOC OFF AUTOUIC OFF AUTORCC OFF)
target_compile_options(aether_archive PRIVATE $<IF:$<BOOL:${MSVC}>,/w,-w>)
