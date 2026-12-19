#include "host/wasm_host_imports.hpp"

#include "host/host_registrations.hpp"
#include "mod_discovery/hot_reload_manager.hpp"
#include "sandbox_service/isolation_port.hpp"
#include "wasm_host/wasm_host_service.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>

#include "ark/core/vfs.hpp"
#include "host/capability_graph.hpp"
#include "chart_service/aff_document.hpp"
#include "data/zip_archive.hpp"
#include "generated/reflection_descriptors.generated.hpp"
#include "storage_service/mod_storage_port.hpp"
#include "ui_service/ui_bridge_port.hpp"
#include "ui_service/layout_engine.hpp"
#include "ui_service/ui_tree_port.hpp"

namespace ark::runtime {
namespace {

constexpr auto kInvalid = static_cast<uint64_t>(-2);
constexpr auto kUnavailable = static_cast<uint64_t>(-3);

std::string_view text(std::span<const uint8_t> bytes) {
    if (bytes.empty()) return {};
    return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}

size_t copy_output(std::span<uint8_t> output, std::string_view source) {
    if (!source.empty() && output.size() >= source.size()) {
        std::memcpy(output.data(), source.data(), source.size());
    }
    return source.size();
}

uint64_t set_draw_vertices(IUiBridgePort& ui, ArkNodeHandle node, std::span<const uint8_t> bytes) {
    if (bytes.size() % (3 * sizeof(DrawVertex)) != 0) return kInvalid;
    std::vector<DrawVertex> vertices(bytes.size() / sizeof(DrawVertex));
    if (!bytes.empty()) std::memcpy(vertices.data(), bytes.data(), bytes.size());
    if (std::any_of(vertices.begin(), vertices.end(), [](const DrawVertex& v) {
            return !(std::isfinite(v.x) && std::isfinite(v.y) &&
                     std::isfinite(v.u) && std::isfinite(v.v));
        })) return kInvalid;
    return ui.draw_replace_triangles(node, vertices);
}

uint64_t handle_import(const WasmImportServices& services, WasmImport op, std::string_view mod_id,
                       const WasmImportArguments& args) {
    const auto first = text(args.buffer[0]);
    const auto node = static_cast<ArkNodeHandle>(args.scalar[0]);
    // Only service-backed imports query a capability. Local PCM, AFF and guest
    // buffer operations do not depend on native providers.
    const auto ready = [&](std::string_view name) {
        const auto view = services.capabilities ? services.capabilities->load() : nullptr;
        return view && view->has_capability(name);
    };
    auto* ui = services.ui;
    auto* tree = services.tree;
    switch (op) {
        case WasmImport::VfsExists: {
            auto* vfs = services.vfs;
            if (!vfs || !SecureZipExtractor::is_safe_relative_entry_path(first)) return 0;
            const auto resolved = vfs->resolve(std::string(mod_id) + "/" + std::string(first));
            const auto& owner = core::current_owner();
            return owner && owner->active() && resolved && resolved->owner_mod_id == mod_id &&
                   resolved->instance_id == owner->instance_id;
        }
        case WasmImport::UiGetById:
            return tree && ready("ui_tree") ? tree->get_by_id(first) : 0;
        case WasmImport::LayoutUpdate: {
            auto* layout = services.layout;
            return ui && layout && ready("ui_layout") && ui->is_owned_by_mod(node, mod_id) &&
                   layout->update_layout(node);
        }
        case WasmImport::NodeFieldSetI32:
        case WasmImport::NodeFieldGetI32: {
            if (!tree || !ready("ui_tree")) return kUnavailable;
            if (first.empty() || first.find('\0') != std::string_view::npos) return kInvalid;
            if (op == WasmImport::NodeFieldGetI32 && args.buffer[1].size() != sizeof(uint32_t)) return kInvalid;
            const std::string key = "wasm.i32:" + std::string(first);
            auto* field = tree->get_or_create_field(node, mod_id, key, sizeof(uint32_t), alignof(uint32_t),
                                                    nullptr, nullptr, nullptr);
            if (!field) return kUnavailable;
            if (op == WasmImport::NodeFieldSetI32) {
                const auto value = static_cast<uint32_t>(args.scalar[1]);
                std::memcpy(field, &value, sizeof(value));
            } else {
                std::memcpy(args.buffer[1].data(), field, sizeof(uint32_t));
            }
            return 1;
        }
        case WasmImport::DrawCreate:
            return ui && ready("ui") ? ui->create_draw_node(mod_id, node, 0) : 0;
        case WasmImport::DrawReplaceTriangles:
            return ui && ready("ui") && ui->is_owned_by_mod(node, mod_id)
                ? set_draw_vertices(*ui, node, args.buffer[0]) : kUnavailable;
        case WasmImport::AudioReady:
            return ready("audio_control");
        case WasmImport::AudioPcmGain: {
            const auto bytes = args.buffer[0];
            const auto gain = std::bit_cast<float>(static_cast<uint32_t>(args.scalar[0]));
            if (!std::isfinite(gain) || gain < 0.0f || gain > 16.0f ||
                bytes.size() % sizeof(float) != 0) return kInvalid;
            for (size_t offset = 0; offset < bytes.size(); offset += sizeof(float)) {
                float sample;
                std::memcpy(&sample, bytes.data() + offset, sizeof(sample));
                sample = std::isfinite(sample) ? std::clamp(sample * gain, -1.0f, 1.0f) : 0.0f;
                std::memcpy(bytes.data() + offset, &sample, sizeof(sample));
            }
            return 1;
        }
        case WasmImport::ChartNormalizeAff: {
            std::vector<std::string> warnings;
            const auto document = AffDocument::parse(first, &warnings);
            if (!warnings.empty()) return kInvalid;
            return copy_output(args.buffer[1], document.serialize());
        }
        case WasmImport::StorageGet:
        case WasmImport::StorageSet: {
            auto* storage = services.storage;
            if (!storage || !ready("storage") || !is_valid_storage_key(first)) return kUnavailable;
            if (op == WasmImport::StorageSet) {
                return storage->set_string(mod_id, first, text(args.buffer[1]));
            }
            const auto value = storage->get_string(mod_id, first);
            return value ? copy_output(args.buffer[1], *value) : kUnavailable;
        }
        case WasmImport::ReflectHasClass:
            return std::any_of(bindings::reflection::kClasses.begin(),
                               bindings::reflection::kClasses.end(), [first](const auto& cls) {
                return cls.name == first || cls.rtti == first;
            });
        case WasmImport::DispatchRead:
        case WasmImport::DispatchWrite:
            return kUnavailable;
    }
    return kUnavailable;
}

} // namespace

WasmImportBindings::Handler make_wasm_domain_handler(WasmImportServices services) {
    return [services](WasmImport operation, std::string_view owner, const WasmImportArguments& args) {
        return handle_import(services, operation, owner, args);
    };
}

WasmEnvironment::WasmEnvironment(ServiceLocator& services, WasmImportServices imports,
                                 MainThreadDispatcher& main_thread, ISandboxIsolationPort* isolation,
                                 core::IBinaryImage& image, CrashGuard& guard)
    : services_(services) {
    WasmImportBindings bindings;
    bindings.handle = make_wasm_domain_handler(imports);
    bindings.on_main_thread = [&main_thread] { return main_thread.is_main_thread(); };
    bindings.allow_offline = [isolation, &image](std::string_view owner) {
        return isolation && isolation->enforce_offline_reflect_guard(
            owner, "wasm.reflect", image.supports_native_game_abi());
    };
    bindings.on_trap = [this, &main_thread, &guard](std::string_view owner, std::string_view message) {
        const auto token = core::current_owner();
        if (!token || !token->active() || token->mod_id != owner || token->backend != core::Backend::Wasm) return;
        (void)main_thread.post([weak = manager_, &main_thread, &guard, token, error = std::string(message)] {
            if (const auto manager = weak.lock(); main_thread.accepting() && manager && token->active() &&
                manager->activation_owner(token->mod_id, core::Backend::Wasm) == token &&
                guard.record_mod_error(token->mod_id, error, false)) {
                manager->rollback_and_quarantine(token->mod_id, error);
            }
        }, owner);
    };
    wasm_ = std::make_unique<WasmHostService>(WasmHostService::kDefaultFuel, std::move(bindings));
    services_.provide(wasm_.get());
}

WasmEnvironment::~WasmEnvironment() {
    services_.provide<WasmHostService>(nullptr);
}

} // namespace ark::runtime
