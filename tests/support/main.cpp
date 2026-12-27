#include <cstdio>
#include <cstring>

#include "check.hpp"

namespace test {
static int failures = 0;
std::vector<Case>& cases() { static std::vector<Case> c; return c; }
void fail(const char* file, int line, const std::string& what) {
    ++failures;
    std::printf("  %s:%d: %s\n", file, line, what.c_str());
}
} // namespace test

// Arguments: nothing for all tests, or groups, or parts of names.
int main(int argc, char** argv) {
    int run = 0, bad = 0;
    for (const test::Case& c : test::cases()) {
        bool wanted = argc < 2;
        for (int k = 1; k < argc; ++k) wanted |= c.group == argv[k] || c.name.find(argv[k]) != std::string::npos;
        if (!wanted) continue;
        const int before = test::failures;
        try { c.run(); } catch (const std::exception& e) { test::fail(c.name.c_str(), 0, std::string("exception: ") + e.what()); }
        ++run;
        if (test::failures != before) { ++bad; std::printf("FAIL %s: %s\n", c.group.c_str(), c.name.c_str()); }
    }
    std::printf("%d tests, %d failed\n", run, bad);
    return bad || !run;
}
