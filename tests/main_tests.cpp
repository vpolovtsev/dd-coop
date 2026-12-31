#include "test_golden.hpp"
#include "test_harness.hpp"

#include <filesystem>
#include <iostream>
#include <string_view>

int main(int argc, char** argv) {
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--emit-golden") {
            if (i + 1 >= argc) {
                std::cerr << "Missing path for --emit-golden\n";
                return 2;
            }
            return ddcoop::test::emitGoldenFile(std::filesystem::path(argv[++i]));
        }
        if (arg == "--verify-golden") {
            if (i + 1 >= argc) {
                std::cerr << "Missing path for --verify-golden\n";
                return 2;
            }
            return ddcoop::test::verifyGoldenFile(std::filesystem::path(argv[++i]));
        }
        std::cerr << "Unknown argument: " << arg << "\n";
        return 2;
    }

    const auto& tests = ddcoop::test::registry();
    std::cout << "Running " << tests.size() << " dd_coop unit test suites...\n";
    for (const auto& tc : tests) {
        const int beforeFails = ddcoop::test::failureCount();
        tc.fn();
        const int delta = ddcoop::test::failureCount() - beforeFails;
        std::cout << (delta == 0 ? "  [PASS] " : "  [FAIL] ") << tc.name << "\n";
    }

    std::cout << "Summary: " << tests.size() << " test suites, "
              << ddcoop::test::assertionCount() << " assertions, "
              << ddcoop::test::failureCount() << " failures.\n";
    return ddcoop::test::failureCount() == 0 ? 0 : 1;
}
