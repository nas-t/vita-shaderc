// A small test framework: TEST(group, name) { CHECK(condition); }
#pragma once

#include <functional>
#include <sstream>
#include <string>
#include <vector>

namespace test {

struct Case { std::string group, name; std::function<void()> run; };
std::vector<Case>& cases();
void fail(const char* file, int line, const std::string& what);
struct Add { Add(const char* g, const char* n, std::function<void()> f) { cases().push_back({g, n, std::move(f)}); } };

template <class A, class B> void equal(const char* file, int line, const char* text, const A& a, const B& b) {
    if (a == b) return;
    std::ostringstream s;
    s << text << ": " << a << " and " << b;
    fail(file, line, s.str());
}

} // namespace test

#define TEST_JOIN2(a, b) a##b
#define TEST_JOIN(a, b) TEST_JOIN2(a, b)
#define TEST(group, name) \
    static void TEST_JOIN(test_, __LINE__)(); \
    static test::Add TEST_JOIN(add_, __LINE__)(#group, name, TEST_JOIN(test_, __LINE__)); \
    static void TEST_JOIN(test_, __LINE__)()
#define CHECK(c) do { if (!(c)) test::fail(__FILE__, __LINE__, #c); } while (0)
#define CHECK_EQUAL(a, b) test::equal(__FILE__, __LINE__, #a " == " #b, a, b)
