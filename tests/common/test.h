#pragma once

#include <cstdio>
#include <vector>

namespace test {

struct Case {
    const char* name;
    void (*run)();
};

inline std::vector<Case>& Cases() {
    static std::vector<Case> cases;
    return cases;
}

inline int& Failures() {
    static int failures = 0;
    return failures;
}

struct Registration {
    Registration(const char* name, void (*run)()) { Cases().push_back({name, run}); }
};

inline void Fail(const char* expression, const char* file, int line) {
    std::printf("  check failed: %s (%s:%d)\n", expression, file, line);
    ++Failures();
}

inline int RunAll() {
    int failedTests = 0;
    for (const Case& testCase : Cases()) {
        const int before = Failures();
        testCase.run();
        const bool passed = Failures() == before;
        std::printf("%s %s\n", passed ? "PASS" : "FAIL", testCase.name);
        failedTests += passed ? 0 : 1;
    }
    std::printf("%zu tests, %d failed\n", Cases().size(), failedTests);
    return failedTests;
}

}

#define TEST(name)                                                  \
    static void name();                                             \
    static const test::Registration name##Registration(#name, name); \
    static void name()

#define CHECK(expression)                                   \
    do {                                                    \
        if (!(expression)) {                                \
            test::Fail(#expression, __FILE__, __LINE__);   \
        }                                                   \
    } while (false)
