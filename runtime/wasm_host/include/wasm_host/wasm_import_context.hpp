#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>

#include "ark/core/activation.hpp"
#include "wasm_host/generated/wasm_import_id.generated.hpp"

namespace ark::runtime {

struct WasmImportArguments {
    std::array<uint64_t, 6> scalar{};
    std::array<std::span<uint8_t>, 3> buffer{};
};

struct WasmImportBindings {
    using Handler = std::function<uint64_t(WasmImport, std::string_view, const WasmImportArguments&)>;
    Handler handle;
    std::function<bool()> on_main_thread;
    std::function<bool(std::string_view)> allow_offline;
    std::function<void(std::string_view, std::string_view)> on_trap;
};

struct WasmImportContext {
    static constexpr uint32_t kMaxExchangeBytes = 1024u * 1024u;

    std::string mod_id;
    core::OwnerToken owner;
    const WasmImportBindings* bindings = nullptr;
    std::string_view input;
    std::string output;
    uint32_t remaining_calls = 0;
    uint64_t remaining_bytes = 0;

    void begin(std::string_view payload);
    bool permits(uint32_t capability, bool offline, bool main_thread) const noexcept;
    uint64_t invoke(WasmImport operation, const WasmImportArguments& args, uint64_t error) noexcept;
};

} // namespace ark::runtime
