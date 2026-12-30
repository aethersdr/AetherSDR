//=========================================================================
// Name:            freedv_sanitizers.h
// Purpose:         Defines items needed to enable LLVM sanitizer execution.
//
// Authors:         Mooneer Salem
// License:
//
//  All rights reserved.
//
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions
// are met:
//
// - Redistributions of source code must retain the above copyright
// notice, this list of conditions and the following disclaimer.
//
// - Redistributions in binary form must reproduce the above copyright
// notice, this list of conditions and the following disclaimer in the
// documentation and/or other materials provided with the distribution.
//
// THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
// ``AS IS'' AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
// LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
// A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT OWNER
// OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
// EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
// PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
// PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF
// LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING
// NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
// SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
//  
//=========================================================================

#ifndef SANITIZERS_H
#define SANITIZERS_H

#if defined(__clang__)
#if defined(__has_feature) && __has_feature(realtime_sanitizer)
#define RTSAN_IS_ENABLED
#else
#define FREEDV_NONBLOCKING noexcept
#endif // defined(__has_feature) && __has_feature(realtime_sanitizer)
#else
#define FREEDV_NONBLOCKING noexcept
#endif // defined(__clang__)

#if defined(RTSAN_IS_ENABLED)
#include <sanitizer/rtsan_interface.h>
#define FREEDV_NONBLOCKING_EXCEPT [[clang::nonblocking]]
#define FREEDV_NONBLOCKING noexcept [[clang::nonblocking]]

// *_VERIFIED_SAFE are intended for use where the code was manually verified
// to be RT-safe (i.e. for third party libraries). rtsan run-time checks are
// still enabled in case this ever changes in a future release of rtsan and/or
// the library in question.
#define FREEDV_BEGIN_VERIFIED_SAFE                                       \
        _Pragma("clang diagnostic push")                                 \
        _Pragma("clang diagnostic ignored \"-Wunknown-warning-option\"") \
        _Pragma("clang diagnostic ignored \"-Wfunction-effects\"")       
#define FREEDV_END_VERIFIED_SAFE                                         \
        _Pragma("clang diagnostic pop")                                  

#define FREEDV_BEGIN_REALTIME_UNSAFE                                     \
    {                                                                    \
        FREEDV_BEGIN_VERIFIED_SAFE                                       \
        __rtsan_disable();
#define FREEDV_END_REALTIME_UNSAFE                                       \
        __rtsan_enable();                                                \
        FREEDV_END_VERIFIED_SAFE                                         \
    }

#else
#define FREEDV_NONBLOCKING_EXCEPT
#define FREEDV_NONBLOCKING noexcept
#define FREEDV_BEGIN_VERIFIED_SAFE
#define FREEDV_END_VERIFIED_SAFE
#define FREEDV_BEGIN_REALTIME_UNSAFE {
#define FREEDV_END_REALTIME_UNSAFE }
#endif // defined(RTSAN_IS_ENABLED)

#endif // SANITIZERS_H
