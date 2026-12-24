/*  wdsp_platform.h

This file is part of a program that implements a Software-Defined Radio.

Copyright (C) 2026 Warren Pratt, NR0V

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301, USA.

The author can be reached by email at

warren@pratt.one

*/

/*  WHAT THIS IS

    The one place where WDSP chooses the operating system.  comm.h includes it
    first, ahead of everything else, so every WDSP source file sees it.

    WDSP is written in the Win32 vocabulary:  critical sections, semaphores,
    events, _beginthread(), the Interlocked functions, Sleep(), and so on.
    That vocabulary stays the library's internal API on every platform.

    WINDOWS.  This header includes the system headers that comm.h has always
    included, in the same order, and defines PORT as comm.h always has, so
    ChannelMaster (which includes comm.h) sees no change.  It adds a few small
    functions:  flush-to-zero, thread names (THREAD NAMES, below), and
    wdsp_seconds () and wdsp_full_path () (TIME AND FILES, below), all in this
    header, so that Windows needs no platform .c file.

    It also stops the build, with a message, if the
    compiler is asked to assume that no value is ever a NaN or an infinity
    (FAST MATH, below).

    LINUX AND macOS.  This header supplies the same Win32 names, mapped onto
    POSIX threads.  The few that need code are implemented in
    wdsp_platform_posix.c, which is built only on these platforms (by CMake);
    it is not part of wdsp.vcxproj.  Nothing else in WDSP needs an #ifdef.

    FFTW'S HEADER.  It also chooses which fftw3.h WDSP uses.
    comm.h and nnrbypass.c include it as WDSP_FFTW3_H, defined below:

        Windows         "win/fftw3.h", WDSP's own copy, in the folder win.
                        A quoted name is looked for first in the folder of
                        the file that includes it, so ChannelMaster, which
                        includes comm.h from its own folder, finds it too,
                        and no project needs another include path.

        Linux, macOS    <fftw3.h>, the header of the FFTW installation that
                        WDSP links with.

    [The implementations are named wdsp_xxx, and the Win32 names are macros
    that call them.  So libwdsp.so never defines a symbol named Sleep or
    _beginthread, and cannot collide with a console that has its own versions
    of these (as the existing Linux ports do).  They are also marked hidden,
    so they are never exported, whatever visibility the build uses.]

    THIS HEADER IS INTERNAL.  Consoles use wdsp.h, which needs nothing from
    here.

    WHERE THE POSIX VERSIONS DIFFER FROM WINDOWS

        thread priority     AvSetMmThreadCharacteristics() ("Pro Audio") and
                            SetThreadPriority() do nothing.  [Real-time
                            scheduling on Linux needs privileges that a
                            console usually doesn't have, and the existing
                            Linux ports don't set it either.]

        console             AllocConsole() and FreeConsole() do nothing, and
                            freopen_s() leaves stdout alone when asked to
                            point it at "conout$" (wisdom.c does this for its
                            progress messages).  stdout already goes to the
                            terminal.

        OutputDebugStringA  writes to stderr, but only when the environment
                            variable WDSP_DEBUG is set (to anything).  [It is
                            how dprintf() reaches the Visual Studio Output
                            window on Windows, which a user doesn't see.  So
                            a console started from a terminal isn't filled
                            with WDSP's debugging messages (the NNR models
                            report themselves at every OpenChannel ()).]

        dprintf             POSIX has its own dprintf (int fd, ...), so WDSP's
                            is renamed to wdsp_dprintf by a macro.  The
                            spelling in the source is unchanged.
*/

#ifndef _wdsp_platform_h
#define _wdsp_platform_h

/********************************************************************************************************
*																										*
*											All Platforms												*
*																										*
********************************************************************************************************/

