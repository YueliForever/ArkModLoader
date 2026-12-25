#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <new>
#include <string>
#include <string_view>
#include <vector>

#include "ark/core/mod_bus.hpp"
#include "ark/core/shadow_vtable_manager.hpp"
#include "ark/core/trace_marker.hpp"
#include "chart_pipeline/chart_compilation_service.hpp"
#include "note_pipeline/note_pipeline_service.hpp"
#include "extensions/first_party_extensions.hpp"
#include "host/generated/ark_events.generated.hpp"
#include "host/runtime_host.hpp"
#include "host/typed_event_bus.hpp"
#include "script_host/bindings/lua_bindings.hpp"
#include "script_host/lua_script_host.hpp"
#include "support/result_isolation.hpp"
#include "support/test_host_fixtures.hpp"
#include "support/test_nodes.hpp"
#include "audio_service/fmod_audio_service.hpp"
#include "gameplay_service/audio_clock_sync.hpp"
#include "gameplay_service/gameplay_timing_service.hpp"
#include "sandbox_service/online_sync_isolator.hpp"
#include "history_service/history_service.hpp"
#include "support/test_files.hpp"
#include "game/targets.hpp"
#include "cocos312/node_abi.hpp"
#include "gameplay_service/gameplay_context.hpp"
#include "gameplay_service/gameplay_events.hpp"
#include "song_select_service/song_select_service.hpp"
#include "ui_service/scene_lifecycle_service.hpp"

namespace {

thread_local bool t_count_heap_allocs = false;
thread_local uint64_t t_heap_alloc_count = 0;

struct HeapAllocCounterScope {
    bool prev_enabled;
    uint64_t start_count;
    HeapAllocCounterScope() noexcept
        : prev_enabled(t_count_heap_allocs), start_count(t_heap_alloc_count) {
        t_heap_alloc_count = 0;
        t_count_heap_allocs = true;
    }
    [[nodiscard]] uint64_t count() const noexcept { return t_heap_alloc_count; }
    ~HeapAllocCounterScope() noexcept {
        t_count_heap_allocs = prev_enabled;
        t_heap_alloc_count = start_count;
    }
};

} // namespace

void* operator new(std::size_t size) {
    if (t_count_heap_allocs) ++t_heap_alloc_count;
    if (void* p = std::malloc(size == 0 ? 1 : size)) return p;
    throw std::bad_alloc();
}
void* operator new[](std::size_t size) {
    if (t_count_heap_allocs) ++t_heap_alloc_count;
    if (void* p = std::malloc(size == 0 ? 1 : size)) return p;
    throw std::bad_alloc();
}
void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
    if (t_count_heap_allocs) ++t_heap_alloc_count;
    return std::malloc(size == 0 ? 1 : size);
}
void* operator new[](std::size_t size, const std::nothrow_t&) noexcept {
    if (t_count_heap_allocs) ++t_heap_alloc_count;
    return std::malloc(size == 0 ? 1 : size);
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }
void operator delete(void* p, const std::nothrow_t&) noexcept { std::free(p); }
void operator delete[](void* p, const std::nothrow_t&) noexcept { std::free(p); }

namespace {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

class SilentLogger final : public ark::core::ILogger {
public:
    void log(ArkLogLevel /*level*/, std::string_view /*tag*/, std::string_view /*msg*/) override {}
};

class CountingTraceSink final : public ark::core::ITraceSink {
public:
    bool enabled = true;
    uint64_t begins = 0;
    uint64_t ends = 0;

    bool is_enabled() const noexcept override { return enabled; }
    void begin_section(const char* /*name*/) noexcept override { ++begins; }
    void end_section() noexcept override { ++ends; }
};

struct BenchStats {
    std::string name;
    size_t iters = 0;
    double mean_ns = 0.0;
    double p50_ns = 0.0;
    double p95_ns = 0.0;
    double p99_ns = 0.0;
    double ops_per_sec = 0.0;
};

template <typename Fn>
BenchStats run_bench(std::string name, size_t warmup, size_t iters, Fn&& fn) {
    for (size_t i = 0; i < warmup; ++i) {
        fn();
    }

    // Batch small fast calls when total latency would approach steady_clock granularity,
    // while still capturing per-iteration percentile samples via fixed sample buckets.
    constexpr size_t kSamples = 1000;
    const size_t batch = std::max<size_t>(1, iters / kSamples);
    const size_t buckets = std::max<size_t>(1, iters / batch);
    std::vector<double> per_op_ns;
    per_op_ns.reserve(buckets);

    uint64_t total_ns = 0;
    size_t executed = 0;
    for (size_t b = 0; b < buckets; ++b) {
        const auto t0 = Clock::now();
        for (size_t k = 0; k < batch; ++k) {
            fn();
        }
        const auto t1 = Clock::now();
        const auto dt = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
        total_ns += dt;
        executed += batch;
        per_op_ns.push_back(static_cast<double>(dt) / static_cast<double>(batch));
    }

    std::sort(per_op_ns.begin(), per_op_ns.end());
    auto pct = [&](double q) -> double {
        if (per_op_ns.empty()) return 0.0;
        const size_t idx = std::min(per_op_ns.size() - 1,
                                    static_cast<size_t>(q * static_cast<double>(per_op_ns.size() - 1)));
        return per_op_ns[idx];
    };

    BenchStats st;
    st.name = std::move(name);
    st.iters = executed;
    st.mean_ns = executed > 0 ? (static_cast<double>(total_ns) / static_cast<double>(executed)) : 0.0;
    st.p50_ns = pct(0.50);
    st.p95_ns = pct(0.95);
    st.p99_ns = pct(0.99);
    st.ops_per_sec = (st.mean_ns > 0.0) ? (1e9 / st.mean_ns) : 0.0;
    return st;
}

void print_table(const std::vector<BenchStats>& rows) {
    std::cout << "\n=== ArkModLoader frame_hot Microbenchmarks ===\n\n";
    std::cout << "| Benchmark | Iters | Mean (ns) | p50 (ns) | p95 (ns) | p99 (ns) | Ops/sec |\n";
    std::cout << "| :--- | ---: | ---: | ---: | ---: | ---: | ---: |\n";
    std::cout << std::fixed << std::setprecision(1);
    for (const auto& r : rows) {
        std::cout << "| `" << r.name << "` | " << r.iters << " | " << r.mean_ns << " | "
                  << r.p50_ns << " | " << r.p95_ns << " | " << r.p99_ns << " | "
                  << std::setprecision(0) << r.ops_per_sec << std::setprecision(1) << " |\n";
    }
    std::cout << "\n";
}

struct DummyBinaryFramePayload {
    uint32_t struct_size = sizeof(DummyBinaryFramePayload);
    int32_t song_time_ms = 12345;
    float dt = 1.0f / 120.0f;
    float play_speed = 1.0f;
    uint64_t seq = 0;
    std::array<uint32_t, 10> reserved{};
};
static_assert(sizeof(DummyBinaryFramePayload) == 64);

} // namespace

