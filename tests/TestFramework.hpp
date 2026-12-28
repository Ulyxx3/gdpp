#pragma once

#include <cmath>
#include <functional>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace gdpp::test {

    struct TestCase {
        std::string name;
        std::function<void()> fn;
    };

    inline std::vector<TestCase>& registry() {
        static std::vector<TestCase> cases;
        return cases;
    }

    struct Registrar {
        Registrar(const char* name, std::function<void()> fn) {
            registry().push_back(TestCase{name, std::move(fn)});
        }
    };

    class AssertionError : public std::runtime_error {
    public:
        using std::runtime_error::runtime_error;
    };

    inline int runAll() {
        int passed = 0;
        int failed = 0;
        for (const auto& tc : registry()) {
            try {
                tc.fn();
                std::cout << "[PASS] " << tc.name << '\n';
                ++passed;
            } catch (const std::exception& ex) {
                std::cerr << "[FAIL] " << tc.name << ": " << ex.what() << '\n';
                ++failed;
            } catch (...) {
                std::cerr << "[FAIL] " << tc.name << ": unknown exception\n";
                ++failed;
            }
        }
        std::cout << "Summary: " << passed << " passed, " << failed << " failed.\n";
        return failed == 0 ? 0 : 1;
    }

} // namespace gdpp::test

#define GDPP_TEST(name)                                                                            \
    static void gdpp_test_fn_##name();                                                             \
    static ::gdpp::test::Registrar gdpp_test_reg_##name(#name, gdpp_test_fn_##name);               \
    static void gdpp_test_fn_##name()

#define EXPECT_TRUE(expr)                                                                          \
    do {                                                                                           \
        if (!(expr)) {                                                                             \
            std::ostringstream oss;                                                                \
            oss << __FILE__ << ':' << __LINE__ << " EXPECT_TRUE(" #expr ") failed";                \
            throw ::gdpp::test::AssertionError(oss.str());                                         \
        }                                                                                          \
    } while (false)

#define EXPECT_FALSE(expr) EXPECT_TRUE(!(expr))

#define EXPECT_EQ(actual, expected)                                                                \
    do {                                                                                           \
        const auto& _a = (actual);                                                                 \
        const auto& _e = (expected);                                                               \
        if (!(_a == _e)) {                                                                         \
            std::ostringstream oss;                                                                \
            oss << __FILE__ << ':' << __LINE__ << " EXPECT_EQ(" #actual ", " #expected ") failed"; \
            throw ::gdpp::test::AssertionError(oss.str());                                         \
        }                                                                                          \
    } while (false)

#define EXPECT_NEAR(actual, expected, tol)                                                         \
    do {                                                                                           \
        const double _a = static_cast<double>(actual);                                             \
        const double _e = static_cast<double>(expected);                                           \
        const double _t = static_cast<double>(tol);                                                \
        if (std::fabs(_a - _e) > _t) {                                                             \
            std::ostringstream oss;                                                                \
            oss << __FILE__ << ':' << __LINE__ << " EXPECT_NEAR(" #actual ", " #expected           \
                << ", " #tol ") failed: got " << _a << " vs " << _e;                               \
            throw ::gdpp::test::AssertionError(oss.str());                                         \
        }                                                                                          \
    } while (false)