// THREAD NAMES.  Each thread that WDSP starts names itself, at its start,
// so that a debugger, a profiler or a system monitor shows what the thread is:
//
//		wdsp_set_thread_name (name, index)		names the calling thread:  'name', followed
//												by 'index' in decimal when index >= 0
//
// The names.  Each starts with 'W', for WDSP, so WDSP's threads sort together.
//
//		Wchan<n>		channel n's DSP thread					main.c,       wdspmain ()
//		Wflush<n>		channel n's flush thread				channel.c,    flushChannel ()
//		Wdisp<n>		analyzer (display) n's dispatcher		analyzer.c,   sendbuf ()
//						(it also computes the display's FFTs)
//		Wanull<n>		adaptive null estimator n's worker		anull.c,      anull_worker ()
//		WPSCalcCorr		PureSignal's calibration				calcc.c,      doPSCorrChange ()
//
// [The audio-file writers in utilities.c, which live only while they write a file, are
// not named.]
//
// A name is cut to 15 characters (WDSP_THREAD_NAME_SIZE - 1), Linux's limit, on every
// system, so that it reads the same everywhere.  The longest above is 11 characters.
//
// Naming never fails and never stops anything:  where a system can't name a thread,
// nothing is done.
//
//		Windows		SetThreadDescription (), in Windows 10 version 1607 and later, and in
//					Windows Server 2016 and later.  It is looked up when it is called, so
//					wdsp.dll loads and runs on older Windows as before, unnamed.  [Visual
//					Studio 2017 version 15.6 and later shows the names in its Threads
//					window, whether or not it was attached when the thread was named;  so
//					do WinDbg, the Windows Performance Analyzer and crash dumps.]
//		Linux		prctl (PR_SET_NAME):  top -H, htop, ps -L, gdb, perf, and
//					/proc/<pid>/task/<tid>/comm
//		macOS		pthread_setname_np ():  Xcode, lldb, Instruments
//
// [wdsp_thread_name () builds the name;  it is here so that every platform builds it the
// same way.  It needs no header.  __inline, which MSVC, GCC and Clang all accept.]
#define WDSP_THREAD_NAME_SIZE			16			// characters, with the terminating zero

static __inline void wdsp_thread_name (char* s, const char* name, int index)
{
	char d[12];
	int n = 0, k = 0;
	unsigned int v = (unsigned int)index;
	while (name[n] != 0 && n < WDSP_THREAD_NAME_SIZE - 1)
	{
		s[n] = name[n];
		n++;
	}
	if (index >= 0)
	{
		do
		{
			d[k++] = (char)('0' + (int)(v % 10u));
			v /= 10u;
		} while (v != 0);
		while (k > 0 && n < WDSP_THREAD_NAME_SIZE - 1)
			s[n++] = d[--k];
	}
	s[n] = 0;
}

// FAST MATH.  WDSP checks values for NaN and infinity (is_finite (), functions.c:
// x >= -DBL_MAX && x <= DBL_MAX), to refuse a bad value from a console and to keep one from spreading
// through a filter.  A compiler told that no value is ever a NaN or an infinity removes those checks:
// with GCC 13 and -ffast-math, is_finite (NaN) returned 1.
// So the build stops here if it was asked to:  -ffast-math, -Ofast or -ffinite-math-only (GCC, Clang),
// /fp:fast (MSVC).  [GCC and Clang define __FINITE_MATH_ONLY__ as 0 otherwise.]
#if defined(__FAST_MATH__) || (defined(__FINITE_MATH_ONLY__) && __FINITE_MATH_ONLY__) || defined(_M_FP_FAST)
#error "WDSP must not be compiled with -ffast-math, -Ofast, -ffinite-math-only or /fp:fast:  its checks for NaN and infinity would be removed.  Use -O2 or -O3 (GCC, Clang) or /fp:precise (MSVC)."
#endif

#if defined(_WIN32) || defined(_WIN64)

/********************************************************************************************************
*																										*
*												Windows													*
*																										*
********************************************************************************************************/

