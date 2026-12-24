// Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

#pragma once
// Shared test scaffolding for desktopd tests (ariadne convention).
//
// CHECK/CHECK_EQ record failures instead of aborting so one run reports
// everything. Scratch directories live under $DD_TEST_TMP (set by `make
// test`), one subdirectory per test, removed on exit.

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unistd.h>
#include <sys/stat.h>

namespace ddtest {

inline int& failureCount() {
    static int n = 0;
    return n;
}

inline void reportFailure(const char* file, int line, const std::string& what) {
    std::fprintf(stderr, "CHECK FAILED %s:%d: %s\n", file, line, what.c_str());
    ++failureCount();
}

// Per-test scratch directory under $DD_TEST_TMP (created 0700).
inline std::string scratchDir(const char* test_name) {
    const char* base = std::getenv("DD_TEST_TMP");
    std::string root = (base && *base) ? base : "/tmp";
    std::string dir = root + "/dd_" + test_name + "_" + std::to_string(static_cast<long>(::getpid()));
    ::mkdir(dir.c_str(), 0700);
    return dir;
}

inline int finish(const char* test_name) {
    if (failureCount() == 0) {
        std::printf("%s: PASS\n", test_name);
        return 0;
    }
    std::printf("%s: FAIL (%d check(s))\n", test_name, failureCount());
    return 1;
}

}  // namespace ddtest

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) ::ddtest::reportFailure(__FILE__, __LINE__, #cond);       \
    } while (0)

#define CHECK_EQ(a, b)                                                          \
    do {                                                                        \
        auto&& va = (a);                                                         \
        auto&& vb = (b);                                                         \
        if (!(va == vb))                                                         \
            ::ddtest::reportFailure(__FILE__, __LINE__,                          \
                                    std::string(#a) + " == " + #b);             \
    } while (0)
