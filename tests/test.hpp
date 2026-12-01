#pragma once
#include <functional>
#include <iostream>
#include <string>
#include <vector>

namespace test {
struct Case { const char *name; std::function<void ()> fn; };
inline std::vector<Case> &cases() { static std::vector<Case> c; return c; }
inline int &failures() { static int f = 0; return f; }
struct Register { Register(const char *name, std::function<void ()> fn) { cases().push_back({name, fn}); } };
}

#define TEST_CAT2(a, b) a##b
#define TEST_CAT(a, b) TEST_CAT2(a, b)
#define TEST(name) static void name(); static test::Register TEST_CAT(reg_, name)(#name, name); static void name()
#define CHECK(cond) do { if (!(cond)) { std::cerr << __FILE__ << ":" << __LINE__ << ": CHECK failed: " #cond "\n"; test::failures()++; } } while (0)
#define CHECK_EQ(a, b) do { auto va_ = (a); auto vb_ = (b); if (!(va_ == vb_)) { std::cerr << __FILE__ << ":" << __LINE__ << ": CHECK_EQ failed: " #a " == " #b " (" << va_ << " vs " << vb_ << ")\n"; test::failures()++; } } while (0)