// [The same headers, in the same order, that comm.h has always included.  windows.h is
// spelled in lower case, as MinGW's is, so that WDSP can also be cross-compiled for
// Windows on Linux, where file names are case-sensitive.  Windows itself ignores case.]
#include <windows.h>
#include <process.h>
#include <intrin.h>
#include <math.h>
#include <stdint.h>
#include <time.h>
#include <avrt.h>
#include <assert.h>

// PORT marks a function that the DLL exports.  [Spelled exactly as before, and as
// in ChannelMaster's obbuffs.h, so the two definitions never conflict.]
#ifndef PORT
#define PORT							__declspec( dllexport )
#endif

// FFTW's header:  WDSP's own copy (see the top of this file).
#define WDSP_FFTW3_H					"win/fftw3.h"

// FLUSH-TO-ZERO.  The processor's flush-to-zero mode is a per-thread setting (bit 15
// of MXCSR on x86/x64), and a new thread starts with it off.  Each DSP thread turns
// it on for itself, at its start.
//
//		flush_to_zero_on ()		turns it on for the calling thread;  returns 1 if it
//								was already on, 0 if it was off
//		flush_to_zero_off ()	turns it off for the calling thread
//
// [A thread that WDSP creates just calls flush_to_zero_on ().  flush_to_zero_off () and the
// value flush_to_zero_on () returns are for work done on a borrowed thread (one of the
// system's thread pool), which must be left as it was found;  nothing uses them at present.]
//
// [static __inline functions rather than macros, so a call whose result isn't used
// draws no warning.  _mm_getcsr () and _mm_setcsr () come from <intrin.h>.]
static __inline int flush_to_zero_on (void)
{
	unsigned int csr = _mm_getcsr ();
	_mm_setcsr (csr | _MM_FLUSH_ZERO_ON);
	return (csr & _MM_FLUSH_ZERO_MASK) != 0;
}

static __inline void flush_to_zero_off (void)
{
	_mm_setcsr (_mm_getcsr () & ~_MM_FLUSH_ZERO_MASK);
}

// THREAD NAMES (see All Platforms, above).  SetThreadDescription () is
// looked up when it is called:  in kernel32.dll, and then in KernelBase.dll (Windows 10
// version 1607 has it only there).  Before Windows 10 version 1607 neither has it, and
// nothing is done.  [So wdsp.dll imports nothing new, and needs no newer Windows than
// before.  The lookup costs a few microseconds, once per thread, at its start.]
typedef HRESULT (WINAPI *wdsp_SetThreadDescription_fn) (HANDLE thread, PCWSTR description);

static __inline void wdsp_set_thread_name (const char* name, int index)
{
	char s[WDSP_THREAD_NAME_SIZE];
	WCHAR w[WDSP_THREAD_NAME_SIZE];
	wdsp_SetThreadDescription_fn set_description = NULL;
	HMODULE h;
	int i;
	// [GetProcAddress () returns a FARPROC;  the cast through void (*) (void) draws no
	// warning from MSVC, GCC or Clang.]
	if ((h = GetModuleHandleW (L"kernel32.dll")) != NULL)
		set_description = (wdsp_SetThreadDescription_fn)(void (*) (void))GetProcAddress (h, "SetThreadDescription");
	if (set_description == NULL && (h = GetModuleHandleW (L"KernelBase.dll")) != NULL)
		set_description = (wdsp_SetThreadDescription_fn)(void (*) (void))GetProcAddress (h, "SetThreadDescription");
	if (set_description == NULL) return;
	wdsp_thread_name (s, name, index);
	for (i = 0; i < WDSP_THREAD_NAME_SIZE; i++)			// [the names are ASCII]
		if ((w[i] = (WCHAR)(unsigned char)s[i]) == 0) break;
	set_description (GetCurrentThread (), w);			// [its result is of no use here]
}

