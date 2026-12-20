#pragma once

#include <cstdlib>
#include <string>

// Restore each setting before subsequent suites run in the same process.
struct ScopedTestEnv {
    const char* name;
    std::string previous;
    bool existed;
    ScopedTestEnv(const char* key, const char* setting)
        : name(key), existed(std::getenv(key) != nullptr) {
        if (existed) previous = std::getenv(key);
        put(setting);
    }
    ScopedTestEnv(const ScopedTestEnv&) = delete;
    ScopedTestEnv& operator=(const ScopedTestEnv&) = delete;

private:
    void put(const char* value) const {
#ifdef _WIN32
        _putenv_s(name, value ? value : "");
#else
        if (value) setenv(name, value, 1);
        else unsetenv(name);
#endif
    }

public:
    ~ScopedTestEnv() { put(existed ? previous.c_str() : nullptr); }
};
