/*
 * Force-included ahead of every WDSP translation unit (third_party/wdsp/
 * CMakeLists.txt). Routes WDSP's _aligned_malloc()/_aligned_free() through the
 * host's counted allocator in port/wdsp_port.c, so WdspChannel can tell when a
 * WDSP call allocated on the audio thread.
 *
 * Windows: <malloc.h> declares the CRT pair first, and the macros below then
 * replace every later use. Linux and macOS: upstream's wdsp_align.h defines the
 * pair as static inline functions over posix_memalign(); claiming its include
 * guard here keeps that definition out, so the macros below are the only one.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef _WIN32
#include <malloc.h>
#else
#include <stdlib.h>
#define _wdsp_align_h 1
#endif

#ifdef __cplusplus
extern "C" {
#endif

void* wdspAlignedAllocate(size_t size, size_t alignment);
void wdspAlignedFree(void* pointer);

#ifdef __cplusplus
}
#endif

#define _aligned_malloc(size, alignment) wdspAlignedAllocate((size), (alignment))
#define _aligned_free(pointer) wdspAlignedFree((pointer))
