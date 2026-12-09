// Minimal check macros for the manual transmission tests (same style as the loader's tests).
#pragma once
#include <cmath>
#include <cstdio>

namespace mt_test {
inline int g_pass = 0, g_fail = 0;
inline bool approx(double a, double b, double tol) { return std::fabs(a - b) <= tol; }
}  // namespace mt_test

#define CHECK(cond, ...)                                                                                             \
    do {                                                                                                             \
        if (cond) { ++mt_test::g_pass; }                                                                             \
        else {                                                                                                       \
            ++mt_test::g_fail;                                                                                       \
            std::printf("FAIL %s:%d: ", __FILE__, __LINE__);                                                         \
            std::printf(__VA_ARGS__);                                                                                \
            std::printf("\n");                                                                                       \
        }                                                                                                            \
    } while (0)