// TIME AND FILES.
//
//		wdsp_seconds ()						the time in seconds, from a fixed origin, that never
//											goes back and is not changed by setting the clock:
//											QueryPerformanceCounter () here, CLOCK_MONOTONIC on
//											Linux and macOS.  For time-outs measured in time, and
//											for timing (the NNR profiler, nnet.c).
//		wdsp_full_path (buf, size, name)	the full path of the file 'name' (relative to the
//											current folder) in buf, size bytes;  returns buf, or
//											NULL if it can't.  GetFullPathNameA () here, realpath ()
//											on Linux and macOS (where the file must exist).
//
// [Why time-outs are measured in time:  Linux sleeps 1 ms, but Windows wakes a sleeping or
// waiting thread only at a timer tick, every 15.625 ms at its default resolution, unless the
// process asks for a finer one (timeBeginPeriod (), which WDSP leaves to the console).  So a
// wait that counted 100 passes of a "1 ms" wait would take about 1.6 s on Windows.  A wait ends
// when an event says that what it waits for has happened, and gives up when wdsp_seconds ()
// says its time is up.]
static __inline double wdsp_seconds (void)
{
	LARGE_INTEGER f, t;
	QueryPerformanceFrequency (&f);					// [fixed at boot;  always succeeds since Windows XP]
	QueryPerformanceCounter (&t);
	return (double)t.QuadPart / (double)f.QuadPart;
}

static __inline char* wdsp_full_path (char* buf, size_t size, const char* name)
{
	DWORD n = GetFullPathNameA (name, (DWORD)size, buf, NULL);
	return (n > 0 && n < size) ? buf : NULL;
}

#else

/********************************************************************************************************
*																										*
*										POSIX (Linux, macOS)											*
*																										*
********************************************************************************************************/

// [On Windows, Windows.h and the CRT headers bring these in.]
#include <pthread.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <assert.h>
#include "wdsp_align.h"									// _aligned_malloc (), _aligned_free ()

// The implementations in wdsp_platform_posix.c are never exported.
#define WDSP_INTERNAL					__attribute__ ((visibility ("hidden")))

// FFTW's header:  the installed FFTW's own (see the top of this file).
#define WDSP_FFTW3_H					<fftw3.h>

// ---------------------------------------- export -----------------------------------------------------

// PORT marks a function that the library exports.  [A build with -fvisibility=hidden
// then exports exactly the functions that the Windows DLL exports.]
#ifndef PORT
#define PORT							__attribute__ ((visibility ("default")))
#endif

// __declspec (x) becomes __wdsp_declspec_x, so the existing spellings work unchanged.
// [WDSP uses __declspec (align (16)) on a few arrays.]
#define __declspec(x)					__wdsp_declspec_##x
#define __wdsp_declspec_dllexport		__attribute__ ((visibility ("default")))
#define __wdsp_declspec_dllimport
#define __wdsp_declspec_align(n)		__attribute__ ((aligned (n)))

// ---------------------------------------- types and keywords -----------------------------------------

typedef void*							HANDLE;
typedef uint32_t						DWORD;
typedef long							LONG;
typedef int								BOOL;
typedef unsigned char					byte;

#ifndef TRUE
#define TRUE							1
#endif
#ifndef FALSE
#define FALSE							0
#endif

#define TEXT(s)							s
#define WINAPI
#ifndef __cdecl
#define __cdecl
#endif
#ifndef __stdcall
#define __stdcall
#endif

// [Windows.h defines these as macros (unless NOMINMAX is defined).]
#ifndef min
#define min(a, b)						(((a) < (b)) ? (a) : (b))
#endif
#ifndef max
#define max(a, b)						(((a) > (b)) ? (a) : (b))
#endif

// ---------------------------------------- critical sections ------------------------------------------

// A Win32 critical section is recursive:  the thread that holds it may enter it
// again.  So it is a recursive mutex here.  [The spin count is a Windows tuning
// hint, and is ignored.]
typedef pthread_mutex_t					CRITICAL_SECTION, *LPCRITICAL_SECTION;

