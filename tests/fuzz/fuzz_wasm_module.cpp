#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "wasm_host/wasm_host_service.hpp"

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (size == 0 || size > ark::runtime::IWasmHostPort::kMaxBinaryBytes) return 0;
    ark::runtime::WasmHostService host(5000);
    std::string error;
    if (host.load_bytes("fuzz", std::vector<uint8_t>(data, data + size), 1, error)) {
        uint32_t result = 0;
        bool trapped = false;
        (void)host.call_i32("fuzz", "run", {}, result, trapped, error);
    }
    return 0;
}
