#pragma once

#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <vector>

#include "wasm_host/wasm_host_port.hpp"
#include "wasm_host/wasm_import_context.hpp"

namespace ark::runtime {

class WasmHostService final : public IWasmHostPort {
public:
    explicit WasmHostService(uint32_t fuel = kDefaultFuel, WasmImportBindings bindings = {});
    ~WasmHostService() override;

    bool load(std::string_view mod_id, const std::filesystem::path& root,
              std::string_view entry, uint32_t memory_mib, uint32_t capabilities, std::string& error) override;
    bool load_bytes(std::string_view mod_id, std::vector<uint8_t> bytes,
                    uint32_t memory_mib, std::string& error, uint32_t capabilities = 0);
    void unload(std::string_view mod_id) override;
    [[nodiscard]] bool calls_drained() const;
    bool call_i32(std::string_view mod_id, std::string_view name,
                  std::span<const uint32_t> args, uint32_t& result,
                  bool& trapped, std::string& error);
    bool exchange(std::string_view mod_id, std::string_view name, std::string_view input,
                  std::span<const uint32_t> args, uint32_t& result, std::string& output,
                  bool& trapped, std::string& error);
    void dispatch_frame(uint32_t delta_us);

private:
    struct Instance;
    bool exchange_instance(Instance& instance, std::string_view name, std::string_view input,
                           std::span<const uint32_t> args, uint32_t& result, std::string& output,
                           bool& trapped, std::string& error, bool frame = false);
    mutable std::mutex mutex_;
    std::atomic<size_t> borrows_{0};
    std::shared_ptr<std::atomic<uint32_t>> reserved_memory_mib_{std::make_shared<std::atomic<uint32_t>>(0)};
    WasmImportBindings bindings_;
    std::map<std::string, std::shared_ptr<Instance>, std::less<>> instances_;
    uint32_t fuel_;
};

} // namespace ark::runtime
