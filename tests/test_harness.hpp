#pragma once

#include <cstdlib>
#include <exception>
#include <functional>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace TestHarness {

struct TestCase {
    std::string           name;
    std::function<void()> fn;
};

struct Failure {
    std::string message;
};

inline std::vector<TestCase>& registry() {
    static std::vector<TestCase> tests;
    return tests;
}

inline int registerTest(std::string name, std::function<void()> fn) {
    registry().push_back({.name = std::move(name), .fn = std::move(fn)});
    return 0;
}

[[noreturn]] inline void fail(const char* file, int line, const std::string& msg) {
    std::ostringstream oss;
    oss << file << ":" << line << ": " << msg;
    throw Failure{.message = oss.str()};
}

template <typename A, typename B>
inline void checkEq(const char* file, int line, const char* exprA, const char* exprB, const A& a, const B& b) {
    if (!(a == b)) {
        std::ostringstream oss;
        oss << "CHECK_EQ failed: " << exprA << " (" << a << ") != " << exprB << " (" << b << ")";
        fail(file, line, oss.str());
    }
}

template <typename A, typename B>
inline void checkNe(const char* file, int line, const char* exprA, const char* exprB, const A& a, const B& b) {
    if (!(a != b)) {
        std::ostringstream oss;
        oss << "CHECK_NE failed: " << exprA << " (" << a << ") == " << exprB << " (" << b << ")";
        fail(file, line, oss.str());
    }
}

inline int runAll(const char* suiteName) {
    int passed = 0;
    int failed = 0;

    std::cout << "[SUITE] " << suiteName << " (" << registry().size() << " tests)\n";
    for (const auto& tc : registry()) {
        try {
            tc.fn();
            ++passed;
            std::cout << "  [PASS] " << tc.name << "\n";
        } catch (const Failure& f) {
            ++failed;
            std::cerr << "  [FAIL] " << tc.name << "\n         " << f.message << "\n";
        } catch (const std::exception& e) {
            ++failed;
            std::cerr << "  [FAIL] " << tc.name << "\n         unexpected exception: " << e.what() << "\n";
        } catch (...) {
            ++failed;
            std::cerr << "  [FAIL] " << tc.name << "\n         unknown exception\n";
        }
    }

    std::cout << "[RESULT] " << suiteName << ": " << passed << " passed, " << failed << " failed\n";
    return failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}

} // namespace TestHarness

#define TEST_CONCAT_IMPL(a, b) a##b
#define TEST_CONCAT(a, b)      TEST_CONCAT_IMPL(a, b)

#define TEST_CASE(testName)                                                                                \
    static void TEST_CONCAT(test_fn_, __LINE__)();                                                         \
    static const int TEST_CONCAT(test_reg_, __LINE__) =                                                    \
        TestHarness::registerTest(testName, &TEST_CONCAT(test_fn_, __LINE__));                             \
    static void TEST_CONCAT(test_fn_, __LINE__)()

#define CHECK(expr)                                                                                        \
    do {                                                                                                   \
        if (!(expr))                                                                                       \
            TestHarness::fail(__FILE__, __LINE__, "CHECK failed: " #expr);                                 \
    } while (0)

#define CHECK_EQ(a, b) TestHarness::checkEq(__FILE__, __LINE__, #a, #b, (a), (b))
#define CHECK_NE(a, b) TestHarness::checkNe(__FILE__, __LINE__, #a, #b, (a), (b))

#define RUN_TEST_SUITE(suiteName)                                                                          \
    int main() {                                                                                           \
        return TestHarness::runAll(suiteName);                                                             \
    }