WDSP_INTERNAL void wdsp_InitializeCriticalSection (CRITICAL_SECTION* cs);
WDSP_INTERNAL BOOL wdsp_InitializeCriticalSectionAndSpinCount (CRITICAL_SECTION* cs, DWORD spin);

#define InitializeCriticalSection(cs)						wdsp_InitializeCriticalSection (cs)
#define InitializeCriticalSectionAndSpinCount(cs, spin)		wdsp_InitializeCriticalSectionAndSpinCount ((cs), (spin))
// THE LOCK CHECKER, for test builds (CMake -DWDSP_LOCK_CHECK=ON;  off by default, and then none of it is compiled).
// A zeroed pthread mutex is a valid mutex, so a lock entered before it is initialized works here, where on Windows it
// is an access violation.  With the checker on, Enter, Leave and Delete stop the program, with a message and a
// backtrace, if the lock was not initialized, or was deleted (wdsp_platform_posix.c).  It serializes every lock
// operation on one mutex of its own, so it changes the timing:  run ThreadSanitizer without it.
#if defined(WDSP_LOCK_CHECK)
	WDSP_INTERNAL int wdsp_lockcheck_enter (CRITICAL_SECTION* cs, const char* file, int line);
	WDSP_INTERNAL int wdsp_lockcheck_leave (CRITICAL_SECTION* cs, const char* file, int line);
	WDSP_INTERNAL int wdsp_lockcheck_delete (CRITICAL_SECTION* cs, const char* file, int line);
	#define EnterCriticalSection(cs)						wdsp_lockcheck_enter ((cs), __FILE__, __LINE__)
	#define LeaveCriticalSection(cs)						wdsp_lockcheck_leave ((cs), __FILE__, __LINE__)
	#define DeleteCriticalSection(cs)						wdsp_lockcheck_delete ((cs), __FILE__, __LINE__)
#else
	#define EnterCriticalSection(cs)						pthread_mutex_lock (cs)
	#define LeaveCriticalSection(cs)						pthread_mutex_unlock (cs)
	#define DeleteCriticalSection(cs)						pthread_mutex_destroy (cs)
#endif

// ---------------------------------------- interlocked operations -------------------------------------

