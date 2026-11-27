#pragma once

#include <filesystem>

#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "ark/core/hal.hpp"

namespace ark::tests {

class TempDirectoryStorage final : public core::IStorageProvider {
public:
    explicit TempDirectoryStorage(std::filesystem::path root) : root_(std::move(root)) {}
    std::string mods_root_dir() const override { return (root_ / "mods").generic_string(); }
    std::string cache_dir() const override { return (root_ / "cache").generic_string(); }
    std::string logs_dir() const override { return (root_ / "logs").generic_string(); }
    bool file_exists(std::string_view p) const override {
        std::error_code ec;
        return std::filesystem::is_regular_file(std::filesystem::path(p), ec);
    }

private:
    std::filesystem::path root_;
};

class MockStorage final : public ark::core::IStorageProvider {
public:
    std::unordered_set<std::string> existing_files;

    std::string mods_root_dir() const override { return "/mock/mods"; }
    std::string cache_dir() const override { return "/mock/cache"; }
    std::string logs_dir() const override { return "/mock/logs"; }
    bool file_exists(std::string_view host_path) const override {
        return existing_files.count(std::string(host_path)) > 0;
    }
};

class ConsoleLogger final : public ark::core::ILogger {
public:
    void log(ArkLogLevel /*level*/, std::string_view tag, std::string_view msg) override {
        std::cout << "  [" << tag << "] " << msg << "\n";
    }
};

class NullHookBackend final : public ark::core::IHookBackend {
public:
    bool supports_strategy(ark::core::HookStrategy s) const noexcept override {
        return s == ark::core::HookStrategy::ShadowVTable;
    }
    ark::core::HookHandle hook_vtable_slot(void**, void*) override { return {}; }
    bool unhook(const ark::core::HookHandle&) override { return false; }
};

class WritableVTableHookBackend final : public ark::core::IHookBackend {
public:
    bool supports_strategy(ark::core::HookStrategy s) const noexcept override {
        return s == ark::core::HookStrategy::VTableSlot || s == ark::core::HookStrategy::ShadowVTable;
    }

    ark::core::HookHandle hook_vtable_slot(void** slot, void* replacement) override {
        void* orig = *slot;
        *slot = replacement;
        const uint64_t id = next_id_++;
        recs_[id] = {slot, orig};
        return {id, ark::core::HookStrategy::VTableSlot, orig};
    }

    bool patch_vtable_slot_value(void** slot, void* new_fn) override {
        if (!slot) return false;
        *slot = new_fn;
        return true;
    }

    bool unhook(const ark::core::HookHandle& h) override {
        auto it = recs_.find(h.id);
        if (it == recs_.end()) return false;
        *(it->second.first) = it->second.second;
        recs_.erase(it);
        return true;
    }

private:
    uint64_t next_id_ = 1;
    std::unordered_map<uint64_t, std::pair<void**, void*>> recs_;
};

class DummyBinaryImage final : public ark::core::IBinaryImage {
public:
    std::string image_name() const override { return "dummy"; }
    std::string build_id() const override { return "dummy"; }
    uintptr_t base_address() const override { return 0; }
    std::optional<ark::core::SectionView> text_section() const override { return std::nullopt; }
    std::optional<ark::core::SectionView> rodata_section() const override { return std::nullopt; }
    std::optional<ark::core::SectionView> relro_section() const override { return std::nullopt; }
    void* find_exported_symbol(std::string_view) const override { return nullptr; }
    std::optional<uintptr_t> read_relro_pointer(uintptr_t) const override { return std::nullopt; }
};

} // namespace ark::tests
