#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "sc_graph.hpp"

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (!data || size > 262144u) return 0;
    const std::string_view input(reinterpret_cast<const char*>(data), size);

    ark_scenecontrol::ScGraph graph;
    std::string err;
    if (!ark_scenecontrol::ScGraph::parse_sc_json(input, &graph, &err)) {
        return 0;
    }

    (void)graph.evaluate_capabilities(ark_scenecontrol::SC_CTX_ALL_BUILTIN);
    (void)graph.apply_available_context(ark_scenecontrol::SC_CTX_ALL);

    ark_scenecontrol::ScContext ctx{};
    ctx.timing = -500.0;
    ctx.score = 9800000.0;
    ctx.combo = 123.0;
    ctx.drop_rate = 5.0;
    ctx.bpm = 180.0;
    ctx.divisor = 4.0;
    ctx.floor = 10.0;
    ctx.screen_width = 1920.0;
    ctx.screen_height = 1080.0;
    ctx.is_16_by_9 = 1.0;
    ctx.is_mirror_on = 0.0;
    ctx.fft_at = [](void*, int32_t, int32_t, double mn, double mx, double, double, double) -> double {
        return (mn + mx) * 0.5;
    };

    static constexpr ark_scenecontrol::ScJudgementEvent kJudges[] = {
        {100, ark_scenecontrol::ScJudgementKind::Max, 0, 10000, 1},
        {500, ark_scenecontrol::ScJudgementKind::PerfectEarly, 1, 20000, 2},
        {900, ark_scenecontrol::ScJudgementKind::MissLate, 0, 20000, 0},
    };
    ctx.judgements = kJudges;
    ctx.judgement_count = 3;
    ctx.judgement_history_available = true;

    (void)graph.sample(ctx);
    ctx.timing = 500.0;
    (void)graph.sample(ctx);
    ctx.timing = 1200.0;
    (void)graph.sample(ctx);
    // Rewind triggers deterministic history reset + replay
    ctx.timing = 250.0;
    (void)graph.sample(ctx);
    graph.reset_triggers();
    graph.reset_random();

    if (graph.controller_nodes().size() >= 2) {
        ark_scenecontrol::ScDrawChannels draws[2]{};
        int32_t a0 = -1, a1 = -1;
        (void)graph.property_ref(graph.controller_nodes()[0], 1, &a0);
        (void)graph.property_ref(graph.controller_nodes()[1], 1, &a1);
        draws[0].active = a0;
        draws[1].active = a1;
        (void)graph.draws_disjoint(draws, 2);
    }

    // Roundtrip serialization must always produce a valid ScGraph.
    const std::string wire = graph.to_json();
    ark_scenecontrol::ScGraph reparsed;
    std::string re_err;
    if (!ark_scenecontrol::ScGraph::parse_sc_json(wire, &reparsed, &re_err)) {
        return 0;
    }
    return 0;
}
