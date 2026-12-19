#include "support/test_assert.hpp"
#include "support/test_host_fixtures.hpp"
#include "support/test_lua_host.hpp"
#include "support/test_nodes.hpp"

#include <memory>
#include <string>
#include <vector>

#include "ark/core/loader.hpp"
#include "ark/core/shadow_vtable_manager.hpp"
#include "ark_sdk.hpp"
#include "host/typed_event_bus.hpp"
#include "script_host/bindings/lua_bind_common.hpp"

namespace ark::tests {
namespace {

struct PolyNode {
    virtual ~PolyNode() = default;
    virtual int tag() { return 5; }
};

#ifdef _MSC_VER
#define ARK_TEST_NOINLINE __declspec(noinline)
constexpr size_t kTagSlot = 1;
#else
#define ARK_TEST_NOINLINE __attribute__((noinline))
constexpr size_t kTagSlot = 2;
#endif

ARK_TEST_NOINLINE int virtual_tag(PolyNode* node) { return node->tag(); }
void delete_through_vtable(PolyNode* node) {
    void** table = *reinterpret_cast<void***>(node);
#ifdef _MSC_VER
    reinterpret_cast<void* (*)(void*, unsigned)>(table[0])(node, 1);
#else
    reinterpret_cast<void (*)(void*)>(table[1])(node);
#endif
}

void test_shadow_chain_clone_and_destroy() {
    using namespace core;
    auto first = std::make_unique<PolyNode>();
    auto second = std::make_unique<PolyNode>();
    ShadowVTableManager shadow;
    auto current_table = [](PolyNode* node) { return *reinterpret_cast<void***>(node); };
    const ShadowVTableManager::Target target{current_table(first.get()), kTagSlot + 1, true};
    ARK_CHECK(shadow.track(first.get(), target));
    ARK_CHECK(shadow.track(second.get(), target));

    std::vector<int> order;
    const auto common = shadow.hook_class_vslot("mod.class", target, kTagSlot, VCallSignature::Int_This, 1,
        [&](ArkVCallFrame&) { order.push_back(1); return ARK_EVENT_PROPAGATE; });
    ARK_CHECK(common && current_table(first.get()) == current_table(second.get()));
    ARK_CHECK(current_table(first.get()) != target.vtable);
    ARK_CHECK(ShadowVTableManager::canonical_vtable(first.get()) == target.vtable);
    ARK_CHECK(ShadowVTableManager::canonical_vtable(second.get()) == target.vtable);
    const auto one = shadow.hook_instance_vslot("mod.high", first.get(), kTagSlot, VCallSignature::Int_This, 3,
        [&](ArkVCallFrame&) { order.push_back(3); return ARK_EVENT_PROPAGATE; });
    const auto two = shadow.hook_instance_vslot("mod.middle", first.get(), kTagSlot, VCallSignature::Int_This, 2,
        [&](ArkVCallFrame& frame) {
            order.push_back(2);
            frame.return_gpr[0] = 42;
            return ARK_EVENT_STOP_AND_CANCEL_DEFAULT;
        });
    ARK_CHECK(one && two && current_table(first.get()) == current_table(second.get()));
    ARK_CHECK(virtual_tag(first.get()) == 42);
    ARK_CHECK(order == (std::vector<int>{3, 2}));
    order.clear();
    ARK_CHECK(virtual_tag(second.get()) == 5 && order == std::vector<int>{1});
    ARK_CHECK(shadow.unregister_mod("mod.middle") == 1);
    ARK_CHECK(shadow.unregister_mod("mod.class") == 1);
    ARK_CHECK(shadow.unregister_mod("mod.high") == 1);
    ARK_CHECK(current_table(first.get()) == target.vtable && current_table(second.get()) == target.vtable);
    ARK_CHECK(shadow.detach(second.get()));

    int destroyed = 0;
    ARK_CHECK(shadow.track(first.get(), target, [&](void*) { ++destroyed; }));
    ARK_CHECK(current_table(first.get()) != target.vtable);
    ARK_CHECK(ShadowVTableManager::canonical_vtable(first.get()) == target.vtable);
    const auto reentrant = shadow.hook_instance_vslot("mod.delete", first.get(), kTagSlot,
        VCallSignature::Int_This, 0, [&](ArkVCallFrame& frame) {
            delete_through_vtable(first.release());
            frame.return_gpr[0] = 13;
            return ARK_EVENT_PROPAGATE;
        });
    ARK_CHECK(reentrant && virtual_tag(first.get()) == 13 && destroyed == 1);
    shadow.clear();
}

void test_shadow_around_proceed_and_detach() {
    using namespace core;
    PolyNode node;
    ShadowVTableManager shadow;
    auto** original = *reinterpret_cast<void***>(&node);
    ARK_CHECK(shadow.track(&node, {original, kTagSlot + 1, true}));
    std::vector<int> order;
    ARK_CHECK(shadow.hook_instance_vslot_around("outer", &node, kTagSlot, VCallSignature::Int_This, 10,
        [&](ArkVCallFrame& frame, ArkVCallProceedFn proceed, void* context) {
            order.push_back(1);
            proceed(&frame, context);
            proceed(&frame, context);
            ARK_CHECK(frame.return_gpr[0] == 7);
            order.push_back(3);
            frame.return_gpr[0] = 42;
        }));
    ARK_CHECK(shadow.hook_instance_vslot_around("inner", &node, kTagSlot, VCallSignature::Int_This, 5,
        [&](ArkVCallFrame& frame, ArkVCallProceedFn proceed, void* context) {
            order.push_back(2);
            ARK_CHECK(shadow.detach(&node));
            proceed(&frame, context);
            ARK_CHECK(frame.return_gpr[0] == 5);
            frame.return_gpr[0] += 2;
        }));
    void** stale = *reinterpret_cast<void***>(&node);
    const auto call = [entry = reinterpret_cast<int (*)(void*)>(stale[kTagSlot])](PolyNode& value) { return entry(&value); };
    ARK_CHECK(call(node) == 42);
    ARK_CHECK(order == (std::vector<int>{1, 2, 3}));
    ShadowVTableManager::advance_frame();
    ShadowVTableManager::advance_frame();
    ARK_CHECK(reinterpret_cast<int (*)(void*)>(stale[kTagSlot])(&node) == 5);
    ShadowVTableManager::advance_frame();
}

void test_event_order_and_prefilter() {
    runtime::TypedEventBus events;
    struct Event {};
    std::vector<int> order;
    events.subscribe<Event>([&](const Event&) { order.push_back(0); });
    events.subscribe<Event>([&](const Event&) { order.push_back(1); return ARK_EVENT_CANCEL_DEFAULT; }, 10);
    events.subscribe<Event>([&](const Event&) { order.push_back(2); return ARK_EVENT_STOP; }, 10);
    const auto result = events.bind_channel<Event>().publish_v2({});
    ARK_CHECK(result.count == 2 && result.result == ARK_EVENT_STOP_AND_CANCEL_DEFAULT);
    ARK_CHECK(order == (std::vector<int>{1, 2}));

    core::ModBus bus;
    int delivered = 0;
    bus.subscribe_v2("mod.first", "*", 2, {.topic_prefix = "game."},
                     [&](auto, auto, auto) { ++delivered; return ARK_EVENT_STOP_AND_CANCEL_DEFAULT; });
    bus.subscribe("mod.second", "game.result", [&](auto, auto, auto) { delivered += 10; });
    ARK_CHECK(bus.publish_v2("ark", "ui.result", "{}").count == 0);
    ARK_CHECK(bus.publish_v2("ark", "game.result", "{}").result == ARK_EVENT_STOP_AND_CANCEL_DEFAULT);
    ARK_CHECK(delivered == 1);

    TestLuaHost lua;
    std::string err;
    ARK_CHECK(lua.execute_script("mod.events", 0, R"LUA(
        ark.events.on_note_judged(function() error("unfiltered") end, {
            priority = 20, filter = {song_id = "other-song"}
        })
        ark.events.on_note_judged(function() return ark.events.STOP | ark.events.CANCEL_DEFAULT end, {
            priority = 10, filter = {song_id = "test-song"}
        })
        ark.events.on_note_judged(function() error("propagated") end)
    )LUA", &err));
    int pushed = 0;
    // The production codec pushes four arguments. Provide a valid stand-in with the same arity.
    lua.set_event_payload_pusher(runtime::idl::LuaEventSlot::NoteJudged, [&](lua_State* vm, const void*) {
        ++pushed;
        for (int i = 0; i < 4; ++i) lua_pushnil(vm);
    });
    ARK_CHECK(!lua.dispatch_event_payload(runtime::idl::LuaEventSlot::NoteJudged, nullptr, {.song_id = "test-song"}));
    ARK_CHECK(pushed == 1);
}

struct alignas(64) CounterField {
    static inline int destroyed = 0;
    int value = 0;
    ~CounterField() { ++destroyed; }
};

void test_node_fields_isolation_and_reuse() {
    using namespace runtime;
    auto ops = std::make_unique<MockNodeOps>();
    auto* raw = ops->alloc_node("field-node");
    CocosBridge bridge(std::move(ops));
    core::ModBus bus;
    DummyBinaryImage image;
    core::RttiResolver rtti(image);
    TestLuaBindings bind;
    bind.ui = &bridge;
    bind.mod_bus = &bus;
    UiTreeService tree(&bridge);
    bind.ui_tree = &tree;
    TestLuaHost lua(bind);
    tree.bind_host(image, rtti, &bus);
    bridge.set_node_invalidated_callback([&](ArkNodeHandle node, void* ptr) {
        tree.on_node_invalidated(node, ptr);
    });
    const auto node = bridge.wrap_borrowed_node(raw, raw);
    ArkModApiExport record{};
    ARK_CHECK(bus.import_native_api("ark", "ui_tree", ARK_UI_TREE_API_VERSION, &record));
    auto* api = static_cast<const ArkUiTreeAPI*>(record.api_table);
    CounterField::destroyed = 0;
    ::ark::Fields<CounterField> a(api, "mod.a", "counter");
    ::ark::Fields<CounterField> b(api, "mod.b", "counter");
    auto* first = a.get_or_create(node);
    auto* second = b.get_or_create(node);
    ARK_CHECK(first && second && first != second && reinterpret_cast<uintptr_t>(first) % 64 == 0);
    first->value = 17;
    ARK_CHECK(a.get_or_create(node)->value == 17 && b.get_or_create(node)->value == 0);

    lua.set_mod_capabilities("mod.a", ARK_CAP_HUD_OVERLAY);
    lua.set_mod_capabilities("mod.b", ARK_CAP_HUD_OVERLAY);
    std::string err;
    const auto node_str = std::to_string(node);
    ARK_CHECK(lua.execute_script("mod.a", 0, "local t = ark.ui.fields(" + node_str + R"LUA()
        t.value = 17
        weak = setmetatable({t}, {__mode = "v"})
    )LUA", &err));
    ARK_CHECK(lua.execute_script("mod.b", 0, "assert(ark.ui.fields(" + node_str + ").value == nil)", &err));
    ARK_CHECK(lua.execute_script("mod.a", 0, "assert(ark.ui.fields(" + node_str + ") == weak[1])", &err));
    ARK_CHECK(bridge.invalidate_node_tree(node));
    ARK_CHECK(CounterField::destroyed == 2 && a.get_or_create(node) == nullptr);
    lua.collect_garbage();
    ARK_CHECK(lua.execute_script("mod.a", 0, "assert(weak[1] == nil and ark.ui.fields(" + node_str + ") == nil)", &err));
    const auto next = bridge.wrap_borrowed_node(raw, raw);
    ARK_CHECK(next != node && a.get_or_create(next)->value == 0);
    ARK_CHECK(lua.execute_script("mod.a", 0,
        "assert(next(ark.ui.fields(" + std::to_string(next) + ")) == nil)", &err));
    tree.unregister_mod("mod.a");
    ARK_CHECK(CounterField::destroyed == 3);

    struct Observer {
        core::OwnerToken* observed = nullptr;
        ~Observer() { if (observed) *observed = core::current_owner(); }
    };
    core::ModManifest manifest;
    manifest.id = "mod.a";
    const auto owner = core::issue_owner(manifest, core::Backend::Native);
    core::OwnerToken observed;
    ::ark::Fields<Observer> fields(api, manifest.id, "observer");
    {
        core::OwnerScope creator(owner);
        auto* field = fields.get_or_create(next);
        ARK_CHECK(field);
        field->observed = &observed;
    }
    {
        core::OwnerScope other(core::issue_owner(manifest, core::Backend::Native));
        ARK_CHECK(!fields.erase(next));
    }
    ARK_CHECK(bridge.invalidate_node_tree(next));
    ARK_CHECK(observed == owner && !core::current_owner());
    bridge.set_node_invalidated_callback({});
}

void test_modbus_activation_boundaries() {
    using namespace core;
    ModBus bus;
    ModManifest manifest;
    manifest.id = "same.name";
    const auto first = issue_owner(manifest, Backend::Native);
    const auto next = issue_owner(manifest, Backend::Native);
    manifest.id = "caller";
    manifest.capabilities = ARK_CAP_LOCAL_IPC;
    const auto caller = issue_owner(manifest, Backend::Lua);
    uint64_t json = 0, binary = 0, dispatch = 0;
    int table = 0, hits = 0;
    {
        OwnerScope scope(first);
        ARK_CHECK(bus.export_native_api(first->mod_id, "table", 1, &table, sizeof(table)));
        ARK_CHECK(bus.active_native_provider(first->mod_id) == first);
        json = bus.subscribe(first->mod_id, "t", [&](auto, auto, auto) {
            ARK_EXPECT(current_owner() == first);
            ++hits;
        });
        binary = bus.subscribe_binary(first->mod_id, "t", [&](const auto&) {
            ARK_EXPECT(current_owner() == first);
            ++hits;
        });
        dispatch = bus.register_dispatch(first->mod_id, "same.name:rpc", 0, [&](auto, std::string& reply) {
            const auto identity = ModBus::current_dispatch();
            ARK_EXPECT(identity.initiator == caller && identity.executor == first);
            ARK_EXPECT(current_owner() == first && !current_owner()->permits(ARK_CAP_LOCAL_IPC));
            ARK_EXPECT(bus.call_dispatch("caller:inner", 0, "{}", reply) == ARK_DISPATCH_OK);
            ARK_EXPECT(ModBus::current_dispatch().initiator == caller && current_owner() == first);
            return ARK_DISPATCH_OK;
        });
        ARK_CHECK(json && binary && dispatch);
    }
    {
        OwnerScope scope(next);
        ARK_CHECK(!bus.unsubscribe(json, next->mod_id) && !bus.unsubscribe_binary(binary, next->mod_id));
        ARK_CHECK(!bus.unregister_dispatch(dispatch, next->mod_id));
        ARK_CHECK(!bus.unexport_native_api(next->mod_id, "table", next->mod_id));
        ARK_CHECK(!bus.export_native_api(next->mod_id, "table", 1, &table, sizeof(table)));
        ARK_CHECK(bus.unregister_mod(next->mod_id) == 0);
        ARK_CHECK(bus.export_native_api("virtual", "other", 1, &table, sizeof(table), next->mod_id));
        ARK_CHECK(!bus.active_native_provider("virtual") && !bus.active_native_provider(next->mod_id));
        ARK_CHECK(bus.subscribe(next->mod_id, "t", [&](auto, auto, auto) {
            ARK_EXPECT(current_owner() == next);
            hits += 10;
        }));
    }
    std::string reply;
    {
        OwnerScope scope(caller);
        ARK_CHECK(bus.register_dispatch(caller->mod_id, "caller:inner", 0, [&](auto, std::string& result) {
            const auto identity = ModBus::current_dispatch();
            ARK_EXPECT(identity.initiator == first && identity.executor == caller && current_owner() == caller);
            result = "true";
            return ARK_DISPATCH_OK;
        }));
        ARK_CHECK(bus.call_dispatch("same.name:rpc", 0, "{}", reply, next) == ARK_DISPATCH_NOT_FOUND);
        ARK_CHECK(bus.call_dispatch("same.name:rpc", 0, "{}", reply, first) == ARK_DISPATCH_OK && reply == "true");
        ARK_CHECK(!ModBus::current_dispatch().executor && current_owner() == caller);
        ARK_CHECK(bus.publish(caller->mod_id, "t", "{}") == 2);
        ARK_CHECK(bus.publish_binary(caller->mod_id, "t", 0, nullptr, 0) == 1 && hits == 12);
    }
    first->revoke();
    ARK_CHECK(bus.active_native_provider(next->mod_id) == next);
    ArkModApiExport record{};
    ARK_CHECK(!bus.import_native_api(first->mod_id, "table", 1, &record));
    ARK_CHECK(bus.call_dispatch("same.name:rpc", 0, "{}", reply) == ARK_DISPATCH_NOT_FOUND);
    ARK_CHECK(bus.publish_binary("host", "t", 0, nullptr, 0) == 0);
    {
        OwnerScope stale(first);
        ARK_CHECK(!bus.subscribe(first->mod_id, "t", [](auto, auto, auto) {}));
        ARK_CHECK(bus.call_dispatch("caller:inner", 0, "{}", reply) == ARK_DISPATCH_INVALID_ARGUMENT);
    }
    ARK_CHECK(bus.publish("host", "t", "{}") == 1 && hits == 22);
    next->revoke();
    ARK_CHECK(!bus.active_native_provider(next->mod_id));
    caller->revoke();
    ARK_CHECK(bus.publish("host", "t", "{}") == 0);
}

void test_dispatch_native_lua_and_reentrant_unload() {
    core::ArkLoader loader(std::make_unique<DummyBinaryImage>(), std::make_unique<NullHookBackend>(),
                           nullptr, std::make_unique<MockStorage>());
    (void)loader.early_init();
    auto& bus = loader.mod_bus();
    TestLuaBindings bind;
    bind.mod_bus = &bus;
    TestLuaHost lua(bind);

    const auto* api = sdk::import_api<ArkDispatchAPI>(&loader.host_api());
    const auto* ctx = loader.issue_test_mod_context("mod.native");
    ARK_CHECK(ctx && api);
    constexpr uint32_t hash = 12345;
    ARK_CHECK(api->register_handler(ctx, "mod.native:echo", hash,
        [](const char* request, size_t size, ArkDispatchReply reply, void* output, void*) {
            const auto frame = core::ModBus::current_dispatch();
            ARK_EXPECT(frame.initiator && frame.initiator->backend == core::Backend::Lua);
            ARK_EXPECT(frame.initiator && frame.initiator->mod_id == "mod.lua");
            ARK_EXPECT(frame.executor && frame.executor->backend == core::Backend::Native);
            ARK_EXPECT(frame.executor && frame.executor->mod_id == "mod.native" && core::current_owner() == frame.executor);
            return reply(request, size, output) ? ARK_DISPATCH_OK : ARK_DISPATCH_HANDLER_ERROR;
        }, nullptr));
    std::string err;
    ARK_CHECK(lua.execute_script("mod.lua", 0, R"LUA(
        local x, mismatch = ark.dispatch.call("mod.native:echo", {}, {signature_hash=42})
        assert(x == nil and mismatch == "signature_mismatch")
        assert(ark.dispatch.register("mod.lua:double", function(request)
            local echoed = ark.dispatch.call("mod.native:echo", request, {signature_hash=12345})
            return {value = echoed.value * 2}
        end))
        assert(ark.dispatch.call("mod.lua:double", {value=5}).value == 10)
    )LUA", &err));
    std::string reply;
    const std::string body = R"({"value":21})";
    ARK_CHECK(api->call(ctx, "mod.lua:double", 0, body.data(), body.size(),
        [](const char* data, size_t size, void* out) {
            static_cast<std::string*>(out)->assign(data, size);
            return true;
        }, &reply) == ARK_DISPATCH_OK);
    ARK_CHECK(reply == R"({"value":42})");
    ARK_CHECK(bus.register_dispatch("mod.once", "mod.once:get", 0, [&](auto, std::string& result) {
        bus.unregister_mod("mod.once");
        result = "true";
        return ARK_DISPATCH_OK;
    }));
    ARK_CHECK(bus.call_dispatch("mod.once:get", 0, "null", reply) == ARK_DISPATCH_OK && reply == "true");
    ARK_CHECK(bus.call_dispatch("mod.once:get", 0, "null", reply) == ARK_DISPATCH_NOT_FOUND);
    // A host action can retire the current script and start its replacement
    // while an outer Lua call still pins the retired VM on the C++ stack.
    ARK_CHECK(bus.register_dispatch("host", "host:reload", 0, [&](auto, std::string& result) {
        lua.remove_callbacks_for_mod("mod.lua");
        std::string error;
        if (!lua.execute_script("mod.lua", 0, R"LUA(
            assert(ark.dispatch.register("mod.lua:new", function() return 71 end))
        )LUA", &error)) return ARK_DISPATCH_HANDLER_ERROR;
        result = "true";
        return ARK_DISPATCH_OK;
    }));
    ARK_CHECK(lua.execute_script("mod.lua", 0, R"LUA(
        local register = ark.dispatch.register
        assert(ark.dispatch.call("host:reload", {}))
        local ok, result = pcall(register, "mod.lua:late", function() return 91 end)
        assert(not ok or not result)
    )LUA", &err));
    ARK_CHECK(!core::current_owner());
    ARK_CHECK(bus.call_dispatch("mod.lua:late", 0, "null", reply) == ARK_DISPATCH_NOT_FOUND);
    ARK_CHECK(bus.call_dispatch("mod.lua:double", 0, "null", reply) == ARK_DISPATCH_NOT_FOUND);
    ARK_CHECK(bus.call_dispatch("mod.lua:new", 0, "null", reply) == ARK_DISPATCH_OK && reply == "71");
    loader.revoke_mod_context(ctx);
}

} // namespace

ARK_REGISTER_TEST(wp210, test_shadow_chain_clone_and_destroy);
ARK_REGISTER_TEST(wp210, test_shadow_around_proceed_and_detach);
ARK_REGISTER_TEST(wp210, test_event_order_and_prefilter);
ARK_REGISTER_TEST(wp210, test_node_fields_isolation_and_reuse);
ARK_REGISTER_TEST(wp210, test_modbus_activation_boundaries);
ARK_REGISTER_TEST(wp210, test_dispatch_native_lua_and_reentrant_unload);

} // namespace ark::tests
