#pragma once

#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace ark::tests {

inline constexpr int kTestSkipReturnCode = 77;

extern int g_tests_failed;
extern int g_tests_skipped;
extern int g_tests_partial_skips;
extern bool g_current_test_skipped;

/**
 * Returns true if environment variable `ARK_TESTS_REQUIRE_BASELINE_SO=1` is set,
 * turning any missing-`.so` skip into an explicit test failure.
 */
[[nodiscard]] bool baseline_so_required_by_env() noexcept;

/**
 * Locates clean baseline `libcocos2dcpp.so` across standard repo working directories.
 * Respects `ARK_BASELINE_SO_PATH`:
 *   - "NONE" / "none" / "0": forces missing-`.so` mode (lets CI/tests verify exit code 77).
 *   - any other non-empty path: uses that path if it exists on disk.
 */
[[nodiscard]] std::string find_baseline_so_path();

struct TestCaseRecord {
    std::string_view suite;
    std::string_view name;
    void (*fn)();
};

[[nodiscard]] inline std::vector<TestCaseRecord>& test_registry() {
    static std::vector<TestCaseRecord> registry;
    return registry;
}

struct TestRegistrar {
    TestRegistrar(std::string_view suite, std::string_view name, void (*fn)()) {
        test_registry().push_back(TestCaseRecord{suite, name, fn});
    }
};

} // namespace ark::tests

#define ARK_EXPECT(cond)                                                                      \
    do {                                                                                      \
        if (!(cond)) {                                                                        \
            std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << " (" << #cond << ")\n";  \
            ++::ark::tests::g_tests_failed;                                                   \
        }                                                                                     \
    } while (0)

#define ARK_CHECK(cond)                                                                       \
    do {                                                                                      \
        if (!(cond)) {                                                                        \
            std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << " (" << #cond << ")\n";  \
            ++::ark::tests::g_tests_failed;                                                   \
            return;                                                                           \
        }                                                                                     \
    } while (0)

#define ARK_SKIP(reason)                                                                      \
    do {                                                                                      \
        if (::ark::tests::baseline_so_required_by_env()) {                                    \
            std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__                             \
                      << " skip disallowed (ARK_TESTS_REQUIRE_BASELINE_SO=1): "               \
                      << (reason) << "\n";                                                    \
            ++::ark::tests::g_tests_failed;                                                   \
            return;                                                                           \
        }                                                                                     \
        ::ark::tests::g_current_test_skipped = true;                                          \
        std::cout << "  [SKIP] " << (reason) << "\n";                                         \
        return;                                                                               \
    } while (0)

#define ARK_NOTE_SKIPPED_BASELINE_SO(section_label)                                           \
    do {                                                                                      \
        if (::ark::tests::baseline_so_required_by_env()) {                                    \
            std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__                             \
                      << " baseline libcocos2dcpp.so required for " << (section_label)        \
                      << " (ARK_TESTS_REQUIRE_BASELINE_SO=1)\n";                              \
            ++::ark::tests::g_tests_failed;                                                   \
            return;                                                                           \
        }                                                                                     \
        ++::ark::tests::g_tests_partial_skips;                                                \
        std::cout << "  [SKIP-PARTIAL] " << (section_label)                                   \
                  << ": clean baseline libcocos2dcpp.so not present\n";                       \
    } while (0)

#define ARK_REGISTER_TEST(suite_name, fn_name)                                                \
    static const ::ark::tests::TestRegistrar ark_test_reg_##fn_name{                          \
        #suite_name, #fn_name, &(fn_name)}
