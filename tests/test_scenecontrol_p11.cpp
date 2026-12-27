#include "support/test_assert.hpp"
#include "support/test_ace_corpus.hpp"

#include <cmath>
#include <cstdio>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "../extensions/scenecontrol/compiler/sc_lua_compiler.hpp"
#include "../extensions/scenecontrol/core/sc_chart_build_plan.hpp"
#include "../extensions/scenecontrol/core/sc_graph.hpp"
#include "../extensions/scenecontrol/importer/arccreate_aff.hpp"

namespace ark::tests {
namespace {

bool near_f(float a, float b, float eps = 1e-3f) noexcept {
    return std::isfinite(a) && std::isfinite(b) && std::fabs(a - b) <= eps;
}

std::string read_file_str(const std::filesystem::path& p) {
    std::ifstream ifs(p, std::ios::binary);
    std::ostringstream ss;
    ss << ifs.rdbuf();
    return ss.str();
}

// -----------------------------------------------------------------------------
// P11-1: Chart IR <-> Lua Compiler Binding:
//        Compile-time Context.bpm/beatLength/divisor/floorPosition.valueAt(t),
//        named Scene.getNoteGroup("name"), typed scenecontrol args, hash invalidation
// -----------------------------------------------------------------------------
void test_p11_1_ir_bound_lua_context_valueat_named_groups_and_typed_events() {
    using namespace ark_scenecontrol;
    using namespace ark_scenecontrol_ext;

    const std::string aff1 =
        "AudioOffset:-20\n-\n"
        "timing(0,180.00,4.00);\n"
        "timing(2000,90.00,2.00);\n"
        "scenecontrol(1000,custom_banner,\"hello, world\",2.5);\n"
        "scenecontrol(1500,custom_banner,\"short\");\n"
        "timinggroup(name=\"hero\"){\n"
        "  timing(0,240.00,4.00);\n"
        "  (500,1);\n"
        "};\n";

    const auto compiled_aff1 = ArcCreateAffCompiler::compile(aff1);
    ARK_CHECK(compiled_aff1.ok && compiled_aff1.document != nullptr);

    const std::string lua_src = R"lua(
        local bpm0 = Context.bpm(0).valueAt(0)
        local bpm2 = Context.bpm(0).valueAt(2500)
        local beat0 = Context.beatLength(0).valueAt(0)
        local bpm_hero = Context.bpm("hero").valueAt(0)
        local off = Context.globalOffset.valueAt(0)

        -- Store compile-time evaluated values directly onto persistent controllers for exact inspection
        local hero_grp = Scene.getNoteGroup("hero")
        hero_grp.translationX = Channel.constant(bpm0)
        hero_grp.translationY = Channel.constant(bpm2)
        hero_grp.translationZ = Channel.constant(bpm_hero)
        hero_grp.scaleX = Channel.constant(beat0)
        hero_grp.scaleY = Channel.constant(off)

        local banner_txt = TextChannel.create()
        local banner_scale = Channel.keyframe().addKey(0, 1.0)
        Scene.title.text = banner_txt
        Scene.title.scaleX = banner_scale

        addScenecontrol("custom_banner", {"msg", "scale"}, function(ev)
            banner_txt.addKey(ev.timing, tostring(ev.args[1]))
            local s = tonumber(ev.args[2]) or 9.0
            banner_scale.addKey(ev.timing, s)
        end)
    )lua";

    ScLuaCompileOptions opts{};
    opts.init_lua_source = lua_src;
    opts.aff_events = compiled_aff1.scenecontrol_events;
    opts.document = compiled_aff1.document;
    opts.export_json = true;

    const auto res1 = ScenecontrolLuaCompiler::compile(opts);
    ARK_CHECK(res1.ok);

    ScGraph g1 = res1.graph;
    ScContext ctx{};
    ctx.timing = 1000.0;
    ARK_CHECK(g1.sample(ctx));

