// The host tests' tiny framework: TEST(name) { CHECK(...); }. test_rules.cpp holds main.
#pragma once
#include <cstdio>
#include <functional>
#include <utility>
#include <vector>

inline int g_fail = 0, g_checks = 0;
inline const char* g_test = "";
#define CHECK(c) do { g_checks++; if (!(c)) { g_fail++; std::printf("  FAIL %s:%d [%s] %s\n", __FILE__, __LINE__, g_test, #c); } } while (0)
#define CHECK_EQ(a, b) do { g_checks++; auto _a = (a); auto _b = (b); if (!(_a == _b)) { g_fail++; \
    std::printf("  FAIL %s:%d [%s] %s == %s (%d vs %d)\n", __FILE__, __LINE__, g_test, #a, #b, (int)_a, (int)_b); } } while (0)

inline std::vector<std::pair<const char*, std::function<void()>>>& tests() {
    static std::vector<std::pair<const char*, std::function<void()>>> t;
    return t;
}
struct Reg { Reg(const char* n, std::function<void()> f) { tests().push_back({n, f}); } };
#define TEST(name) static void name(); static Reg reg_##name(#name, name); static void name()
