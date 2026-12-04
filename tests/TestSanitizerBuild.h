#pragma once

// AETHER_TEST_SANITIZED is defined when this translation unit is compiled under
// ASan or TSan, for tests whose wall-clock budgets or tolerances widen there.
// GCC reports these sanitizers through __SANITIZE_*__ and Clang through
// __has_feature. UBSan on its own defines neither.
#if defined(__SANITIZE_THREAD__) || defined(__SANITIZE_ADDRESS__)
#  define AETHER_TEST_SANITIZED 1
#elif defined(__has_feature)
#  if __has_feature(thread_sanitizer) || __has_feature(address_sanitizer)
#    define AETHER_TEST_SANITIZED 1
#  endif
#endif