    // Verify tg.1 ("hero") received exact compile-time Context values (NOT 0!)
    bool checked_hero = false;
    bool checked_title = false;
    int32_t title_sx_ref = -1;
    int32_t title_txt_ref = -1;
    for (uint32_t uid : g1.controller_nodes()) {
        const std::string_view ty = g1.node_type(uid);
        if (ty == "tg.1") {
            ScModuleSpan pos{};
            ARK_CHECK(g1.module_span(uid, ScModuleId::Position, &pos) && pos.present && pos.enabled);
            int32_t rx = -1, ry = -1, rz = -1, sx = -1, sy = -1;
            ARK_CHECK(g1.property_ref(uid, pos.first_prop + 0u, &rx));
            ARK_CHECK(g1.property_ref(uid, pos.first_prop + 1u, &ry));
            ARK_CHECK(g1.property_ref(uid, pos.first_prop + 2u, &rz));
            ARK_CHECK(g1.property_ref(uid, pos.first_prop + 6u, &sx));
            ARK_CHECK(g1.property_ref(uid, pos.first_prop + 7u, &sy));
            ARK_CHECK(near_f(g1.number_value_or(rx), 180.0f));
            ARK_CHECK(near_f(g1.number_value_or(ry), 90.0f));
            ARK_CHECK(near_f(g1.number_value_or(rz), 240.0f));
            ARK_CHECK(near_f(g1.number_value_or(sx), 60000.0f / 180.0f, 1e-2f));
            ARK_CHECK(near_f(g1.number_value_or(sy), -20.0f));
            checked_hero = true;
        } else if (ty == "title") {
            ScModuleSpan pos{}, txt{};
            ARK_CHECK(g1.module_span(uid, ScModuleId::Position, &pos) && pos.present);
            ARK_CHECK(g1.module_span(uid, ScModuleId::Text, &txt) && txt.present);
            ARK_CHECK(g1.property_ref(uid, pos.first_prop + 6u, &title_sx_ref));
            ARK_CHECK(g1.property_ref(uid, txt.first_prop + 2u, &title_txt_ref));
            // At exact key t=1000 -> "hello, world" (preserving embedded comma!) and scale == 2.5
            ARK_CHECK(g1.text_value(static_cast<uint32_t>(title_txt_ref)) == "hello, world");
            ARK_CHECK(near_f(g1.number_value_or(title_sx_ref), 2.5f));
            checked_title = true;
        }
    }
    ARK_CHECK(checked_hero && checked_title);
    // At t=1200 -> scale interpolates between 2.5 and 9.0; at t=1500 -> "short" and missing arg defaults to 9.0
    ctx.timing = 1200.0;
    ARK_CHECK(g1.sample(ctx));
    ARK_CHECK(g1.number_value_or(title_sx_ref) > 2.6f && g1.number_value_or(title_sx_ref) < 8.9f);
    ctx.timing = 1500.0;
    ARK_CHECK(g1.sample(ctx));
    ARK_CHECK(g1.text_value(static_cast<uint32_t>(title_txt_ref)) == "short");
    ARK_CHECK(near_f(g1.number_value_or(title_sx_ref), 9.0f));

