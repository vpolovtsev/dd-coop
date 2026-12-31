#pragma once

#include <cmath>
#include <functional>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace ddcoop::test {

struct TestCaseEntry {
    std::string name;
    std::function<void()> fn;
};

inline std::vector<TestCaseEntry>& registry() {
    static std::vector<TestCaseEntry> r;
    return r;
}

inline int& failureCount() {
    static int failures = 0;
    return failures;
}

inline int& assertionCount() {
    static int assertions = 0;
    return assertions;
}

struct AutoRegister {
    AutoRegister(const char* name, std::function<void()> fn) {
        registry().push_back(TestCaseEntry{name, std::move(fn)});
    }
};

inline void recordCheck(bool cond, const char* expr, const char* file, int line) {
    ++assertionCount();
    if (!cond) {
        ++failureCount();
        std::cerr << "  [FAIL] " << file << ":" << line << " CHECK(" << expr << ")\n";
    }
}

template <typename A, typename B>
inline void recordEq(const A& a, const B& b, const char* exprA, const char* exprB, const char* file, int line) {
    ++assertionCount();
    if (!(a == b)) {
        ++failureCount();
        std::cerr << "  [FAIL] " << file << ":" << line << " CHECK_EQ(" << exprA << ", " << exprB << ")\n";
    }
}

inline void recordNear(double a, double b, double eps, const char* exprA, const char* exprB, const char* file, int line) {
    ++assertionCount();
    if (std::fabs(a - b) > eps) {
        ++failureCount();
        std::cerr << "  [FAIL] " << file << ":" << line << " CHECK_NEAR(" << exprA << "=" << a
                  << ", " << exprB << "=" << b << ", eps=" << eps << ")\n";
    }
}

} // namespace ddcoop::test

#define DDCOOP_CONCAT_IMPL(a, b) a##b
#define DDCOOP_CONCAT(a, b) DDCOOP_CONCAT_IMPL(a, b)

#define TEST_CASE(name) \
    static void DDCOOP_CONCAT(test_fn_, __LINE__)(); \
    static ::ddcoop::test::AutoRegister DDCOOP_CONCAT(test_reg_, __LINE__)(name, DDCOOP_CONCAT(test_fn_, __LINE__)); \
    static void DDCOOP_CONCAT(test_fn_, __LINE__)()

#define CHECK(expr) ::ddcoop::test::recordCheck(static_cast<bool>(expr), #expr, __FILE__, __LINE__)
#define CHECK_EQ(a, b) ::ddcoop::test::recordEq((a), (b), #a, #b, __FILE__, __LINE__)
#define CHECK_NEAR(a, b, eps) ::ddcoop::test::recordNear(static_cast<double>(a), static_cast<double>(b), static_cast<double>(eps), #a, #b, __FILE__, __LINE__)

#define REQUIRE(expr) \
    do { \
        const bool ddcoop_req_ok_ = static_cast<bool>(expr); \
        ::ddcoop::test::recordCheck(ddcoop_req_ok_, #expr, __FILE__, __LINE__); \
        if (!ddcoop_req_ok_) return; \
    } while (false)
