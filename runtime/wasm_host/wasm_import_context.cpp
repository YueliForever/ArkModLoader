#include "wasm_host/wasm_import_context.hpp"

#include <cstring>

namespace ark::runtime {
namespace {

constexpr auto kDenied = static_cast<uint64_t>(-1);
constexpr auto kUnavailable = static_cast<uint64_t>(-3);

} // namespace

void WasmImportContext::begin(std::string_view payload) {
    input = payload;
    output.clear();
    remaining_calls = 128;
    remaining_bytes = 4u * kMaxExchangeBytes;
}

bool WasmImportContext::permits(uint32_t capability, bool offline, bool main_thread) const noexcept {
    try {
        return owner && core::same_owner(owner) && owner->permits(capability) &&
            (!main_thread || (bindings && bindings->on_main_thread && bindings->on_main_thread())) &&
            (!offline || (bindings && bindings->allow_offline && bindings->allow_offline(mod_id)));
    } catch (...) {
        return false;
    }
}

uint64_t WasmImportContext::invoke(WasmImport operation, const WasmImportArguments& args,
                                   uint64_t error) noexcept {
    try {
        if (!owner || !core::same_owner(owner)) return kDenied;
        if (operation == WasmImport::DispatchRead) {
            const auto destination = args.buffer[0];
            if (!input.empty() && destination.size() >= input.size()) {
                std::memcpy(destination.data(), input.data(), input.size());
            }
            return input.size();
        }
        if (operation == WasmImport::DispatchWrite) {
            const auto source = args.buffer[0];
            if (source.empty()) output.clear();
            else output.assign(reinterpret_cast<const char*>(source.data()), source.size());
            return source.size();
        }
        if (bindings && bindings->handle) return bindings->handle(operation, mod_id, args);
        return error == kDenied ? kUnavailable : error;
    } catch (...) {
        return error;
    }
}

} // namespace ark::runtime
