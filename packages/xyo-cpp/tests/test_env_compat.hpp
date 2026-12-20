#pragma once

// POSIX setenv/unsetenv are used throughout the test binaries. MinGW does
// not provide them, so Windows test targets force-include this compatibility
// header. It is intentionally test-only; production code uses its own env
// helpers.
#ifdef _WIN32
#include <cstdlib>

static inline int xyo_test_setenv_compat(const char* name, const char* value,
                                         int overwrite) {
    (void)overwrite;
    return _putenv_s(name, value) == 0 ? 0 : -1;
}

static inline int xyo_test_unsetenv_compat(const char* name) {
    return _putenv_s(name, "") == 0 ? 0 : -1;
}

#define setenv(name, value, overwrite) \
    xyo_test_setenv_compat((name), (value), (overwrite))
#define unsetenv(name) xyo_test_unsetenv_compat((name))
#endif
