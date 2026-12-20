// xyo-cpp: tests/platform 用の setenv 互換（Windows ネイティブビルド）。
// UCRT/MSVCRT には POSIX setenv/unsetenv が無いため _putenv_s で代替する。
// インクルードするだけでよい（ヘッダオンリー）。
#pragma once

#ifdef _WIN32
#include <cstdlib>
#include <cstring>

// Some Windows test targets already force-include tests/test_env_compat.hpp.
// Both compatibility headers intentionally use the same helper names, so make
// this opt-in header a no-op when that forced definition is already present.
#ifndef setenv
static inline int xyo_test_setenv_compat(const char* name, const char* value,
                                         int /*overwrite*/) {
    return _putenv_s(name, value) == 0 ? 0 : -1;
}
#define setenv xyo_test_setenv_compat
#endif
#ifndef unsetenv
static inline int xyo_test_unsetenv_compat(const char* name) {
    return _putenv_s(name, "") == 0 ? 0 : -1;
}
#define unsetenv xyo_test_unsetenv_compat
#endif
#endif