int main(int argc, char** argv) {
    size_t fast_iters = 100000;
    size_t lua_iters = 4000;
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::string_view(argv[i]) == "--fast-iters") {
            fast_iters = static_cast<size_t>(std::stoull(argv[i + 1]));
        } else if (std::string_view(argv[i]) == "--lua-iters") {
            lua_iters = static_cast<size_t>(std::stoull(argv[i + 1]));
        }
    }

    std::vector<BenchStats> results;
    {
        using namespace ark::core;
        ModManifest mod;
        mod.id = "bench.activation";
        mod.manifest_version = 2;
        mod.capabilities = ARK_CAP_LOCAL_IPC;
        auto token = issue_owner(mod, Backend::Lua);
        ResourceDomain service;
        size_t releases = 0;
        auto cleanup = [&](std::string_view) { ++releases; };
        results.push_back(run_bench("OwnerScope + capability check", 100, 200000, [&] {
            OwnerScope scope(token);
            if (!current_owner()->permits(ARK_CAP_LOCAL_IPC)) std::abort();
        }));
        {
            OwnerScope scope(token);
            results.push_back(run_bench("ResourceDomain::track (same bucket)", 100, 100000, [&] {
                if (!service.track(mod.id, cleanup, 1)) std::abort();
            }));
        }
        token->revoke();
        if (releases != 1) std::abort();
        results.push_back(run_bench("Issue + register + revoke (1 domain)", 100, 10000, [&] {
            auto owner = issue_owner(mod, Backend::Lua);
            OwnerScope scope(owner);
            if (!service.track(mod.id, cleanup, 1)) std::abort();
            owner->revoke();
        }));
    }

    {
        using namespace ark::runtime;
        MainThreadDispatcher main;
        main.bind_current_thread_as_main();
        results.push_back(run_bench("Request admit + complete + deliver + release", 100, 10000, [&] {
            auto r = main.accept_request("bench.owner", "audio");
            bool delivered = false;
            if (!r.subscribe([&](const RequestReceipt& receipt) {
                    delivered = receipt.phase == RequestPhase::Succeeded && receipt.id == r.id();
                }) || !r.complete(RequestPhase::Succeeded) || main.drain() != 1 || !delivered ||
                !r.release()) std::abort();
        }));
        for (size_t i = 0; i < main.kMaxRequestRecords; ++i) {
            if (!main.accept_request({}, "retained").finish(RequestPhase::Succeeded)) std::abort();
        }
        results.push_back(run_bench("Dispatcher drain (full receipt retention)", 100, 10000, [&] {
            if (main.drain()) std::abort();
        }));
    }

    // 1. TypedEventBus::FastChannel<FrameTickEvent> (0 / 4 / 16 raw subscribers)
    {
        using namespace ark::runtime;
        volatile uint64_t sink = 0;
        auto raw_cb = [](void* ctx, const FrameTickEvent& ev) {
            auto* acc = static_cast<volatile uint64_t*>(ctx);
            *acc = *acc + static_cast<uint64_t>(ev.dt > 0.0f ? 1u : 0u);
        };

        for (size_t sub_count : {size_t{0}, size_t{4}, size_t{16}}) {
            TypedEventBus bus;
            EventSubscriptionScope subs;
            for (size_t i = 0; i < sub_count; ++i) {
                subs.subscribe_raw<FrameTickEvent>(bus, raw_cb, const_cast<uint64_t*>(&sink),
                                                   static_cast<int32_t>(i));
            }
            auto ch = bus.bind_channel<FrameTickEvent>();
            const FrameTickEvent ev{1.0f / 120.0f};
            results.push_back(run_bench(
                "FastChannel<FrameTickEvent> (" + std::to_string(sub_count) + " subs)",
                2000, fast_iters, [&]() { ch.publish(ev); }));
        }
    }

    // 2. ModBus::publish_binary (64B payload, 0 / 4 C subscribers)
    {
        using namespace ark::core;
        volatile uint64_t sink = 0;
        auto bin_cb = [](const ArkModBinaryEvent* ev, void* ud) {
            auto* acc = static_cast<volatile uint64_t*>(ud);
            *acc = *acc + (ev ? ev->struct_size : 0u);
        };
        DummyBinaryFramePayload payload{};

        for (size_t sub_count : {size_t{0}, size_t{4}}) {
            ModBus bus;
            for (size_t i = 0; i < sub_count; ++i) {
                bus.subscribe_binary_c("bench.mod." + std::to_string(i), "ark.bench.frame",
                                       bin_cb, const_cast<uint64_t*>(&sink));
            }
            results.push_back(run_bench(
                "ModBus::publish_binary 64B (" + std::to_string(sub_count) + " subs)",
                2000, fast_iters, [&]() {
                    ++payload.seq;
                    (void)bus.publish_binary("bench.sender", "ark.bench.frame", 0x42544348u,
                                             &payload, sizeof(payload));
                }));
        }
    }

    // 3. ScopedTraceSection disabled fast path vs enabled sink
    {
        using namespace ark::core;
        TraceMarker::ScopedSinkGuard clear_guard(nullptr);
        results.push_back(run_bench(
            "ScopedTraceSection (disabled / null sink)",
            5000, fast_iters * 2, []() {
                ScopedTraceSection sec("lua.on_frame", "bench.mod.0");
            }));

        CountingTraceSink enabled_sink;
        TraceMarker::ScopedSinkGuard active_guard(&enabled_sink);
        results.push_back(run_bench(
            "ScopedTraceSection (enabled prefix:detail)",
            5000, fast_iters, []() {
                ScopedTraceSection sec("lua.on_frame", "bench.mod.0");
            }));
    }

    // 4. LuaScriptHost::dispatch_frame (0 / 1 / 5 / 10 Lua mods) + per-mod metrics snapshot
    std::vector<ark::runtime::ModResourceMetrics> multi_mod_snapshot;
    size_t multi_mod_vm_bytes = 0;
    {
        using namespace ark::runtime;
        for (size_t mod_count : {size_t{0}, size_t{1}, size_t{5}, size_t{10}}) {
            SilentLogger logger;
            ScriptHostConfig cfg;
            cfg.logger = &logger;
            LuaScriptHost host(std::move(cfg));
            lua_bind::register_root(host);
            lua_bind::register_events(host);

            for (size_t m = 0; m < mod_count; ++m) {
                const std::string mid = "bench.lua_mod_" + std::to_string(m);
                const std::string src =
                    "local acc = 0\n"
                    "ark.events.on_frame(function(dt, state)\n"
                    "  acc = acc + dt\n"
                    "  if state and state.paused then acc = acc + 0 end\n"
                    "end)\n";
                std::string err;
                if (!host.execute_script(mid, 0, src, &err)) {
                    std::cerr << "Lua bench setup failed for " << mid << ": " << err << "\n";
                    return 1;
                }
            }

            host.reset_mod_metrics();
            results.push_back(run_bench(
                "LuaScriptHost::dispatch_frame (" + std::to_string(mod_count) + " mods)",
                200, lua_iters, [&]() { host.dispatch_frame(1.0f / 120.0f); }));

            if (mod_count == 10) {
                multi_mod_snapshot = host.list_mod_metrics();
                multi_mod_vm_bytes = host.vm_memory_bytes();
            }
        }
    }

    // 5. Full RuntimeHost::handle_director_frame (2 Lua mods + 2 native C-ABI frame subscribers)
    {
        using namespace ark::runtime;
        using namespace ark::tests;
        const fs::path tmp = fs::temp_directory_path() /
                             ("ark_bench_frame_hot_" +
                              std::to_string(Clock::now().time_since_epoch().count()));
        std::error_code ec;
        fs::remove_all(tmp, ec);
        fs::create_directories(tmp, ec);

        RuntimeHostConfig cfg;
        configure_first_party_extensions(cfg);
        cfg.platform = "host-bench";
        cfg.base_files_dir = tmp.generic_string();
        cfg.auto_provision_builtin_manager = false;
        cfg.image = std::make_unique<DummyBinaryImage>();
        cfg.hook_backend = std::make_unique<WritableVTableHookBackend>();
        cfg.logger = std::make_unique<SilentLogger>();
        cfg.storage = std::make_unique<TempDirectoryStorage>(tmp);
        cfg.create_node_ops = [](const ark::core::IBinaryImage&, ark::core::ILogger*,
                                 const ark::core::RttiResolver*) {
            return std::make_unique<MockNodeOps>();
        };

        RuntimeHost host;
        const auto sum = host.start(std::move(cfg));
        if (!sum.error.empty() || !host.is_started()) {
            std::cerr << "RuntimeHost bench startup failed: " << sum.error << "\n";
            fs::remove_all(tmp, ec);
            return 1;
        }

        for (int m = 0; m < 2; ++m) {
            std::string err;
            host.lua_host()->execute_script(
                "bench.host_lua_" + std::to_string(m), 0,
                "local s = 0\nark.events.on_frame(function(dt) s = s + dt end)\n", &err);
        }

        volatile uint64_t native_ticks = 0;
        auto native_cb = [](float /*dt*/, void* ud) {
            auto* acc = static_cast<volatile uint64_t*>(ud);
            *acc = *acc + 1u;
        };
        const uint64_t h1 = host.c_abi_event_projection().subscribe_frame_tick(
            1, "bench.native_0", native_cb, const_cast<uint64_t*>(&native_ticks));
        const uint64_t h2 = host.c_abi_event_projection().subscribe_frame_tick(
            2, "bench.native_1", native_cb, const_cast<uint64_t*>(&native_ticks));

        const auto source = host.module_registry().capability_snapshot();
        const auto boot = source->load();
        results.push_back(run_bench("CapabilitySnapshot::load + lookup", 200, 200000, [&] {
            if (!source->load()->has_capability("runtime_host_modules")) std::abort();
        }));
        results.push_back(run_bench(
            "RuntimeHost::handle_director_frame (2 Lua + 2 C-ABI)",
            200, lua_iters, [&]() { host.handle_director_frame(1.0f / 120.0f); }));

        if (source->load() != boot) {
            std::cerr << "Frame dispatch unexpectedly republished capabilities\\n";
            return 1;
        }
        uint64_t generation = boot->scene_generation;
        results.push_back(run_bench("CapabilitySnapshot::scene_changed", 5, 500, [&] {
            source->scene_changed(++generation, true);
        }));
        ModuleCapabilityStatus provider;
        provider.module_id = "bench.provider";
        results.push_back(run_bench("CapabilitySnapshot::submit_external", 5, 500, [&] {
            provider.active_capabilities = {generation++ % 2 ? "even" : "odd"};
            source->submit_external(provider);
        }));
        host.c_abi_event_projection().unsubscribe_frame_tick(1, h1);
        host.c_abi_event_projection().unsubscribe_frame_tick(2, h2);
        auto& modules = host.module_registry();
        auto& game = modules.services().require<GameplayContext>();
        auto& songs = modules.services().require<SongSelectService>();
        auto& lifecycle = modules.services().require<SceneLifecycleService>();
        host.main_thread()->bind_current_thread_as_main();
        using G = ark::bindings::GameplaySeams;
        using Slots = ark::bindings::CocosNodeSlots;
        alignas(16) std::array<uint8_t, G::kGameSceneSizeBytes> scene{};
        void* slots[G::kGameSceneExpectedSlots]{};
        slots[Slots::kOnEnter] = slots[Slots::kOnExit] = reinterpret_cast<void*>(+[](void*) {});
        void** vtable = slots;
        std::memcpy(scene.data(), &vtable, sizeof(vtable));
        if (!lifecycle.install_scene_vtable("GameScene", slots, G::kGameSceneExpectedSlots)) return 1;
        const auto enter = reinterpret_cast<void (*)(void*)>(slots[Slots::kOnEnter]);
        const auto leave = reinterpret_cast<void (*)(void*)>(slots[Slots::kOnExit]);
        songs.set_retry_launcher([](std::string_view, int32_t, int32_t, std::string*) { return true; });
        auto run = [&](bool retry) {
            if (!(retry ? songs.retry_last_song() : songs.launch_song("bench", 2))) std::abort();
            game.attach_game_scene(scene.data(), "bench", 2);
            enter(scene.data());
            if (songs.confirmed_song_for_current_scene().first != "bench") std::abort();
            leave(scene.data());
            host.main_thread()->drain();
        };
        results.push_back(run_bench("Launch + enter + exit", 25, 1000, [&] { run(false); }));
        results.push_back(run_bench("Retry + enter + exit", 25, 1000, [&] { run(true); }));
        game.attach_game_scene(scene.data(), "bench", 2);
        enter(scene.data());
        results.push_back(run_bench("Gameplay eligibility", 200, 100000, [&] {
            if (!game.get_eligibility().active) std::abort();
        }));
        results.push_back(run_bench("Chart identity + generation", 200, 100000, [&] {
            if (game.chart_identity().difficulty != 2 || !game.scene_generation()) std::abort();
        }));
        results.push_back(run_bench("Scene snapshot", 200, 100000, [&] {
            if (!lifecycle.scene_snapshot().main) std::abort();
        }));
        results.push_back(run_bench("Run snapshot", 200, 100000, [&] {
            if (!game.run_snapshot().entered()) std::abort();
        }));
        NoteJudgedEvent note{};
        GameplayTelemetry stats{};
        results.push_back(run_bench("Judgement bus + projections", 200, 10000, [&] {
            modules.events().publish(NoteJudgedBusEvent{&note, &stats});
        }));
        // Keep the same two background listeners and active run for both samples.
        auto& lua = *host.lua_host();
        for (bool encode : {false, true}) {
            const std::string id = encode ? "bench.receipt" : "bench.arguments";
            const auto body = encode
                ? "assert(ark.game.get_not_saved_state(0).receipt.song_id == 'bench')"
                : "assert(type(ark.game.get_clock_rate()) == 'number' and type(ark.audio.is_ready()) == 'boolean')";
            std::string err;
            if (!lua.execute_script(id, 0, std::string("ark.events.on_frame(function(dt) ") + body + " end)", &err)) {
                std::cerr << err << '\n';
                return 1;
            }
            lua.reset_mod_metrics(id);
            results.push_back(run_bench(encode ? "Lua frame + receipt(0)" : "Lua frame + clock and audio",
                200, lua_iters, [&] { lua.dispatch_frame(1.0f / 120.0f); }));
            const auto metrics = lua.mod_metrics(id);
            if (!metrics || metrics->error_count || metrics->frame_callback_count != lua_iters + 200) return 1;
            lua.remove_callbacks_for_mod(id);
            lua.collect_garbage();
            std::cout << id << " allocated=" << metrics->total_alloc_bytes
                      << " host_live_after=" << lua.vm_memory_bytes() << '\n';
        }
        leave(scene.data());
        FmodAudioService audio;
        AudioProviderApiTable ap{};
        ap.get_bgm_position = [](void*, int) { return 1000; };
        ap.set_bgm_position = [](void*, int, int) {};
        ap.set_bgm_paused = [](void*, bool, int) {};
        audio.bind_provider_table(ap, true);
        audio.set_provider_override(&ap);
        AudioClockSync sync;
        int64_t now = 0;
        results.push_back(run_bench("Clock + ap + snapshot", 200, 100000, [&] {
            (void)sync.poll(audio, now += 40, 1000, 0, true);
            if (!sync.snapshot()) std::abort();
        }));
        host.shutdown();
        fs::remove_all(tmp, ec);
    }

    // 6. Phase 0 120Hz Composite Gameplay Hot-Path Benchmark:
    //    300 visible notes (NotePipeline + ChartCompilation opacity) +
    //    100 canonical_vtable queries + 20 ShadowVTable::route calls +
    //    4 ModBus::publish_binary (4 subs) + LuaScriptHost::dispatch_frame (2 mods)
    {
        using namespace ark::core;
        using namespace ark::runtime;
        using G = ark::bindings::GameplaySeams;
        using Slots = ark::bindings::CocosNodeSlots;
        using Offs = ark::bindings::CocosNodeOffsets;

        // 300 visible RenderNotes + LogicNotes
        constexpr size_t kNotes = 300;
        std::array<void*, 192> note_vt_storage{};
        void** note_vt = note_vt_storage.data() + 2;
        note_vt[Slots::kSetVisible] = reinterpret_cast<void*>(+[](void* n, bool v) {
            static_cast<uint8_t*>(n)[Offs::kVisible] = v ? 1u : 0u;
        });
        note_vt[Slots::kSetOpacity] = reinterpret_cast<void*>(+[](void* n, uint8_t o) {
            static_cast<uint8_t*>(n)[Offs::kRealOpacity] = o;
        });
        note_vt[Slots::kSetScaleX] = reinterpret_cast<void*>(+[](void* n, float v) {
            std::memcpy(static_cast<uint8_t*>(n) + Offs::kScaleX, &v, sizeof(v));
        });
        note_vt[Slots::kSetScaleY] = reinterpret_cast<void*>(+[](void* n, float v) {
            std::memcpy(static_cast<uint8_t*>(n) + Offs::kScaleY, &v, sizeof(v));
        });
        note_vt[Slots::kSetScaleZ] = reinterpret_cast<void*>(+[](void* n, float v) {
            std::memcpy(static_cast<uint8_t*>(n) + Offs::kScaleZ, &v, sizeof(v));
        });
        note_vt[Slots::kSetPosition3D] = reinterpret_cast<void*>(+[](void* n, const ark::bindings::RawVec3* p) {
            if (!p) return;
            std::memcpy(static_cast<uint8_t*>(n) + Offs::kPosition, &p->x, sizeof(float));
            std::memcpy(static_cast<uint8_t*>(n) + Offs::kPosition + 4u, &p->y, sizeof(float));
            std::memcpy(static_cast<uint8_t*>(n) + Offs::kPositionZ, &p->z, sizeof(float));
        });
        note_vt[Slots::kSetRotation3D] = reinterpret_cast<void*>(+[](void* n, const ark::bindings::RawVec3* r) {
            if (!r) return;
            std::memcpy(static_cast<uint8_t*>(n) + Offs::kRotation3D, r, sizeof(ark::bindings::RawVec3));
        });

        struct MockNotePair {
            alignas(16) std::array<uint8_t, 0x300> render{};
            alignas(16) std::array<uint8_t, 0x180> logic{};
        };
        std::vector<MockNotePair> mock_notes(kNotes);
        for (size_t i = 0; i < kNotes; ++i) {
            auto& p = mock_notes[i];
            std::memcpy(p.render.data(), &note_vt, sizeof(note_vt));
            void* ln = p.logic.data();
            std::memcpy(p.render.data() + G::kRenderNoteLogicNoteOffset, &ln, sizeof(ln));
            const float one = 1.0f;
            std::memcpy(p.render.data() + Offs::kScaleX, &one, sizeof(one));
            std::memcpy(p.render.data() + Offs::kScaleY, &one, sizeof(one));
            std::memcpy(p.render.data() + Offs::kScaleZ, &one, sizeof(one));
            p.render[Offs::kVisible] = 1u;
            p.render[Offs::kRealOpacity] = 255u;
        }

        NotePipelineService note_pipeline;
        ChartCompilationService chart_comp;
        chart_comp.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
        (void)chart_comp.register_native_note_opacity_hook(
            "bench.p0d",
            +[](void*, int32_t, uint8_t, void*) -> float { return 0.85f; },
            nullptr);
        (void)note_pipeline.add_render_transform("bench.p0d", 10, [](RenderTransformContext& ctx) {
            ctx.alpha *= 0.9f;
            ctx.offset_y += 2.0f;
        });
        note_pipeline.set_post_render_note_hook(
            [&chart_comp](void* rn, void* ln, StockNoteKind k) {
                chart_comp.apply_render_note_effects(rn, ln, static_cast<uint8_t>(k));
            });

        // 100 unhooked native nodes + 1 tracked hooked object for ShadowVTableManager
        std::array<void*, 16> ro_vtable{};
        for (size_t i = 0; i < ro_vtable.size(); ++i) {
            ro_vtable[i] = reinterpret_cast<void*>(static_cast<uintptr_t>(0x1000u + i * 8u));
        }
        const uintptr_t ro_lo = reinterpret_cast<uintptr_t>(ro_vtable.data());
        const uintptr_t ro_hi = ro_lo + ro_vtable.size() * sizeof(void*);
        ShadowVTableManager::register_ro_vtable_range(ro_lo, ro_hi);
        struct ClearRoGuard {
            ~ClearRoGuard() { ShadowVTableManager::clear_ro_vtable_ranges(); }
        } clear_ro_guard;
        struct PlainNode { void** vptr; uint64_t tag; };
        std::array<PlainNode, 100> unhooked_nodes{};
        for (size_t i = 0; i < unhooked_nodes.size(); ++i) {
            unhooked_nodes[i].vptr = ro_vtable.data() + 2;
            unhooked_nodes[i].tag = i;
        }
        PlainNode hooked_node{ro_vtable.data() + 2, 999};
        ShadowVTableManager shadow;
        ShadowVTableManager::Target tgt{};
        tgt.vtable = ro_vtable.data() + 2;
        tgt.slots = 8;
        tgt.virtual_destructor = false;
        tgt.prefix_slots = 2;
        (void)shadow.track(&hooked_node, tgt);
        (void)shadow.hook_instance_vslot(
            "bench.p0d", &hooked_node, 3, VCallSignature::Void_This, 10,
            [](ArkVCallFrame&) { return ARK_EVENT_PROPAGATE; });

        // 4 binary event subscribers on ModBus
        volatile uint64_t bin_sink = 0;
        ModBus mod_bus;
        auto bin_cb = [](const ArkModBinaryEvent* ev, void* ud) {
            auto* acc = static_cast<volatile uint64_t*>(ud);
            *acc = *acc + (ev ? ev->struct_size : 0u);
        };
        for (int s = 0; s < 4; ++s) {
            mod_bus.subscribe_binary_c("bench.bin." + std::to_string(s), "ark.bench.p0d",
                                       bin_cb, const_cast<uint64_t*>(&bin_sink));
        }
        DummyBinaryFramePayload bin_payload{};

        // 2 lightweight Lua frame mods
        SilentLogger lua_logger;
        ScriptHostConfig lua_cfg;
        lua_cfg.logger = &lua_logger;
        LuaScriptHost lua_host(std::move(lua_cfg));
        lua_bind::register_root(lua_host);
        lua_bind::register_events(lua_host);
        for (int m = 0; m < 2; ++m) {
            std::string err;
            (void)lua_host.execute_script(
                "bench.p0d_lua_" + std::to_string(m), 0,
                "local s = 0\nark.events.on_frame(function(dt, st) s = s + dt if st and st.paused then s = 0 end end)\n",
                &err);
        }

        auto noop_orig = +[](void*, int32_t) {};
        volatile uintptr_t vt_sink = 0;
        ArkVCallFrame vframe{};
        vframe.gpr[0] = reinterpret_cast<uint64_t>(&hooked_node);

        auto run_one_composite_frame = [&]() {
            note_pipeline.begin_frame_snapshot();
            chart_comp.begin_frame_snapshot();
            for (size_t i = 0; i < kNotes; ++i) {
                note_pipeline.handle_native_render_update(
                    StockNoteKind::Tap, mock_notes[i].render.data(), 12000, noop_orig);
            }
            for (const auto& n : unhooked_nodes) {
                vt_sink = vt_sink ^ reinterpret_cast<uintptr_t>(ShadowVTableManager::canonical_vtable(&n));
            }
            for (int r = 0; r < 20; ++r) {
                (void)ShadowVTableManager::route(&hooked_node, 3, vframe, nullptr);
            }
            for (int e = 0; e < 4; ++e) {
                ++bin_payload.seq;
                (void)mod_bus.publish_binary("bench.sender", "ark.bench.p0d", 0x50304431u,
                                             &bin_payload, sizeof(bin_payload));
            }
            lua_host.dispatch_frame(1.0f / 120.0f);
        };

        // Warmup so persistent tables/capacities reach steady state
        for (int w = 0; w < 10; ++w) run_one_composite_frame();

        constexpr size_t kAllocSampleFrames = 100;
        uint64_t total_frame_allocs = 0;
        {
            HeapAllocCounterScope alloc_counter;
            for (size_t f = 0; f < kAllocSampleFrames; ++f) run_one_composite_frame();
            total_frame_allocs = alloc_counter.count();
        }
        const double allocs_per_frame = static_cast<double>(total_frame_allocs) / static_cast<double>(kAllocSampleFrames);

        results.push_back(run_bench("P0-D NotePipeline (300 notes/frame)", 20, 400, [&]() {
            for (size_t i = 0; i < kNotes; ++i) {
                note_pipeline.handle_native_render_update(
                    StockNoteKind::Tap, mock_notes[i].render.data(), 12000, noop_orig);
            }
        }));
        results.push_back(run_bench("P0-D ShadowVTable::canonical_vtable (100x)", 200, 10000, [&]() {
            for (const auto& n : unhooked_nodes) {
                vt_sink = vt_sink ^ reinterpret_cast<uintptr_t>(ShadowVTableManager::canonical_vtable(&n));
            }
        }));
        results.push_back(run_bench("P0-D ShadowVTable::route (20x)", 200, 10000, [&]() {
            for (int r = 0; r < 20; ++r) {
                (void)ShadowVTableManager::route(&hooked_node, 3, vframe, nullptr);
            }
        }));
        const auto composite_stats = run_bench(
            "P0-D Composite 120Hz Host Frame (300n+100vt+20r+4bin+2lua)", 20, 400, run_one_composite_frame);
        results.push_back(composite_stats);

        std::cout << std::fixed << std::setprecision(3)
                  << "=== P0-D 120Hz Composite Hot-Path Report ===\n"
                  << "  mean_frame_ms=" << (composite_stats.mean_ns / 1e6)
                  << " | p95_frame_ms=" << (composite_stats.p95_ns / 1e6)
                  << " | p99_frame_ms=" << (composite_stats.p99_ns / 1e6)
                  << " | heap_allocs_per_frame=" << std::setprecision(1) << allocs_per_frame << "\n\n";
    }

    {
        using namespace ark::runtime;
        using namespace ark::core;
        ark::tests::files::ScopedTempDir tmp("ark_bench_result");
        const auto path = (tmp / "history.dat").string();
        HistoryService mem, disk(path);
        CompletedRunRecord record;
        record.song_id = "bench";
        record.score = 9800000;
        OnlineSyncIsolator iso;
        iso.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
        iso.begin_gameplay_session("bench");
        FmodAudioService audio;
        GameplayTimingService timing(&audio, &iso);
        timing.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
        ModManifest mod;
        mod.id = "bench.writer";
        mod.capabilities = ARK_CAP_TIMELINE_CONTROL;
        auto one = issue_owner(mod, Backend::Lua), other = issue_owner(mod, Backend::Lua);
        {
            OwnerScope writer(one);
            results.push_back(run_bench("Timeline single", 100, 10000, [&] {
                if (!timing.set_preserve_scroll_speed(true)) std::abort();
            }));
            results.push_back(run_bench("Timeline and audio", 100, 10000, [&] {
                if (!timing.set_clock_rate(0.75f)) std::abort();
            }));
        }
        {
            OwnerScope competitor(other);
            results.push_back(run_bench("Timeline conflict", 100, 10000, [&] {
                if (timing.set_clock_rate(0.5f)) std::abort();
            }));
        }
        one->revoke();
        other->revoke();
        results.push_back(run_bench("Acquire rate + release", 100, 10000, [&] {
            auto owner = issue_owner(mod, Backend::Lua);
            OwnerScope writer(owner);
            if (!timing.set_clock_rate(0.75f)) std::abort();
            owner->revoke();
        }));
        results.push_back(run_bench("Latch", 100, 10000, [&] { iso.mark_session_modified("bench"); }));
        int scene = 0;
        iso.begin_gameplay_session("bench", &scene);
        iso.bind_result_run(&scene, 1, 1, 2, 1);
        if (!iso.claim_result(1, "bench", 2, 1)) std::abort();
        results.push_back(run_bench("Settlement duplicate", 100, 10000, [&] {
            if (iso.claim_result(1, "bench", 2, 1)) std::abort();
        }));
        results.push_back(run_bench("Receipt snapshot", 100, 10000, [&] {
            if (!iso.result_receipt(1)) std::abort();
        }));
        results.push_back(run_bench("History memory", 100, 10000, [&] { (void)mem.record_run(record); }));
        results.push_back(run_bench("History disk", 5, 60, [&] { (void)disk.record_run(record); }));
        results.push_back(run_bench("History reopen", 5, 60, [&] {
            if (HistoryService(path).profile().total_plays != 65) std::abort();
        }));

        // A11 benchmarks: unified playback plan apply / rollback, clock drift & waveform budget
        {
            ark::tests::ProtectedRunIsolation a11_iso;
            MainThreadDispatcher a11_disp;
            a11_disp.bind_current_thread_as_main();
            FmodAudioService a11_audio(nullptr, &a11_disp, nullptr);
            a11_audio.bind_isolation(&a11_iso);
            a11_audio.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
            GameplayTimingService a11_timing(&a11_audio, &a11_iso, nullptr, &a11_disp);
            a11_timing.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
            int a11_scene = 1;
            a11_iso.begin_gameplay_session("bench_a11", &a11_scene);
            a11_iso.bind_result_run(&a11_scene, 1, 1, 2, 1);
            a11_timing.attach_scene(&a11_scene);
            a11_timing.bind_run(&a11_scene, 1);

            ModManifest bm;
            bm.id = "bench.a11";
            bm.capabilities = ARK_CAP_TIMELINE_CONTROL | ARK_CAP_AUDIO_CONTROL;
            auto b_owner = issue_owner(bm, Backend::Native);
            OwnerScope b_scope(b_owner);
            PlaybackPlanSpec ok_plan{};
            ok_plan.rate_op = PlaybackFieldOp::Set;
            ok_plan.rate_value = 0.75f;
            ok_plan.preserve_scroll_op = PlaybackFieldOp::Set;
            ok_plan.preserve_scroll_value = true;
            ok_plan.range_op = PlaybackFieldOp::Set;
            ok_plan.range_a_ms = 1000;
            ok_plan.range_b_ms = 8000;
            ok_plan.action = PlaybackAction::ApplyOnly;
            results.push_back(run_bench("A11 PlaybackPlan apply+confirm", 100, 5000, [&] {
                const auto r = a11_timing.apply_playback_plan(ok_plan);
                if (!r.ok) std::abort();
            }));
            a11_timing.set_fault_hook_for_test([](PlaybackFaultStage s) {
                return s == PlaybackFaultStage::AudioWrite;
            });
            results.push_back(run_bench("A11 PlaybackPlan apply+rollback", 50, 2000, [&] {
                const auto r = a11_timing.apply_playback_plan(ok_plan);
                if (r.ok || !r.rolled_back) std::abort();
            }));
            a11_timing.set_fault_hook_for_test({});
            (void)a11_timing.recover_playback(true);
            a11_timing.detach_scene(&a11_scene);
            b_owner->revoke();
        }
    }
    print_table(results);

    // A11 Clock/Audio Drift & Waveform Resource Budget Report
    {
        using namespace ark::runtime;
        std::cout << "=== A11 Clock/Audio Drift Simulation (600 polls per rate) ===\n";
        for (float rate : {0.75f, 1.00f, 1.50f, 2.25f}) {
            static int32_t g_sim_bgm_ms = 0;
            FmodAudioService sim_audio;
            AudioProviderApiTable ap{};
            ap.load_bgm = [](void*, const char*, int) {};
            ap.play_bgm = [](void*, bool, int, int) {};
            ap.unload_bgm = [](void*, int) {};
            ap.set_bgm_volume = [](void*, float, int) {};
            ap.get_bgm_position = [](void*, int) { return g_sim_bgm_ms; };
            ap.set_bgm_position = [](void*, int, int) {};
            ap.set_bgm_paused = [](void*, bool, int) {};
            sim_audio.bind_provider_table(ap, false);
            sim_audio.set_provider_override(&ap);

            AudioClockSync sync;
            std::vector<double> abs_drifts;
            abs_drifts.reserve(600);
            int corrections = 0;
            int drops = 0;
            int64_t mono_ms = 1000;
            double chart_ms = 500.0;
            double audio_ms = 500.0;
            for (int tick = 0; tick < 600; ++tick) {
                mono_ms += 250;
                const double ideal_step = 250.0 * static_cast<double>(rate);
                chart_ms += ideal_step;
                // Deterministic pseudo-jitter (+-4 ms) + small 1.2 ms/poll oscillator skew + 2 injected 900 ms outliers
                audio_ms += ideal_step + 1.2;
                const int jitter = ((tick * 17) % 9) - 4;
                const int outlier = (tick == 200 || tick == 450) ? 900 : 0;
                g_sim_bgm_ms = static_cast<int32_t>(std::llround(audio_ms)) + jitter + outlier;
                const int32_t corr = sync.poll(sim_audio, mono_ms, static_cast<int32_t>(std::llround(chart_ms)), 0, true, 1);
                if (corr != 0) {
                    ++corrections;
                    chart_ms += static_cast<double>(corr);
                }
                if (const auto snap = sync.snapshot(&sim_audio)) {
                    if (snap->rejected) ++drops;
                    else abs_drifts.push_back(std::fabs(static_cast<double>(snap->drift_ms)));
                }
            }
            std::sort(abs_drifts.begin(), abs_drifts.end());
            auto pct_d = [&](double q) -> double {
                if (abs_drifts.empty()) return 0.0;
                return abs_drifts[std::min(abs_drifts.size() - 1,
                                           static_cast<size_t>(q * static_cast<double>(abs_drifts.size() - 1)))];
            };
            std::cout << std::fixed << std::setprecision(2)
                      << "  rate=" << rate << "x | valid=" << abs_drifts.size()
                      << " | p50_drift_ms=" << pct_d(0.50)
                      << " | p95_drift_ms=" << pct_d(0.95)
                      << " | max_drift_ms=" << pct_d(1.0)
                      << " | corrections=" << corrections
                      << " | rejected_outliers=" << drops << "\n";
        }

        // Waveform cold / warm / cancel latency & post-release memory check
        ark::tests::files::ScopedTempDir wtmp("ark_bench_a11_wave");
        const auto wav = wtmp.path() / "bench.wav";
        {
            constexpr uint32_t samples = 16000;
            const uint32_t data_bytes = samples * 2u;
            std::ofstream ofs(wav, std::ios::binary | std::ios::trunc);
            auto w32 = [&](uint32_t v) { ofs.write(reinterpret_cast<const char*>(&v), 4); };
            auto w16 = [&](uint16_t v) { ofs.write(reinterpret_cast<const char*>(&v), 2); };
            ofs.write("RIFF", 4); w32(36u + data_bytes); ofs.write("WAVE", 4);
            ofs.write("fmt ", 4); w32(16); w16(1); w16(1); w32(8000); w32(16000); w16(2); w16(16);
            ofs.write("data", 4); w32(data_bytes);
            for (uint32_t i = 0; i < samples; ++i) {
                const int16_t v = static_cast<int16_t>((i % 32) * 512);
                ofs.write(reinterpret_cast<const char*>(&v), 2);
            }
        }
        MainThreadDispatcher wdisp;
        wdisp.bind_current_thread_as_main();
        FmodAudioService waudio(nullptr, &wdisp, nullptr);
        WaveformRequest wreq{};
        wreq.resolved_path = wav.generic_string();
        wreq.bins = 128;
        auto run_wave = [&]() -> std::pair<double, bool> {
            bool done = false, hit = false;
            const auto t0 = Clock::now();
            (void)waudio.extract_waveform("bench.wave", wreq, [&](uint64_t, const WaveformResult& r) {
                hit = r.cache_hit; done = true;
            });
            while (!done) { wdisp.drain(); }
            const double us = static_cast<double>(
                std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - t0).count());
            return {us, hit};
        };
        const auto [cold_us, cold_hit] = run_wave();
        const auto [warm_us, warm_hit] = run_wave();
        const size_t cache_entries = waudio.waveform_cache_size();
        const size_t cache_bytes = waudio.waveform_cache_bytes();
        std::cout << "=== A11 Waveform Latency & Budget ===\n"
                  << "  cold_us=" << cold_us << " (hit=" << cold_hit << ")"
                  << " | warm_us=" << warm_us << " (hit=" << warm_hit << ")"
                  << " | cache_entries=" << cache_entries
                  << " | cache_bytes=" << cache_bytes
                  << " | budget_bytes=" << (2u * 1024u * 1024u) << "\n\n";
    }

    std::cout << "=== Lua memory and callback counts (per-mod VMs) ===\n";
    std::cout << "  Total live Lua memory (system + user VMs): " << multi_mod_vm_bytes << " bytes, "
              << multi_mod_snapshot.size() << " active frame mods\n";
    if (!multi_mod_snapshot.empty()) {
        uint64_t total_frame_us = 0;
        uint64_t worst_frame_us = 0;
        uint64_t total_alloc = 0;
        for (const auto& m : multi_mod_snapshot) {
            total_frame_us += m.total_frame_time_us;
            worst_frame_us = std::max(worst_frame_us, m.max_frame_time_us);
            total_alloc += m.total_alloc_bytes;
        }
        std::cout << "  Per-mod frame callbacks: " << multi_mod_snapshot.front().frame_callback_count
                  << " | Sum total_frame_time_us: " << total_frame_us
                  << " us | Worst max_frame_time_us: " << worst_frame_us
                  << " us | Total alloc across run: " << total_alloc << " bytes\n";
    }
    return 0;
}
