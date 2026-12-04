#include "wasm_host/wasm_host_service.hpp"

#include <algorithm>
#include <atomic>
#include <fstream>
#include <utility>

#include "ark/core/crash_breadcrumb.hpp"
#include "wasm_host/wasm_module.hpp"

namespace ark::runtime {
namespace {

constexpr uint32_t kPagesPerMiB = 16;
std::atomic<uint32_t> reserved_memory_mib{0};

bool reserve_memory(uint32_t amount) {
    uint32_t used = reserved_memory_mib.load();
    while (amount <= IWasmHostPort::kMaxMemoryMiB - used) {
        if (reserved_memory_mib.compare_exchange_weak(used, used + amount)) return true;
    }
    return false;
}

} // namespace

struct WasmHostService::Instance {
    Instance(std::vector<uint8_t> bytes, std::string_view mod_id, uint32_t caps,
             const WasmImportBindings& bindings)
        : module(std::make_unique<WasmModule>(std::move(bytes))) {
        context.mod_id = mod_id;
        context.capabilities = caps;
        context.bindings = &bindings;
    }

    ~Instance() {
        module.reset();
        reserved_memory_mib.fetch_sub(memory_mib);
    }

    std::unique_ptr<WasmModule> module;
    WasmImportContext context;
    uint32_t memory_mib = 0;
    bool has_frame_callback = false;
};

WasmHostService::WasmHostService(uint32_t fuel, WasmImportBindings bindings)
    : bindings_(std::move(bindings)), fuel_(std::clamp(fuel, 1u, kMaxFuel)) {}

WasmHostService::~WasmHostService() = default;

bool WasmHostService::load(std::string_view mod_id, const std::filesystem::path& root,
                           std::string_view entry, uint32_t memory_mib, uint32_t capabilities,
                           std::string& error) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const auto base = fs::canonical(root, ec);
    if (ec) {
        error = "Cannot resolve WebAssembly mod directory";
        return false;
    }
    const auto file = fs::canonical(base / fs::path(entry), ec);
    const auto relative = file.lexically_relative(base);
    if (ec || relative.empty() || *relative.begin() == ".." ||
        file.extension() != ".wasm" || !fs::is_regular_file(file, ec)) {
        error = "wasm_entry must resolve to a .wasm file inside the mod directory";
        return false;
    }

    std::ifstream input(file, std::ios::binary | std::ios::ate);
    const auto size = input.tellg();
    if (size <= 0 || size > static_cast<std::streamoff>(kMaxBinaryBytes)) {
        error = "WebAssembly file is empty, unreadable, or larger than 4 MiB";
        return false;
    }
    input.seekg(0);
    std::vector<uint8_t> bytes(static_cast<size_t>(size));
    if (!input.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size))) {
        error = "Cannot read WebAssembly file";
        return false;
    }
    return load_bytes(mod_id, std::move(bytes), memory_mib, error, capabilities);
}

bool WasmHostService::load_bytes(std::string_view mod_id, std::vector<uint8_t> bytes,
                                 uint32_t memory_mib, std::string& error, uint32_t capabilities) {
    error.clear();
    if (mod_id.empty() || bytes.size() > kMaxBinaryBytes ||
        memory_mib == 0 || memory_mib > kMaxMemoryMiB) {
        error = "Invalid WebAssembly module id, size, or memory limit";
        return false;
    }

    std::scoped_lock lock(mutex_);
    if (instances_.contains(mod_id)) {
        error = "WebAssembly module already loaded";
        return false;
    }

    auto instance = std::make_unique<Instance>(std::move(bytes), mod_id, capabilities, bindings_);
    if (!reserve_memory(memory_mib)) {
        error = "Global WebAssembly linear memory budget exhausted";
        return false;
    }
    instance->memory_mib = memory_mib;

    core::CrashBreadcrumb::Scope breadcrumb(mod_id, "wasm.init");
    instance->context.begin({});
    if (!instance->module->instantiate(memory_mib * kPagesPerMiB, instance->context, error) ||
        !instance->module->initialize(fuel_, error)) return false;
    instance->has_frame_callback = instance->module->has_export("ark_frame");

    instances_.emplace(std::string(mod_id), std::move(instance));
    return true;
}

void WasmHostService::unload(std::string_view mod_id) {
    std::scoped_lock lock(mutex_);
    instances_.erase(std::string(mod_id));
}

bool WasmHostService::call_i32(std::string_view mod_id, std::string_view name,
                               std::span<const uint32_t> args, uint32_t& result,
                               bool& trapped, std::string& error) {
    std::string output;
    return exchange(mod_id, name, {}, args, result, output, trapped, error);
}

bool WasmHostService::exchange(std::string_view mod_id, std::string_view name, std::string_view input,
                               std::span<const uint32_t> args, uint32_t& result, std::string& output,
                               bool& trapped, std::string& error) {
    error.clear();
    output.clear();
    trapped = false;
    if (input.size() > WasmImportContext::kMaxExchangeBytes || name.empty() || name.size() > 128 ||
        name.find('\0') != std::string_view::npos || name == "ark_init") {
        error = "Invalid WebAssembly export name or binary payload";
        return false;
    }
    bool ok = false;
    {
        std::scoped_lock lock(mutex_);
        const auto instance = instances_.find(mod_id);
        if (instance == instances_.end()) {
            error = "WebAssembly module unavailable";
            return false;
        }
        auto& context = instance->second->context;
        context.begin(input);
        core::CrashBreadcrumb::Scope breadcrumb(mod_id, "wasm.callback");
        ok = instance->second->module->call_i32(name, args, fuel_, result, trapped, error);
        context.input = {};
        if (ok) output.swap(context.output);
    }
    if (trapped && bindings_.on_trap) bindings_.on_trap(mod_id, error);
    return ok;
}

void WasmHostService::dispatch_frame(uint32_t delta_us) {
    std::vector<std::string> ids;
    {
        std::scoped_lock lock(mutex_);
        for (const auto& [id, instance] : instances_) {
            if (instance->has_frame_callback) ids.push_back(id);
        }
    }

    for (const auto& id : ids) {
        uint32_t result = 0;
        bool trapped = false;
        std::string error;
        if (!call_i32(id, "ark_frame", std::span(&delta_us, 1), result, trapped, error) && !trapped) {
            {
                std::scoped_lock lock(mutex_);
                const auto instance = instances_.find(id);
                if (instance != instances_.end()) instance->second->has_frame_callback = false;
            }
            if (bindings_.on_trap) bindings_.on_trap(id, error);
        }
    }
}

} // namespace ark::runtime
