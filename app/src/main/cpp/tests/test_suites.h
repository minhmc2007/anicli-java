#pragma once

#include <cstdio>

#include "anicli/fg/types.h"

namespace anicli::fg::tests {

inline int& failuresRef() {
    static int failures = 0;
    return failures;
}

#define CHECK_TRUE(cond)                                                       \
    do {                                                                       \
        if (!(cond)) {                                                         \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);        \
            ++::anicli::fg::tests::failuresRef();                              \
        }                                                                      \
    } while (0)

#define CHECK_NEAR(actual, expected, eps)                                      \
    do {                                                                       \
        const double _a = (actual);                                            \
        const double _e = (expected);                                          \
        if (std::abs(_a - _e) > (eps)) {                                       \
            std::printf("FAIL %s:%d: %s=%.6f expected %.6f (+/-%.6f)\n",       \
                        __FILE__, __LINE__, #actual, _a, _e, (double)(eps));   \
            ++::anicli::fg::tests::failuresRef();                              \
        }                                                                      \
    } while (0)

int runTimingTests();
int runSessionTests();
int runMathTests();
int runFixtureTests();
int runQualityMetricTests();

}  // namespace anicli::fg::tests
