#pragma once

// A deliberately tiny test harness. No gtest, no Catch2, no fetch step — the
// whole project stays `git clone && make`. If this ever grows past ~80 lines,
// that is the signal to adopt a real framework, not to keep extending it.

#include <cstdio>
#include <string>
#include <vector>

namespace tf {

struct Registry {
    int passed = 0;
    int failed = 0;
    std::vector<std::string> failures;

    static Registry& instance() {
        static Registry r;
        return r;
    }
};

inline void record(bool ok, const char* expr, const char* file, int line, const char* ctx) {
    Registry& r = Registry::instance();
    if (ok) {
        ++r.passed;
    } else {
        ++r.failed;
        r.failures.push_back(std::string(file) + ":" + std::to_string(line) + "  [" + ctx +
                             "]  " + expr);
    }
}

inline int report() {
    Registry& r = Registry::instance();
    std::printf("\n----------------------------------------\n");
    for (const std::string& f : r.failures) {
        std::printf("FAIL  %s\n", f.c_str());
    }
    std::printf("%d passed, %d failed\n", r.passed, r.failed);
    std::printf("----------------------------------------\n");
    return r.failed == 0 ? 0 : 1;
}

}  // namespace tf

// CTX is redefined at the top of each test function so failures say which
// scenario broke, not just which line.
#define CHECK(expr) ::tf::record((expr), #expr, __FILE__, __LINE__, CTX)