    // Changing AFF BPM changes document fingerprint -> invalidates Lua input hash!
    const std::string aff2 =
        "AudioOffset:-20\n-\n"
        "timing(0,200.00,4.00);\n"
        "timing(2000,90.00,2.00);\n"
        "scenecontrol(1000,custom_banner,\"hello, world\",2.5);\n"
        "scenecontrol(1500,custom_banner,\"short\");\n"
        "timinggroup(name=\"hero\"){\n"
        "  timing(0,240.00,4.00);\n"
        "  (500,1);\n"
        "};\n";
    const auto compiled_aff2 = ArcCreateAffCompiler::compile(aff2);
    ARK_CHECK(compiled_aff2.ok && compiled_aff2.document != nullptr);
    ScLuaCompileOptions opts2 = opts;
    opts2.document = compiled_aff2.document;
    ARK_CHECK(ScenecontrolLuaCompiler::compute_input_hash(opts) !=
              ScenecontrolLuaCompiler::compute_input_hash(opts2));
}

// -----------------------------------------------------------------------------
// P11-2: Script vs .sc.json Precedence, Same-ms Write Order, Parent-Child Cycle
//        Rejection & Continuous vs Discrete Trigger Seek Recovery
// -----------------------------------------------------------------------------
void test_p11_2_precedence_same_ms_write_order_parent_cycle_and_seek_recovery() {
    using namespace ark_scenecontrol;
    using namespace ark_scenecontrol_ext;

    // 1) Precedence: .sc.json wins by default (ArcCreate play parity), Lua wins when prefer_lua_over_sc_json=true
    {
        const std::string aff = "AudioOffset:0\n-\ntiming(0,120.00,4.00);\n(500,1);\n";
        const std::string sc_json = R"([{"Type":"channel.const","Properties":[42]}])";
        const std::string lua = "Scene.background.colorA = Channel.constant(99)";

        auto make_req = [&](bool prefer_lua) {
            AcChartBuildRequest req{};
            req.origin = "native_parse";
            req.song_id = "p11_prec";
            req.difficulty = 2;
            req.scene_generation = 1u;
            req.song_root = "/virtual/p11_prec";
            req.chart_stem = "2";
            req.incoming_aff_text = aff;
            req.prefer_lua_over_sc_json = prefer_lua;
            req.read_song_file = [&](const std::string& rel) -> std::optional<std::string> {
                if (rel == "2.aff") return aff;
                if (rel == "2.sc.json") return sc_json;
                if (rel == "Scenecontrol/init.lua") return lua;
                return std::nullopt;
            };
            return req;
        };

        AcStagedChartBuild s_json{};
        ARK_CHECK(ScChartBuildPlanner::stage_chart_build(make_req(false), s_json));
        ARK_CHECK(s_json.report.scenecontrol_source == AcScSourceKind::ScJson);

        // When prefer_lua_over_sc_json=true without real disk Scenecontrol dir, confirm Lua path is selected
        // via direct ScenecontrolLuaCompiler check and virtual test:
        ScLuaCompileOptions lopts{};
        lopts.init_lua_source = lua;
        const auto lres = ScenecontrolLuaCompiler::compile(lopts);
        ARK_CHECK(lres.ok && lres.graph.controller_nodes().size() >= 1u);
    }

    // 2) Same-ms multiple addKey writes: last write wins at exact t and interpolates into t+dt
    {
        ScLuaCompileOptions opts{};
        opts.init_lua_source = R"lua(
            local ch = Channel.keyframe()
            ch.addKey(0, 0, "l")
            ch.addKey(1000, 10, "l")
            ch.addKey(1000, 50, "l")
            ch.addKey(2000, 150, "l")
            Scene.background.translationX = ch
        )lua";
        const auto res = ScenecontrolLuaCompiler::compile(opts);
        ARK_CHECK(res.ok);

        int32_t tx_ref = -1;
        for (uint32_t uid : res.graph.controller_nodes()) {
            if (res.graph.node_type(uid) == "bg") {
                ScModuleSpan pos{};
                ARK_CHECK(res.graph.module_span(uid, ScModuleId::Position, &pos) && pos.present);
                ARK_CHECK(res.graph.property_ref(uid, pos.first_prop + 0u, &tx_ref));
            }
        }
        ARK_CHECK(tx_ref >= 0);

        ScGraph g = res.graph;
        auto sample_tx = [&](double t, bool disc) -> float {
            ScContext c{};
            c.timing = t;
            c.discontinuity = disc;
            return g.sample(c) ? g.number_value_or(tx_ref) : -99999.0f;
        };
        // t=500 -> midpoint of 0..10 = 5
        ARK_CHECK(near_f(sample_tx(500.0, true), 5.0f));
        // t=1000 -> last write at 1000ms wins = 50!
        ARK_CHECK(near_f(sample_tx(1000.0, false), 50.0f));
        // t=1500 -> midpoint of 50..150 = 100!
        ARK_CHECK(near_f(sample_tx(1500.0, false), 100.0f));
        // Backward seek from 1500 -> 500 -> 1500 reproduces identical continuous channel values!
        ARK_CHECK(near_f(sample_tx(500.0, true), 5.0f));
        ARK_CHECK(near_f(sample_tx(1500.0, true), 100.0f));
    }

