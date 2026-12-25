#include <array>
#include <memory>
#include <utility>
#include <string>
#include <vector>

#include "ark/core/crypto.hpp"
#include "ark/core/vfs.hpp"
#include "host/capability_graph.hpp"
#include "host/wasm_host_imports.hpp"
#include "registry_service/registry_service.hpp"
#include "storage_service/mod_storage_service.hpp"
#include "mod_discovery/hot_reload_manager.hpp"
#include "mod_discovery/mod_scanner.hpp"
#include "script_host/bindings/lua_bindings.hpp"
#include "script_host/lua_script_host.hpp"
#include "support/test_assert.hpp"
#include "support/test_files.hpp"
#include "wasm_host/wasm_host_service.hpp"

namespace {

using ark::runtime::IWasmHostPort;
using ark::tests::files::ScopedTempDir;
using ark::runtime::ModScanner;
using ark::runtime::WasmHostService;

const std::vector<uint8_t> wasm_header{0, 'a', 's', 'm', 1, 0, 0, 0};

std::vector<uint8_t> export_function(bool init, std::initializer_list<uint8_t> body) {
    auto bytes = wasm_header;
    bytes.insert(bytes.end(), {1, 5, 1, 0x60, 0, 1, 0x7f, 3, 2, 1, 0});
    if (init) {
        bytes[9] = 4;
        bytes[13] = 0;
        bytes.erase(bytes.begin() + 14);
        bytes.insert(bytes.end(), {7, 12, 1, 8, 'a', 'r', 'k', '_', 'i', 'n', 'i', 't', 0, 0});
    } else {
        bytes.insert(bytes.end(), {7, 7, 1, 3, 'r', 'u', 'n', 0, 0});
    }
    bytes.insert(bytes.end(), {10, static_cast<uint8_t>(body.size() + 3),
                              1, static_cast<uint8_t>(body.size() + 1), 0});
    bytes.insert(bytes.end(), body);
    return bytes;
}

void test_wasm_fuel_and_traps() {
    WasmHostService host(1000);
    std::string error;
    uint32_t value = 0;
    bool trapped = false;
    ARK_CHECK(host.load_bytes("good", export_function(false, {0x41, 42, 0x0b}), 1, error));
    ARK_CHECK(host.call_i32("good", "run", {}, value, trapped, error));
    ARK_EXPECT(value == 42);
    ARK_CHECK(host.load_bytes("trap", export_function(false, {0x00, 0x0b}), 1, error));
    ARK_EXPECT(!host.call_i32("trap", "run", {}, value, trapped, error) && trapped);
    ARK_EXPECT(error.find("unreachable") != std::string::npos);

    // loop { br 0 }; unreachable
    ARK_CHECK(host.load_bytes("loop", export_function(false, {0x03, 0x40, 0x0c, 0, 0x0b, 0, 0x0b}),
                              1, error));
    ARK_EXPECT(!host.call_i32("loop", "run", {}, value, trapped, error) && trapped);
    ARK_EXPECT(error.find("instruction limit") != std::string::npos);
    ARK_EXPECT(!host.load_bytes("init", export_function(true, {0x03, 0x40, 0x0c, 0, 0x0b, 0x0b}),
                                1, error));
    ARK_EXPECT(error.find("instruction limit") != std::string::npos);
    ARK_EXPECT(host.call_i32("good", "run", {}, value, trapped, error));
}

std::vector<uint8_t> import_module(std::string_view import_name, bool out_of_bounds = false,
                                   std::initializer_list<uint8_t> body = {}) {
    auto bytes = wasm_header;
    // (i32, i32) -> i32 import and () -> i32 export.
    bytes.insert(bytes.end(), {1, 11, 2, 0x60, 2, 0x7f, 0x7f, 1, 0x7f, 0x60, 0, 1, 0x7f});
    bytes.insert(bytes.end(), {2, static_cast<uint8_t>(8 + import_name.size()), 1, 3, 'a', 'r', 'k',
                               static_cast<uint8_t>(import_name.size())});
    bytes.insert(bytes.end(), import_name.begin(), import_name.end());
    // Reserve a second page for the growth fixture.
    const uint8_t max_pages = body.size() ? 2 : 1;
    bytes.insert(bytes.end(), {0, 0, 3, 2, 1, 1, 5, 4, 1, 1, 1, max_pages, 7, 7, 1, 3, 'r', 'u', 'n', 0, 1});
    if (body.size()) {
        bytes.insert(bytes.end(), {10, static_cast<uint8_t>(body.size() + 4), 1,
                                   static_cast<uint8_t>(body.size() + 2), 0});
        bytes.insert(bytes.end(), body);
        bytes.push_back(0x0b);
    } else if (out_of_bounds) {
        bytes.insert(bytes.end(), {10, 12, 1, 10, 0, 0x41, 0xff, 0xff, 0x03, 0x41, 3, 0x10, 0, 0x0b});
    } else {
        bytes.insert(bytes.end(), {10, 10, 1, 8, 0, 0x41, 0, 0x41, 3, 0x10, 0, 0x0b});
    }
    bytes.insert(bytes.end(), {11, 9, 1, 0, 0x41, 0, 0x0b, 3, 'a', 0, 'b'});
    return bytes;
}

void test_wasm_reentrant_retirement() {
    using namespace ark::core;
    ark::runtime::WasmImportBindings imports;
    WasmHostService* service = nullptr;
    OwnerToken retired;
    bool nested_rejected = false, deferred = false, live_buffer = false;
    int cleanups = 0, traps = 0;
    imports.handle = [&](auto, std::string_view id, const auto& args) -> uint64_t {
        if (retired) return 0;
        retired = current_owner();
        if (!retired || !retired->track(&cleanups, 800, ResourceThread::Any, [&] { ++cleanups; })) return 0;
        {
            // An embedding callback can call the host again on this thread.
            OwnerScope host_scope({});
            uint32_t result = 0;
            bool trapped = false;
            std::string error;
            nested_rejected = !service->call_i32(id, "run", {}, result, trapped, error) && !trapped &&
                              error.find("busy") != std::string::npos;
        }
        service->unload(id);
        deferred = !retired->active() && !retired->drained() && !service->calls_drained() && cleanups == 0;
        const auto data = args.buffer[0];
        live_buffer = data.size() == 3 && data[0] == 'a' && data[1] == 0 && data[2] == 'b';
        return 1;
    };
    imports.on_trap = [&](auto, auto) { ++traps; };
    WasmHostService host(IWasmHostPort::kDefaultFuel, std::move(imports));
    service = &host;
    std::string error;
    ARK_CHECK(host.load_bytes("guest", import_module("vfs_exists"), 1, error, ARK_CAP_VFS_OVERLAY));
    uint32_t result = 77;
    bool trapped = false;
    ARK_CHECK(!host.call_i32("guest", "run", {}, result, trapped, error));
    ARK_CHECK(nested_rejected && deferred && live_buffer);
    ARK_CHECK(!trapped && traps == 0 && result == 77);
    ARK_CHECK(retired && retired->drained() && cleanups == 1 && host.calls_drained());
    ARK_CHECK(host.load_bytes("guest", export_function(false, {0x41, 42, 0x0b}),
                              IWasmHostPort::kMaxMemoryMiB, error));
    ARK_CHECK(host.call_i32("guest", "run", {}, result, trapped, error) && result == 42);
}

void test_generated_wasm_imports() {
    ark::runtime::WasmImportBindings bindings;
    bool dispatched = false;
    bindings.handle = [&](auto operation, auto owner, const auto& args) -> uint64_t {
        dispatched = operation == ark::runtime::WasmImport::VfsExists && owner == "authorized" &&
            args.buffer[0].size() == 3;
        return dispatched;
    };
    WasmHostService host(IWasmHostPort::kDefaultFuel, std::move(bindings));
    std::string error;
    std::string output;
    uint32_t result = 0;
    bool trapped = false;

    using namespace ark::core;
    ModManifest manifest;
    manifest.id = "binary";
    manifest.wasm_memory_limit_mib = 1;
    const auto package = issue_owner(manifest, Backend::Package);
    const auto wasm_child = issue_owner(manifest, Backend::Wasm, 0, package);
    const auto lua_child = issue_owner(manifest, Backend::Lua, 0, package);
    {
        OwnerScope scope(wasm_child);
        ARK_CHECK(!host.load_bytes("binary", import_module("dispatch_write"), 2, error));
        ARK_CHECK(!host.load_bytes("binary", import_module("dispatch_write"), 1, error, ARK_CAP_VFS_OVERLAY));
        ARK_CHECK(host.load_bytes("binary", import_module("dispatch_write"), 1, error));
    }
    ARK_CHECK(host.exchange("binary", "run", {}, {}, result, output, trapped, error));
    ARK_EXPECT(result == 3 && output == std::string("a\0b", 3));

    ARK_CHECK(host.load_bytes("oob", import_module("dispatch_write", true), 1, error));
    const bool oob_ran = host.exchange("oob", "run", {}, {}, result, output, trapped, error);
    ARK_EXPECT(output.empty());
    ARK_EXPECT((!oob_ran && trapped) || (oob_ran && static_cast<int32_t>(result) == -2));

    // WAMR sets an exception during range validation, before the import can return -2.
    const auto overflow = import_module("dispatch_write", false, {0x41, 0x7f, 0x41, 3, 0x10, 0});
    ARK_CHECK(host.load_bytes("overflow", overflow, 1, error));
    ARK_CHECK(!host.exchange("overflow", "run", {}, {}, result, output, trapped, error));
    ARK_CHECK(trapped && !error.empty() && output.empty());
    host.unload("overflow");

    auto write = [&](const char* id, std::initializer_list<uint8_t> body) {
        auto module = import_module("dispatch_write", false, body);
        ARK_CHECK(host.load_bytes(id, std::move(module), 1, error));
        ARK_CHECK(host.exchange(id, "run", {}, {}, result, output, trapped, error));
        host.unload(id);
    };
    write("empty", {0x41, 0, 0x41, 0, 0x10, 0});
    ARK_CHECK(result == 0 && output.empty());
    // memory.grow(1), drop previous size, read from the new page at 65536.
    write("grow", {0x41, 1, 0x40, 0, 0x1a, 0x41, 0x80, 0x80, 4, 0x41, 3, 0x10, 0});
    ARK_CHECK(result == 3 && output == std::string(3, '\0'));

    ARK_CHECK(host.load_bytes("denied", import_module("vfs_exists"), 1, error));
    ARK_CHECK(host.call_i32("denied", "run", {}, result, trapped, error));
    ARK_EXPECT(static_cast<int32_t>(result) == -1 && !dispatched);
    ARK_CHECK(host.load_bytes("authorized", import_module("vfs_exists"), 1, error, ARK_CAP_VFS_OVERLAY));
    ARK_CHECK(host.call_i32("authorized", "run", {}, result, trapped, error));
    ARK_EXPECT(result == 1 && dispatched);
    ARK_EXPECT(!host.load_bytes("unlinked", import_module("unknown"), 1, error));

    ark::runtime::LuaScriptHost lua;
    lua.services().provide(&host);
    ark::runtime::lua_bind::register_wasm(lua);
    // A separate activation with the same name has no authority over this child.
    ARK_CHECK(lua.execute_script("binary", 0, R"(
        local count, err = ark.wasm.call("run")
        assert(count == nil and type(err) == "string")
    )", &error));
    lua.remove_callbacks_for_mod("binary");
    {
        OwnerScope scope(lua_child);
        host.unload("binary");
        ARK_CHECK(lua.execute_script("binary", 0, R"(
            assert(not pcall(ark.wasm.call, "run", "", 4294967296))
            assert(not pcall(ark.wasm.call, "run", "", -2147483649))
            assert(not pcall(ark.wasm.call, "run", "", 1.5))
            local count, payload = ark.wasm.call("run")
            assert(count == 3 and #payload == 3 and payload:byte(2) == 0)
        )", &error));
        ARK_CHECK(current_owner() == lua_child);
    }
    ARK_CHECK(lua.execute_script("other", 0, R"(
        local count, err = ark.wasm.call("run")
        assert(count == nil and type(err) == "string")
    )", &error));
    host.unload("binary");
    ARK_CHECK(!wasm_child->active() && lua_child->active());
    ARK_CHECK(host.load_bytes("binary", import_module("dispatch_write"), 1, error));
    {
        OwnerScope stale(wasm_child);
        host.unload("binary");
    }
    ARK_CHECK(host.exchange("binary", "run", {}, {}, result, output, trapped, error));
    ARK_CHECK(lua.execute_script("binary", 0, R"(
        local count = ark.wasm.call("run")
        assert(count == nil)
    )", &error));

}

void test_wasm_package_mount_and_live_grant() {
    using namespace ark::core;
    using namespace ark::runtime;
    VirtualFileSystem vfs;
    WasmImportBindings imports;
    imports.handle = make_wasm_domain_handler({.vfs = &vfs});
    WasmHostService host(IWasmHostPort::kDefaultFuel, std::move(imports));
    ModManifest manifest;
    manifest.id = "guest";
    manifest.wasm_memory_limit_mib = 1;
    manifest.capabilities = ARK_CAP_VFS_OVERLAY;
    const auto package = issue_owner(manifest, Backend::Package);
    const auto guest = issue_owner(manifest, Backend::Wasm, 0, package);
    const auto replacement = issue_owner(manifest, Backend::Package);
    std::string error;
    {
        OwnerScope scope(guest);
        ARK_CHECK(!host.load_bytes(manifest.id, import_module("vfs_exists"), 1, error, ARK_CAP_NONE));
        auto bytes = import_module("vfs_exists");
        bytes[bytes.size() - 2] = 'b'; // guest path "abb"
        ARK_CHECK(host.load_bytes(manifest.id, std::move(bytes), 1, error, manifest.capabilities));
    }
    auto expect = [&](int32_t expected) {
        uint32_t result = 0;
        bool trapped = false;
        ARK_CHECK(host.call_i32(manifest.id, "run", {}, result, trapped, error));
        ARK_CHECK(!trapped && static_cast<int32_t>(result) == expected);
    };
    ARK_CHECK(vfs.mount_file(manifest.id, 0, "guest/abb", "host"));
    expect(0);
    {
        OwnerScope scope(package);
        ARK_CHECK(vfs.mount_file(manifest.id, 1, "guest/abb", "own"));
    }
    expect(1);
    {
        OwnerScope scope(replacement);
        ARK_CHECK(vfs.mount_file(manifest.id, 2, "guest/abb", "other"));
    }
    expect(0);
    replacement->revoke();
    expect(1);
    guest->capabilities.store(0);
    expect(-1);
    package->revoke();
}

void test_wasm_capability_publication() {
    using namespace ark::runtime;

    // The same two live instances retain their grants while the provider changes.
    auto audio_bytes = wasm_header;
    audio_bytes.insert(audio_bytes.end(), {
        1, 5, 1, 0x60, 0, 1, 0x7f,
        2, 19, 1, 3, 'a', 'r', 'k', 11, 'a', 'u', 'd', 'i', 'o', '_', 'r', 'e', 'a', 'd', 'y', 0, 0,
        3, 2, 1, 0, 5, 4, 1, 1, 1, 1, 7, 7, 1, 3, 'r', 'u', 'n', 0, 1,
        10, 6, 1, 4, 0, 0x10, 0, 0x0b,
    });
    // run() calls ark.storage_set("k", "v") using guest linear memory.
    auto storage_bytes = wasm_header;
    storage_bytes.insert(storage_bytes.end(), {
        1, 13, 2, 0x60, 4, 0x7f, 0x7f, 0x7f, 0x7f, 1, 0x7f, 0x60, 0, 1, 0x7f,
        2, 19, 1, 3, 'a', 'r', 'k', 11, 's', 't', 'o', 'r', 'a', 'g', 'e', '_', 's', 'e', 't', 0, 0,
        3, 2, 1, 1, 5, 4, 1, 1, 1, 1, 7, 7, 1, 3, 'r', 'u', 'n', 0, 1,
        10, 14, 1, 12, 0, 0x41, 0, 0x41, 1, 0x41, 1, 0x41, 1, 0x10, 0, 0x0b,
        11, 8, 1, 0, 0x41, 0, 0x0b, 2, 'k', 'v',
    });

    auto snapshot = std::make_shared<CapabilitySnapshot>();
    RegistryService registry;
    registry.bind_capability_snapshot(snapshot);
    ScopedTempDir root("ark_wasm_caps");
    ModStorageService storage(root.path().string());
    bool main_thread = true;
    WasmImportBindings imports;
    imports.handle = make_wasm_domain_handler({.storage = &storage, .capabilities = snapshot.get()});
    imports.on_main_thread = [&] { return main_thread; };
    WasmHostService host(IWasmHostPort::kDefaultFuel, std::move(imports));
    std::string error;
    ARK_CHECK(host.load_bytes("audio.granted", audio_bytes, 1, error, ARK_CAP_AUDIO_CONTROL));
    ARK_CHECK(host.load_bytes("audio.denied", audio_bytes, 1, error));
    ARK_CHECK(host.load_bytes("storage.owner", storage_bytes, 1, error));
    auto run = [&](const char* id, int32_t expected) {
        bool trapped = false;
        uint32_t value = 0;
        ARK_CHECK(host.call_i32(id, "run", {}, value, trapped, error));
        ARK_CHECK(!trapped && static_cast<int32_t>(value) == expected);
    };

    CapabilityGraph graph;
    graph.modules.resize(2);
    auto& audio = graph.modules[0];
    audio.module_id = "audio";
    audio.stage = ModuleStage::WaitingForGl;
    auto& control = audio.capability_statuses.emplace_back();
    control.capability = "audio_control";
    control.active = true;
    auto& store = graph.modules[1];
    store.module_id = "storage";
    auto& kv = store.capability_statuses.emplace_back();
    kv.capability = "storage";
    snapshot->submit_modules(graph);
    ARK_CHECK(!registry.has_host_capability("audio_control"));
    run("audio.granted", 0);
    run("storage.owner", -3);
    ARK_CHECK(!storage.get_string("storage.owner", "k"));

    audio.stage = ModuleStage::GlReady;
    kv.active = true;
    snapshot->submit_modules(graph);
    ARK_CHECK(registry.has_host_capability("audio_control"));
    run("audio.granted", 1);
    run("audio.denied", -1);
    main_thread = false;
    run("audio.granted", -1);
    main_thread = true;
    run("storage.owner", 1);
    ARK_CHECK(storage.get_string("storage.owner", "k") == "v");
    ARK_CHECK(!storage.get_string("audio.granted", "k"));

    control.active = false;
    snapshot->submit_modules(graph);
    ARK_CHECK(!registry.has_host_capability("audio_control") && registry.has_host_capability("storage"));
    run("audio.granted", 0);
    run("storage.owner", 1);
    snapshot->stop();
    run("storage.owner", -3);
    ARK_CHECK(storage.get_string("storage.owner", "k") == "v");
}

void test_wasm_memory_budget_and_manifest() {
    WasmHostService host;
    std::string error;
    auto oversized = wasm_header;
    oversized.insert(oversized.end(), {5, 3, 1, 0, 17});
    ARK_EXPECT(!host.load_bytes("oversized", oversized, 1, error));
    ARK_EXPECT(error.find("linear memory limit") != std::string::npos);

    // Crafted 31-byte Type-section OOM bomb declaring ~245M types inside a 5-byte section.
    const std::vector<uint8_t> oom_bomb{
        0, 'a', 's', 'm', 1, 0, 0, 0, 1, 5, 0xff, 0x9f, 0xfd, 0xf4, 0,
        7, 7, 1, 3, 'r', 'u', 'n', 0, 0, 10, 5, 1, 3, 0, 0, 0x0b};
    ARK_EXPECT(!host.load_bytes("oom_bomb", oom_bomb, 1, error));
    ARK_EXPECT(!error.empty());

    ARK_CHECK(host.load_bytes("exclusive", wasm_header, IWasmHostPort::kMaxMemoryMiB, error));
    ARK_EXPECT(!host.load_bytes("overflow", wasm_header, 1, error));
    host.unload("exclusive");
    ARK_CHECK(host.load_bytes("overflow", wasm_header, 1, error));

    auto good = ModScanner::parse_manifest_json(
        R"({"id":"wasm.test","wasm_entry":"bin/calc.wasm","wasm_memory_limit_mb":2})", "fixture", &error);
    ARK_CHECK(good.has_value());
    ARK_EXPECT(good->manifest.wasm_memory_limit_mib == 2);
    for (const auto* path : {"../calc.wasm", "/calc.wasm", "a/../calc.wasm", "calc.bin"}) {
        const std::string manifest = std::string(R"({"id":"wasm.test","wasm_entry":")") + path + R"("})";
        ARK_EXPECT(!ModScanner::parse_manifest_json(manifest, "fixture", &error));
    }
}


void test_wasm_dev_transaction() {
    using ark::runtime::HotReloadConfig;
    using ark::runtime::HotReloadManager;
    using namespace ark::core;

    ScopedTempDir root("ark_wasm_sync");
    const auto dir = root / "mods" / "sync.wasm";
    ark::tests::files::write_text_file(dir / "mod.json", R"({"id":"sync.wasm","version":"0.1.0","wasm_entry":"mod.wasm"})");
    const auto original = export_function(false, {0x41, 42, 0x0b});
    ark::tests::files::write_bytes_file(dir / "mod.wasm", original.data(), original.size());

    WasmHostService wasm;
    HotReloadConfig config;
    config.base_files_dir = root.path().string();
    config.mods_root_dir = (root / "mods").string();
    config.wasm_host = &wasm;
    HotReloadManager manager(std::move(config));
    manager.load_initial_mods();
    uint32_t value = 0;
    bool trapped = false;
    std::string error;
    ARK_CHECK(wasm.call_i32("sync.wasm", "run", {}, value, trapped, error) && value == 42);

    const auto replacement = export_function(false, {0x41, 43, 0x0b});
    const auto delta = json::parse("[{\"path\":\"mod.wasm\",\"hex\":\"" +
                                   crypto::hex_encode(replacement.data(), replacement.size()) +
                                   "\"}]");
    ARK_CHECK(delta && delta->as_arr());
    const auto synced = manager.sync_dev_files("sync.wasm", *delta->as_arr());
    ARK_CHECK(synced.ok && synced.files_committed);
    ARK_EXPECT(wasm.call_i32("sync.wasm", "run", {}, value, trapped, error) && value == 43);

    const auto malformed = json::parse(R"([{"path":"mod.wasm","hex":"00010203"}])");
    ARK_CHECK(malformed && malformed->as_arr());
    const auto rejected = manager.sync_dev_files("sync.wasm", *malformed->as_arr());
    ARK_EXPECT(!rejected.ok && !rejected.files_committed);
    ARK_EXPECT(wasm.call_i32("sync.wasm", "run", {}, value, trapped, error) && value == 43);
}

void test_wasm_start_section_and_implicit_init_exports_rejected() {
    WasmHostService host(1000);
    std::string error;

    // 1. Module containing Section 8 (start section) MUST be rejected before instantiation.
    auto with_start = wasm_header;
    with_start.insert(with_start.end(), {
        1, 4, 1, 0x60, 0, 0,        // Type 0: () -> ()
        3, 2, 1, 0,                 // Func 0: type 0
        8, 1, 0,                    // Start section: func 0
        10, 4, 1, 2, 0, 0x0b        // Code: end
    });
    ARK_EXPECT(!host.load_bytes("has_start", with_start, 1, error));
    ARK_EXPECT(error.find("start") != std::string::npos);

    // 2. Modules exporting __post_instantiate / __wasm_call_ctors / _initialize MUST be rejected.
    for (std::string_view banned : {"__post_instantiate", "__wasm_call_ctors", "_initialize"}) {
        auto bytes = wasm_header;
        bytes.insert(bytes.end(), {
            1, 4, 1, 0x60, 0, 0,
            3, 2, 1, 0,
            7, static_cast<uint8_t>(4 + banned.size()), 1, static_cast<uint8_t>(banned.size())
        });
        bytes.insert(bytes.end(), banned.begin(), banned.end());
        bytes.insert(bytes.end(), {0, 0, 10, 4, 1, 2, 0, 0x0b});
        error.clear();
        ARK_EXPECT(!host.load_bytes("banned_exp", bytes, 1, error));
        ARK_EXPECT(!error.empty());
    }

    // 3. Independent WasmHostService instances maintain isolated linear memory pools
    //    (each reserves half of the global budget without interfering via a shared static counter).
    WasmHostService host_a;
    WasmHostService host_b;
    const uint32_t half_mib = std::max<uint32_t>(1u, IWasmHostPort::kMaxMemoryMiB / 2u);
    ARK_CHECK(host_a.load_bytes("a", wasm_header, half_mib, error));
    ARK_CHECK(host_b.load_bytes("b", wasm_header, half_mib, error));
    host_a.unload("a");
    host_b.unload("b");
}

} // namespace

ARK_REGISTER_TEST(wasm_host, test_wasm_start_section_and_implicit_init_exports_rejected);
ARK_REGISTER_TEST(wasm_host, test_wasm_fuel_and_traps);
ARK_REGISTER_TEST(wasm_host, test_wasm_reentrant_retirement);
ARK_REGISTER_TEST(wasm_host, test_generated_wasm_imports);
ARK_REGISTER_TEST(wasm_host, test_wasm_package_mount_and_live_grant);
ARK_REGISTER_TEST(wasm_host, test_wasm_capability_publication);
ARK_REGISTER_TEST(wasm_host, test_wasm_memory_budget_and_manifest);
ARK_REGISTER_TEST(wasm_host, test_wasm_dev_transaction);