// Each is a full memory barrier and returns what the Win32 function returns:
//		InterlockedIncrement, InterlockedDecrement		the new value
//		InterlockedExchange, InterlockedAnd				the old value
//		InterlockedBitTestAndSet / AndReset				the old value of the bit
// [The compiler's __atomic built-ins take any integer type, so they work on WDSP's
// long, LONG and int flags alike.  long is 64 bits here and 32 bits on Windows.
// That would matter only to InterlockedAnd (p, 0xFFFFFFFF), which WDSP uses to read
// a few counters (underflows, overflows) and flags;  those are never negative, so it
// doesn't.]
#define InterlockedIncrement(p)				__atomic_add_fetch ((p), 1, __ATOMIC_SEQ_CST)
#define InterlockedDecrement(p)				__atomic_sub_fetch ((p), 1, __ATOMIC_SEQ_CST)
#define InterlockedExchange(p, v)			__atomic_exchange_n ((p), (v), __ATOMIC_SEQ_CST)
#define InterlockedAnd(p, m)				__atomic_fetch_and ((p), (m), __ATOMIC_SEQ_CST)
#define _InterlockedAnd(p, m)				__atomic_fetch_and ((p), (m), __ATOMIC_SEQ_CST)
#define InterlockedBitTestAndSet(p, b)		wdsp_bit (__atomic_fetch_or  ((p),  (1L << (b)), __ATOMIC_SEQ_CST), (b))
#define InterlockedBitTestAndReset(p, b)	wdsp_bit (__atomic_fetch_and ((p), ~(1L << (b)), __ATOMIC_SEQ_CST), (b))
// [InterlockedCompareExchange (p, exchange, comparand):  if *p is 'comparand', it becomes
//  'exchange';  either way the value *p held is returned, as Win32's does.  For WDSP's long (iqc.c,
//  publishPeak_iqc ()).  On a failure __atomic_compare_exchange_n () writes the value it found into 'c', so 'c' is
//  the value *p held in both cases.]
#define InterlockedCompareExchange(p, v, c)	wdsp_cas ((p), (v), (c))
static inline long wdsp_cas (volatile long* p, long v, long c)
{
	__atomic_compare_exchange_n (p, &c, v, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
	return c;
}

// [Bit b of the old value.  A function, not an expression in the macros above, so
// that WDSP's many calls that don't use the result draw no "value computed is not
// used" warning.]
static inline int wdsp_bit (long old_value, long b)
{
	return (int)((old_value >> b) & 1);
}

// ---------------------------------------- semaphores, events, waits ----------------------------------

// What WDSP uses:
//		CreateSemaphore, CreateSemaphoreW	counting semaphores (maximum 1000) and binary ones (maximum 1)
//		CreateEvent							auto-reset events
//		ReleaseSemaphore, SetEvent, ResetEvent, CloseHandle
//		WaitForSingleObject					timeouts INFINITE, 0, 1 ms, 500 ms, and a caller-supplied value
//		WaitForMultipleObjects				wait-any, INFINITE, on five binary semaphores (calcc.c)
//
// Each object is a mutex, a condition variable and a count, so all of these behave
// as on Windows, including a semaphore's maximum count and an event's auto-reset.
// No wait polls.  [macOS has neither unnamed POSIX semaphores nor sem_timedwait (),
// so sem_t is not used.]  Names, security attributes and manual-reset events are
// accepted and ignored or handled as Win32 does;  see wdsp_platform_posix.c.

#define INFINITE						0xFFFFFFFFu
#define WAIT_OBJECT_0					0x00000000u
#define WAIT_TIMEOUT					0x00000102u
#define WAIT_FAILED						0xFFFFFFFFu

WDSP_INTERNAL HANDLE	wdsp_CreateSemaphore		(long initial_count, long maximum_count);
WDSP_INTERNAL HANDLE	wdsp_CreateEvent			(int manual_reset, int initial_state);
WDSP_INTERNAL BOOL		wdsp_ReleaseSemaphore		(HANDLE h, long release_count, long* previous_count);
WDSP_INTERNAL BOOL		wdsp_SetEvent				(HANDLE h);
WDSP_INTERNAL BOOL		wdsp_ResetEvent				(HANDLE h);
WDSP_INTERNAL DWORD		wdsp_WaitForSingleObject	(HANDLE h, DWORD ms);
WDSP_INTERNAL DWORD		wdsp_WaitForMultipleObjects	(DWORD count, HANDLE const* h, BOOL wait_all, DWORD ms);
WDSP_INTERNAL BOOL		wdsp_CloseHandle			(HANDLE h);

#define CreateSemaphore(attr, init, max, name)		wdsp_CreateSemaphore ((init), (max))
#define CreateSemaphoreW(attr, init, max, name)		wdsp_CreateSemaphore ((init), (max))
#define CreateEvent(attr, manual, init, name)		wdsp_CreateEvent ((manual), (init))
#define ReleaseSemaphore(h, n, prev)				wdsp_ReleaseSemaphore ((h), (n), (prev))
#define SetEvent(h)									wdsp_SetEvent (h)
#define ResetEvent(h)								wdsp_ResetEvent (h)
#define WaitForSingleObject(h, ms)					wdsp_WaitForSingleObject ((h), (DWORD)(ms))
#define WaitForMultipleObjects(n, h, all, ms)		wdsp_WaitForMultipleObjects ((n), (HANDLE const*)(h), (all), (DWORD)(ms))
#define CloseHandle(h)								wdsp_CloseHandle (h)

// ---------------------------------------- threads ----------------------------------------------------

// _beginthread () starts a detached thread, as on Windows, and returns -1 if it
// can't.  [A stack_size of 0 means at least 1 MB, the Windows default.  macOS
// gives a new thread only 512 KB.]
WDSP_INTERNAL uintptr_t	wdsp_beginthread				(void (*start) (void*), unsigned stack_size, void* arg);
WDSP_INTERNAL BOOL		wdsp_SetThreadPriority			(HANDLE thread, int priority);
WDSP_INTERNAL HANDLE	wdsp_AvSetMmThreadCharacteristics	(const char* task, DWORD* task_index);
WDSP_INTERNAL BOOL		wdsp_AvSetMmThreadPriority		(HANDLE h, int priority);
WDSP_INTERNAL BOOL		wdsp_AvRevertMmThreadCharacteristics	(HANDLE h);

#define _beginthread(start, stack_size, arg)		wdsp_beginthread ((start), (stack_size), (arg))
#define _endthread()								pthread_exit (NULL)
#define GetCurrentThread()							((HANDLE)(uintptr_t)pthread_self ())
#define THREAD_PRIORITY_HIGHEST						2
#define SetThreadPriority(thread, priority)			wdsp_SetThreadPriority ((thread), (priority))
#define AvSetMmThreadCharacteristics(task, index)	wdsp_AvSetMmThreadCharacteristics ((task), (index))
#define AvSetMmThreadPriority(h, priority)			wdsp_AvSetMmThreadPriority ((h), (priority))
#define AvRevertMmThreadCharacteristics(h)			wdsp_AvRevertMmThreadCharacteristics (h)

// ---------------------------------------- thread names -----------------------------------------------

// Thread names (see All Platforms, above).  Linux:  prctl (PR_SET_NAME).  macOS:
// pthread_setname_np ().  Any other system:  nothing.  Each names the calling thread.
WDSP_INTERNAL void		wdsp_set_thread_name	(const char* name, int index);

// ---------------------------------------- time, console, debugging output ----------------------------

WDSP_INTERNAL void		wdsp_Sleep				(DWORD ms);
WDSP_INTERNAL void		wdsp_OutputDebugStringA	(const char* s);
WDSP_INTERNAL BOOL		wdsp_AllocConsole		(void);
WDSP_INTERNAL BOOL		wdsp_FreeConsole		(void);
WDSP_INTERNAL int		wdsp_freopen_s			(FILE** pf, const char* name, const char* mode, FILE* stream);

#define Sleep(ms)									wdsp_Sleep (ms)
#define OutputDebugStringA(s)						wdsp_OutputDebugStringA (s)
#define AllocConsole()								wdsp_AllocConsole ()
#define FreeConsole()								wdsp_FreeConsole ()
#define freopen_s(pf, name, mode, stream)			wdsp_freopen_s ((pf), (name), (mode), (stream))

// TIME AND FILES, as on Windows (see there):  CLOCK_MONOTONIC;  realpath ().
WDSP_INTERNAL double	wdsp_seconds			(void);
WDSP_INTERNAL char*		wdsp_full_path			(char* buf, size_t size, const char* name);

// [After <stdio.h>, which declares POSIX's own dprintf.]
#define dprintf										wdsp_dprintf

// ---------------------------------------- flush-to-zero ----------------------------------------------

// As on Windows (see above):  flush_to_zero_on () turns the mode on for the calling
// thread and returns 1 if it was already on;  flush_to_zero_off () turns it off.
// [x86/x64:  MXCSR bit 15.  ARM64 (Apple Silicon, 64-bit Raspberry Pi):  FPCR bit
// 24.  32-bit ARM with VFP:  FPSCR bit 24.  On ARM the one bit also treats denormal
// inputs as zero.  Any other processor:  nothing is done, and flush_to_zero_on ()
// returns 1, so nothing is "restored" either.]
WDSP_INTERNAL int		wdsp_flush_to_zero_on	(void);
WDSP_INTERNAL void		wdsp_flush_to_zero_off	(void);

#define flush_to_zero_on()							wdsp_flush_to_zero_on ()
#define flush_to_zero_off()							wdsp_flush_to_zero_off ()

#endif

#endif