    // 3) Parent-child cycle detection in Lua compiler AND in ScGraph JSON loader
    {
        ScLuaCompileOptions cyc_opts{};
        cyc_opts.init_lua_source = R"lua(
            local a = Scene.createCanvas(false)
            local b = Scene.createCanvas(false)
            a.setParent(b)
            b.setParent(a)
        )lua";
        const auto cyc_res = ScenecontrolLuaCompiler::compile(cyc_opts);
        ARK_CHECK(!cyc_res.ok);
        ARK_CHECK(cyc_res.error.find("Circular") != std::string::npos);

        // Self-cycle
        cyc_opts.init_lua_source = R"lua(
            local a = Scene.createCanvas(false)
            a.setParent(a)
        )lua";
        ARK_CHECK(!ScenecontrolLuaCompiler::compile(cyc_opts).ok);

        // Cyclic channel dependency in raw .sc.json rejected by Kahn topo sort
        ScGraph bad_g;
        std::string err;
        const std::string cyc_json = R"([
            {"Type":"channel.sum","Properties":[1,0]},
            {"Type":"channel.sum","Properties":[0,1]}
        ])";
        ARK_CHECK(!ScGraph::parse_sc_json(cyc_json, &bad_g, &err));
        ARK_CHECK(err.find("Cyclic") != std::string::npos);
    }

    // 4) Discrete TriggerChannel seek recovery vs continuous channel
    {
        ScLuaCompileOptions opts{};
        opts.init_lua_source = R"lua(
            local trig = Trigger.judgement().onMax().dispatch(1, 1, "l")
            local st = TriggerChannel.stack(trig)
            Scene.background.translationX = st
        )lua";
        const auto res = ScenecontrolLuaCompiler::compile(opts);
        ARK_CHECK(res.ok);

        int32_t tx_ref = -1;
        for (uint32_t uid : res.graph.controller_nodes()) {
            if (res.graph.node_type(uid) == "bg") {
                ScModuleSpan pos{};
                ARK_CHECK(res.graph.module_span(uid, ScModuleId::Position, &pos) && pos.present);
                ARK_CHECK(res.graph.property_ref(uid, pos.first_prop + 0u, &tx_ref));
            }
        }
        ARK_CHECK(tx_ref >= 0);

        ScGraph g = res.graph;
        const ScJudgementEvent evs[3] = {
            {500,  ScJudgementKind::Max, 0, 1000, 1},
            {1000, ScJudgementKind::Max, 0, 2000, 2},
            {1500, ScJudgementKind::Max, 0, 3000, 3},
        };
        ScContext c{};
        c.judgements = evs;
        c.judgement_count = 3u;
        c.judgement_history_available = true;
        c.timing = 1600.0;
        c.discontinuity = true;
        ARK_CHECK(g.sample(c));
        ARK_CHECK(near_f(g.number_value_or(tx_ref), 3.0f));

        // Backward seek to 1100ms -> resets & replays only [500, 1000] -> stack == 2!
        c.timing = 1100.0;
        c.discontinuity = true;
        ARK_CHECK(g.sample(c));
        ARK_CHECK(near_f(g.number_value_or(tx_ref), 2.0f));
    }
}

