#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "wasm_export.h"
#include "wasm_host/wasm_import_context.hpp"

namespace ark::runtime {

class WasmModule {
public:
    explicit WasmModule(std::vector<uint8_t> bytes);
    ~WasmModule();

    WasmModule(const WasmModule&) = delete;
    WasmModule& operator=(const WasmModule&) = delete;

    bool instantiate(uint32_t max_pages, WasmImportContext& context, std::string& error);
    [[nodiscard]] bool has_export(const char* name) const;
    bool initialize(uint32_t fuel, std::string& error);
    bool call_i32(std::string_view name, std::span<const uint32_t> args, uint32_t fuel,
                  uint32_t& result, bool& trapped, std::string& error);

private:
    bool invoke(wasm_function_inst_t fn, uint32_t fuel, uint32_t argc,
                uint32_t* cells, std::string& error);

    std::vector<uint8_t> bytes_;
    wasm_module_t module_ = nullptr;
    wasm_module_inst_t instance_ = nullptr;
    wasm_exec_env_t exec_ = nullptr;
};

} // namespace ark::runtime
