/* Hand-written platform configuration for the read-only libarchive subset.
 * Used through PLATFORM_CONFIG_H in place of upstream's generated config.h.
 * No cryptography, iconv, ACL, xattr or disk support is enabled. */
#ifndef AETHER_ARCHIVE_CONFIG_H
#define AETHER_ARCHIVE_CONFIG_H

#define HAVE_LIBZ 1
#define HAVE_ZLIB_H 1
#define HAVE_LIBLZMA 1
#define HAVE_LZMA_H 1

#define HAVE_CTYPE_H 1
#define HAVE_ERRNO_H 1
#define HAVE_FCNTL_H 1
#define HAVE_INTTYPES_H 1
#define HAVE_LIMITS_H 1
#define HAVE_LOCALE_H 1
#define HAVE_STDARG_H 1
#define HAVE_STDINT_H 1
#define HAVE_STDLIB_H 1
#define HAVE_STRING_H 1
#define HAVE_SYS_STAT_H 1
#define HAVE_SYS_TYPES_H 1
#define HAVE_TIME_H 1
#define HAVE_WCHAR_H 1
#define HAVE_WCTYPE_H 1

#define HAVE_DECL_INT32_MAX 1
#define HAVE_DECL_INT32_MIN 1
#define HAVE_DECL_INT64_MAX 1
#define HAVE_DECL_INT64_MIN 1
#define HAVE_DECL_INTMAX_MAX 1
#define HAVE_DECL_INTMAX_MIN 1
#define HAVE_DECL_SIZE_MAX 1
#define HAVE_DECL_UINT32_MAX 1
#define HAVE_DECL_UINT64_MAX 1
#define HAVE_DECL_UINTMAX_MAX 1
#define HAVE_INTMAX_T 1
#define HAVE_UINTMAX_T 1
#define HAVE_LONG_LONG_INT 1
#define HAVE_UNSIGNED_LONG_LONG 1
#define HAVE_UNSIGNED_LONG_LONG_INT 1

#define HAVE_EILSEQ 1
#define HAVE_MBRTOWC 1
#define HAVE_MEMMOVE 1
#define HAVE_MEMSET 1
#define HAVE_SETLOCALE 1
#define HAVE_STRCHR 1
#define HAVE_STRDUP 1
#define HAVE_STRERROR 1
#define HAVE_STRRCHR 1
#define HAVE_WCHAR_T 1
#define HAVE_WCRTOMB 1
#define HAVE_WCSCMP 1
#define HAVE_WCSCPY 1
#define HAVE_WCSLEN 1
#define HAVE_WCTOMB 1
#define HAVE_WMEMCMP 1
#define HAVE_WMEMCPY 1
#define ICONV_CONST

#if defined(_WIN32)
#define HAVE_IO_H 1
#define HAVE_WINDOWS_H 1
#define HAVE_DECL_SSIZE_MAX 0
#define HAVE_LOCALTIME_S 1
#define HAVE_GMTIME_S 1
#define HAVE__MKGMTIME 1
#define SIZEOF_WCHAR_T 2
#if defined(_MSC_VER)
/* POSIX names the MSVC headers do not define, as upstream's CMake sets them. */
#include <stdint.h>
#define pid_t int
#define mode_t unsigned short
#define ssize_t int64_t
#endif
#define uid_t short
#define gid_t short
#define id_t short
#else
#define HAVE_DECL_SSIZE_MAX 1
#define HAVE_GMTIME_R 1
#define HAVE_LOCALTIME_R 1
#define HAVE_TIMEGM 1
#define HAVE_UNISTD_H 1
#define HAVE_FCNTL 1
#define HAVE_SYS_TIME_H 1
#define SIZEOF_WCHAR_T 4
#if defined(__APPLE__)
#define HAVE_ARC4RANDOM_BUF 1
#endif
#if defined(__linux__)
#define _GNU_SOURCE 1
#endif
#endif

#endif