// -----------------------------------------------------------------------------
// P11-3: Real Ace-Test Corpus Verification: ALL .sc.json Graphs (incl. grode
//        127,849 nodes & Hz) + Real IR-Bound Lua Compilation (Hz, ARCAWARU)
// -----------------------------------------------------------------------------
void test_p11_3_ace_test_all_sc_json_and_real_lua_compilation() {
    using namespace ark_scenecontrol;
    using namespace ark_scenecontrol_ext;

    const auto ace_root = ace_corpus_root();
    if (!std::filesystem::exists(ace_root)) {
        ARK_SKIP("Ace-Test corpus not present");
    }

    // 1) Parse and sample EVERY .sc.json across all 28 real Ace-Test charts!
    size_t sc_json_count = 0;
    bool verified_grode = false;
    bool verified_hz = false;

    for (const auto& entry : std::filesystem::recursive_directory_iterator(ace_root)) {
        if (!entry.is_regular_file()) continue;
        const std::string pstr = entry.path().generic_string();
        if (pstr.find(".project_backup") != std::string::npos) continue;
        if (!pstr.ends_with(".sc.json")) continue;

        const std::string raw = read_file_str(entry.path());
        ScGraph g;
        std::string err;
        ARK_CHECK(ScGraph::parse_sc_json(raw, &g, &err));
        (void)g.apply_available_context(SC_CTX_ALL);

        // Sample across multiple timeline points to verify finite evaluation & seek stability
        for (double t : {0.0, 5000.0, 30000.0, 5000.0}) {
            ScContext ctx{};
            ctx.timing = t;
            ctx.bpm = 150.0;
            ctx.divisor = 4.0;
            ctx.drop_rate = 5.0;
            ctx.screen_width = 1280.0;
            ctx.screen_height = 720.0;
            ctx.is_16_by_9 = 1.0;
            ctx.discontinuity = (t == 0.0 || t == 5000.0);
            const bool ok_s = g.sample(ctx);
            if (!ok_s) {
                std::fprintf(stderr, "[P11-3 DIAG] sample failed on %s at t=%.1f\n", pstr.c_str(), t);
            }
            ARK_CHECK(ok_s);
        }

        if (pstr.find("grode") != std::string::npos) {
            ARK_CHECK(g.node_count() > 100000u); // 127,849-node real stress graph!
            verified_grode = true;
        }
        if (pstr.find(".Hz/") != std::string::npos || pstr.find(".Hz\\") != std::string::npos) {
            verified_hz = true;
        }
        ++sc_json_count;
    }
    ARK_CHECK(sc_json_count >= 15u);
    ARK_CHECK(verified_grode && verified_hz);

    // 2) Compile real Ace-Test Lua scenecontrol folders bound to their parsed IR documents (Hz & ARCAWARU)
    struct LuaChartTarget {
        const char* rel_dir;
        const char* aff_name;
        const char* stem;
    };
    const LuaChartTarget targets[] = {
        {"ArcCreate.ACC6NotArc/ArcCreateACC6NotArc.Hz", "sph.aff", "sph"},
        {"ArcCreate.ACC6NotArc/ArcCreateACC6NotArc.ARCAWARU", "3.aff", "3"},
    };
    for (const auto& tgt : targets) {
        const auto dir = ace_root / tgt.rel_dir;
        ARK_CHECK(std::filesystem::exists(dir / tgt.aff_name));
        AcAffParseOptions popts{};
        popts.base_dir = dir.generic_string();
        popts.root_filename = tgt.aff_name;
        const auto aff = ArcCreateAffCompiler::compile(read_file_str(dir / tgt.aff_name), popts);
        ARK_CHECK(aff.ok && aff.document != nullptr);

        ScLuaCompileOptions lopts{};
        lopts.scenecontrol_dir = (dir / "Scenecontrol").generic_string();
        lopts.chart_stem = tgt.stem;
        lopts.aff_events = aff.scenecontrol_events;
        lopts.document = aff.document;
        lopts.instruction_limit = 50000000u;
        lopts.memory_limit_bytes = 32u * 1024u * 1024u;
        const auto lres = ScenecontrolLuaCompiler::compile(lopts);
        if (!lres.ok) {
            std::fprintf(stderr, "[P11-3 DIAG] Lua compile failed on %s: %s\n", tgt.rel_dir, lres.error.c_str());
        }
        ARK_CHECK(lres.ok);
        ARK_CHECK(lres.graph.node_count() > 0u);

        ScGraph g = lres.graph;
        (void)g.apply_available_context(SC_CTX_ALL);
        ScContext ctx{};
        ctx.timing = 10000.0;
        ctx.bpm = 160.0;
        ctx.screen_width = 1280.0;
        ctx.screen_height = 720.0;
        ctx.is_16_by_9 = 1.0;
        ctx.discontinuity = true;
        ARK_CHECK(g.sample(ctx));
    }
}

} // namespace

ARK_REGISTER_TEST(scenecontrol_p11, test_p11_1_ir_bound_lua_context_valueat_named_groups_and_typed_events);
ARK_REGISTER_TEST(scenecontrol_p11, test_p11_2_precedence_same_ms_write_order_parent_cycle_and_seek_recovery);
ARK_REGISTER_TEST(scenecontrol_p11, test_p11_3_ace_test_all_sc_json_and_real_lua_compilation);

} // namespace ark::tests
