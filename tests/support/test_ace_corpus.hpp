#pragma once

#include <cstdlib>
#include <filesystem>

namespace ark::tests {

// CTest runs from the repository root. Keep legacy checkouts working while
// allowing an explicit corpus path and a sibling of the source directory.
inline std::filesystem::path ace_corpus_root() {
#ifdef _MSC_VER
    wchar_t* env = nullptr;
    size_t len = 0;
    if (_wdupenv_s(&env, &len, L"ARK_ACE_TEST_ROOT") == 0 && env) {
        const std::filesystem::path configured(env);
        std::free(env);
        if (!configured.empty()) return configured;
    }
#else
    if (const char* env = std::getenv("ARK_ACE_TEST_ROOT"); env && *env) return env;
#endif
    const std::filesystem::path sibling("../Ace-Test");
    return std::filesystem::is_directory(sibling) ? sibling : std::filesystem::path("D:/WorkingTable/arcaea/Ace-Test");
}

} // namespace ark::tests
