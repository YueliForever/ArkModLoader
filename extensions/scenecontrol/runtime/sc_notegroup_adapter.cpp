#include "sc_notegroup_adapter.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstring>
#include <limits>

namespace ark_scenecontrol_ext {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kDegToRad = kPi / 180.0;

constexpr uint32_t kPoseMask =
    (1u << 1) | (1u << 2) | (1u << 3) |
    (1u << 4) | (1u << 5) | (1u << 6) |
    (1u << 7) | (1u << 8) | (1u << 9);
constexpr uint32_t kColorMask =
    (1u << 10) | (1u << 11) | (1u << 12) | (1u << 13) |
    (1u << 14) | (1u << 15) | (1u << 16);
constexpr uint32_t kAngleMask = (1u << 17) | (1u << 18);
constexpr uint32_t kIndividualMask =
    (1u << 19) | (1u << 20) | (1u << 21) |
    (1u << 22) | (1u << 23) | (1u << 24);
constexpr uint32_t kDropRateMask = (1u << 25);

void mat4_identity(float out[16]) noexcept {
    std::memset(out, 0, 16 * sizeof(float));
    out[0] = out[5] = out[10] = out[15] = 1.0f;
}

bool is_valid_float_d(double v) noexcept {
    return std::isfinite(v) &&
           v >= -static_cast<double>(std::numeric_limits<float>::max()) &&
           v <= static_cast<double>(std::numeric_limits<float>::max());
}

bool parse_tg_group_id(std::string_view type, uint32_t& out_id) noexcept {
    if (!type.empty() && type.front() == '$') type.remove_prefix(1);
    if (!type.starts_with("tg.")) return false;
    type.remove_prefix(3);
    if (type.empty()) return false;
    uint32_t parsed = 0;
    const auto [ptr, ec] = std::from_chars(type.data(), type.data() + type.size(), parsed);
    if (ec != std::errc{} || ptr != type.data() + type.size()) return false;
    if (parsed >= ARK_NOTE_GROUP_MAX_GROUPS) return false;
    out_id = parsed;
    return true;
}

} // namespace

void unity_rotation_basis_col_major(double rx_deg,
                                    double ry_deg,
                                    double rz_deg,
                                    bool world_space,
                                    double out_r9[9]) noexcept {
    if (rx_deg == 0.0 && ry_deg == 0.0 && rz_deg == 0.0) {
        std::memset(out_r9, 0, 9 * sizeof(double));
        out_r9[0] = out_r9[4] = out_r9[8] = 1.0;
        return;
    }
    const double x = rx_deg * kDegToRad;
    const double y = ry_deg * kDegToRad;
    const double z = rz_deg * kDegToRad;
    const double sx = std::sin(x), cx = std::cos(x);
    const double sy = std::sin(y), cy = std::cos(y);
    const double sz = std::sin(z), cz = std::cos(z);
    const double sign = world_space ? -1.0 : 1.0;

    // Unity Z-X-Y Euler column-major basis, conjugated by Sx when world_space == true
    out_r9[0] = cy * cz + sy * sx * sz;
    out_r9[1] = sign * cx * sz;
    out_r9[2] = sign * (-sy * cz + cy * sx * sz);
    out_r9[3] = sign * (-cy * sz + sy * sx * cz);
    out_r9[4] = cx * cz;
    out_r9[5] = sy * sz + cy * sx * cz;
    out_r9[6] = sign * sy * cx;
    out_r9[7] = -sx;
    out_r9[8] = cy * cx;
}

bool build_cocos_notegroup_matrix(double tx, double ty, double tz,
                                  double rx_deg, double ry_deg, double rz_deg,
                                  double sx, double sy, double sz,
                                  const float* parent_mat16,
                                  float out_mat16[16]) noexcept {
    double r[9]{};
    unity_rotation_basis_col_major(rx_deg, ry_deg, rz_deg, /*world_space=*/true, r);
    const double scale[3] = {sx, sy, sz};
    double m[16]{};
    for (int col = 0; col < 3; ++col) {
        for (int row = 0; row < 3; ++row) {
            m[col * 4 + row] = r[col * 3 + row] * scale[col];
        }
    }
    m[12] = -100.0 * tx;
    m[13] =  100.0 * ty;
    m[14] =  100.0 * tz;
    m[15] = 1.0;

    for (int col = 0; col < 4; ++col) {
        for (int row = 0; row < 4; ++row) {
            double v = m[col * 4 + row];
            if (parent_mat16) {
                v = 0.0;
                for (int k = 0; k < 4; ++k) {
                    v += static_cast<double>(parent_mat16[k * 4 + row]) * m[col * 4 + k];
                }
            }
            if (!is_valid_float_d(v)) return false;
            out_mat16[col * 4 + row] = static_cast<float>(v);
        }
    }
    return true;
}

bool build_cocos_individual_matrix(double rx_deg, double ry_deg, double rz_deg,
                                   double sx, double sy, double sz,
                                   float out_mat16[16]) noexcept {
    mat4_identity(out_mat16);
    double r[9]{};
    unity_rotation_basis_col_major(rx_deg, ry_deg, rz_deg, /*world_space=*/true, r);
    const double scale[3] = {sx, sy, sz};
    for (int col = 0; col < 3; ++col) {
        for (int row = 0; row < 3; ++row) {
            const double v = r[col * 3 + row] * scale[col];
            if (!is_valid_float_d(v)) return false;
            out_mat16[col * 4 + row] = static_cast<float>(v);
        }
    }
    return true;
}

void synthesize_arccreate_rgba_hsv(float r_255, float g_255, float b_255, float a_255,
                                   float dh_deg, float ds, float dv,
                                   float out_rgba[4],
                                   float* out_arc_gain) noexcept {
    const float r = r_255 / 255.0f;
    const float g = g_255 / 255.0f;
    const float b = b_255 / 255.0f;
    const float a_raw = a_255 / 255.0f;
    out_rgba[3] = std::clamp(a_raw, 0.0f, 1.0f);
    if (out_arc_gain) {
        *out_arc_gain = (a_raw > 1.0f && std::isfinite(a_raw)) ? a_raw : 1.0f;
    }

    if (dh_deg == 0.0f && ds == 0.0f && dv == 0.0f &&
        r >= 0.0f && r <= 1.0f && g >= 0.0f && g <= 1.0f && b >= 0.0f && b <= 1.0f) {
        out_rgba[0] = r;
        out_rgba[1] = g;
        out_rgba[2] = b;
        return;
    }

    // Matches ArcCreate / Unity 2022.3 RGBToHSV + HSVToRGB (including sector -1 wrap)
    float hi = 0.0f, lo1 = 0.0f, lo2 = 0.0f, offset = 0.0f;
    if (b > g && b > r) {
        hi = b; lo1 = r; lo2 = g; offset = 4.0f;
    } else if (g > r) {
        hi = g; lo1 = b; lo2 = r; offset = 2.0f;
    } else {
        hi = r; lo1 = g; lo2 = b; offset = 0.0f;
    }

    float h = 0.0f, s = 0.0f;
    if (hi != 0.0f) {
        const float delta = hi - std::min(lo1, lo2);
        if (delta != 0.0f) {
            s = delta / hi;
            h = (offset + (lo1 - lo2) / delta) / 6.0f;
        }
        if (h < 0.0f) h += 1.0f;
    }

    s = std::clamp(s + ds, 0.0f, 1.0f);
    const float v = std::clamp(hi + dv, 0.0f, 1.0f);
    if (s <= 0.0f || v <= 0.0f) {
        out_rgba[0] = out_rgba[1] = out_rgba[2] = v;
        return;
    }

    const float h_deg = static_cast<float>(std::fmod(static_cast<double>(h) * 360.0 + static_cast<double>(dh_deg), 360.0));
    const float sector = (h_deg / 360.0f) * 6.0f;
    int n = static_cast<int>(std::floor(sector));
    if (n < -1) {
        out_rgba[0] = out_rgba[1] = out_rgba[2] = 0.0f;
        return;
    }
    const float t = sector - static_cast<float>(n);
    const float m = v * (1.0f - s);
    const float down = v * (1.0f - s * t);
    const float up = v * (1.0f - s * (1.0f - t));
    if (n == -1) n = 5;
    else if (n == 6) n = 0;

    switch (n) {
        case 0: out_rgba[0] = v;    out_rgba[1] = up;   out_rgba[2] = m;    break;
        case 1: out_rgba[0] = down; out_rgba[1] = v;    out_rgba[2] = m;    break;
        case 2: out_rgba[0] = m;    out_rgba[1] = v;    out_rgba[2] = up;   break;
        case 3: out_rgba[0] = m;    out_rgba[1] = down; out_rgba[2] = v;    break;
        case 4: out_rgba[0] = up;   out_rgba[1] = m;    out_rgba[2] = v;    break;
        default: out_rgba[0] = v;   out_rgba[1] = m;    out_rgba[2] = down; break;
    }
}

uint32_t build_static_notegroup_flags(const AcTimingGroupProps& props,
                                      bool player_forced_theme) noexcept {
    uint32_t flags = 0;
    if (props.no_arc_cap) flags |= ARK_NOTE_GROUP_STATIC_NO_ARC_CAP;
    if (props.no_height_indicator) flags |= ARK_NOTE_GROUP_STATIC_NO_HEIGHT_INDICATOR;
    if (props.no_head) flags |= ARK_NOTE_GROUP_STATIC_NO_HEAD;
    if (props.no_shadow) flags |= ARK_NOTE_GROUP_STATIC_NO_SHADOW;
    if (props.no_connection) flags |= ARK_NOTE_GROUP_STATIC_NO_CONNECTION;
    if (props.no_input) flags |= ARK_NOTE_GROUP_STATIC_NO_INPUT;
    if (props.ignore_mirror) flags |= ARK_NOTE_GROUP_STATIC_IGNORE_MIRROR;
    if (props.fading_holds) flags |= ARK_NOTE_GROUP_STATIC_FADING_HOLDS;
    if (props.no_clip) flags |= ARK_NOTE_GROUP_STATIC_NO_CLIP;

    // Player global forced theme takes priority over per-group light/conflict side overrides
    if (!player_forced_theme) {
        if (props.side_override == AcSideOverride::Light) {
            flags |= ARK_NOTE_GROUP_STATIC_LIGHT;
        } else if (props.side_override == AcSideOverride::Conflict) {
            flags |= ARK_NOTE_GROUP_STATIC_CONFLICT;
        }
    }
    return flags;
}

ScNoteGroupAdapter::~ScNoteGroupAdapter() {
    end_session();
}

void ScNoteGroupAdapter::bind_host_api(const ArkModContext* ctx, const ArkNoteGroupRenderAPI* api) noexcept {
    if (session_id_ != 0 && (ctx_ != ctx || api_ != api)) {
        end_session();
    }
    ctx_ = ctx;
    api_ = api;
}

void ScNoteGroupAdapter::set_arc_palette_entries(std::span<const ArkArcColorEntry> entries) {
    palette_.assign(entries.begin(), entries.end());
    palette_uploaded_ = false;
    if (!palette_.empty()) has_any_work_ = true;
}

void ScNoteGroupAdapter::set_depth_clip_config(uint32_t clip_mask, const float entrance_plane[4]) noexcept {
    depth_clip_mask_ = clip_mask;
    if (entrance_plane) {
        std::memcpy(entrance_plane_.data(), entrance_plane, 4 * sizeof(float));
    } else {
        entrance_plane_ = {0.0f, 0.0f, 0.0f, 0.0f};
    }
    has_depth_clip_ = (clip_mask != ARK_NOTE_DEPTH_CLIP_NONE);
    depth_clip_uploaded_ = false;
    if (has_depth_clip_) has_any_work_ = true;
}

void ScNoteGroupAdapter::prepare(const AcAffCompileResult* aff,
                                 const ark_scenecontrol::ScGraph* graph,
                                 uint32_t min_group_count,
                                 bool player_forced_theme) {
    end_session();
    static_groups_.clear();
    entries_.clear();
    forced_theme_ = player_forced_theme;
    has_any_work_ = !palette_.empty() || has_depth_clip_;
    uint32_t max_gid = min_group_count > 0 ? (min_group_count - 1u) : 0u;

    // 1. Collect static AFF timing group attributes (effective even with NO .sc.json / Lua!)
    if (aff) {
        for (const auto& tg : aff->timing_groups) {
            if (tg.id < 0 || static_cast<uint32_t>(tg.id) >= ARK_NOTE_GROUP_MAX_GROUPS) continue;
            const uint32_t gid = static_cast<uint32_t>(tg.id);
            max_gid = std::max(max_gid, gid);
            const uint32_t sflags = build_static_notegroup_flags(tg.props, /*player_forced_theme=*/false);
            const uint32_t theme_mask = player_forced_theme
                ? ~(ARK_NOTE_GROUP_STATIC_LIGHT | ARK_NOTE_GROUP_STATIC_CONFLICT) : ~0u;
            const bool has_ang = tg.props.has_angle_x || tg.props.has_angle_y;
            const bool has_dr = tg.props.has_drop_rate && std::isfinite(tg.props.drop_rate);
            if (sflags != 0 || has_ang || has_dr) {
                StaticGroupEntry se{};
                se.group_id = gid;
                se.static_flags = sflags;
                se.angle_x = tg.props.angle_x;
                se.angle_y = tg.props.angle_y;
                se.drop_rate = tg.props.drop_rate;
                se.has_angle = has_ang;
                se.has_drop_rate = has_dr;
                static_groups_.push_back(se);
                if ((sflags & theme_mask) != 0 || has_ang || has_dr) {
                    has_any_work_ = true;
                }
            }
        }
    }

    // 2. Bind runnable tg.<id> controllers from ScGraph
    if (graph) {
        struct RawBinding {
            uint32_t node_id = 0;
            uint32_t parent_node_id = ark_scenecontrol::kInvalidNode;
            BoundGroupController ctrl{};
        };
        std::vector<RawBinding> raw;
        for (uint32_t uid : graph->controller_nodes()) {
            if (!graph->node_is_runnable(uid)) continue;
            uint32_t gid = 0;
            if (!parse_tg_group_id(graph->node_type(uid), gid)) continue;
            max_gid = std::max(max_gid, gid);

            RawBinding rb{};
            rb.node_id = uid;
            rb.ctrl.node_id = uid;
            rb.ctrl.group_id = gid;
            for (auto& r : rb.ctrl.input_refs) r = ark_scenecontrol::kInvalidNode;
            mat4_identity(rb.ctrl.cached_state.matrix);
            mat4_identity(rb.ctrl.cached_state.individual);
            rb.ctrl.cached_state.struct_size = static_cast<uint32_t>(sizeof(ArkNoteGroupRenderState));
            rb.ctrl.cached_state.color[0] = 1.0f;
            rb.ctrl.cached_state.color[1] = 1.0f;
            rb.ctrl.cached_state.color[2] = 1.0f;
            rb.ctrl.cached_state.color[3] = 1.0f;
            rb.ctrl.cached_state.arc_gain = 1.0f;
            rb.ctrl.cached_state.visible = 1u;

            int32_t parent_ref = -1;
            if (graph->property_ref(uid, 0, &parent_ref) && parent_ref >= 0) {
                rb.parent_node_id = static_cast<uint32_t>(parent_ref);
            }

            auto bind_input = [&](InputSlot slot, size_t prop_idx) {
                int32_t ref = -1;
                if (graph->property_ref(uid, prop_idx, &ref) && ref >= 0) {
                    const uint32_t rid = static_cast<uint32_t>(ref);
                    rb.ctrl.input_refs[slot] = rid;
                    rb.ctrl.input_mask |= (1u << slot);
                    if (graph->channel_varies(rid)) {
                        rb.ctrl.varying_mask |= (1u << slot);
                    }
                }
            };

            bind_input(IN_ACTIVE, 1);
            rb.ctrl.base_state_flags |= ARK_NOTE_GROUP_STATE_VISIBILITY;

            ark_scenecontrol::ScModuleSpan pos_span{};
            if (graph->module_span(uid, ark_scenecontrol::ScModuleId::Position, &pos_span) &&
                pos_span.present && pos_span.enabled && pos_span.prop_count >= 9) {
                rb.ctrl.base_state_flags |= ARK_NOTE_GROUP_STATE_MATRIX;
                for (uint32_t k = 0; k < 9; ++k) {
                    bind_input(static_cast<InputSlot>(IN_TX + k),
                               static_cast<size_t>(pos_span.first_prop) + k);
                }
            }

            ark_scenecontrol::ScModuleSpan col_span{};
            if (graph->module_span(uid, ark_scenecontrol::ScModuleId::Color, &col_span) &&
                col_span.present && col_span.enabled && col_span.prop_count >= 7) {
                rb.ctrl.base_state_flags |= ARK_NOTE_GROUP_STATE_COLOR | ARK_NOTE_GROUP_STATE_ARC_GAIN;
                for (uint32_t k = 0; k < 7; ++k) {
                    bind_input(static_cast<InputSlot>(IN_CR + k),
                               static_cast<size_t>(col_span.first_prop) + k);
                }
            }

            ark_scenecontrol::ScModuleSpan ng_span{};
            if (graph->module_span(uid, ark_scenecontrol::ScModuleId::NoteGroup, &ng_span) &&
                ng_span.present && ng_span.enabled && ng_span.prop_count >= 8) {
                rb.ctrl.base_state_flags |= ARK_NOTE_GROUP_STATE_ANGLE | ARK_NOTE_GROUP_STATE_INDIVIDUAL;
                bind_input(IN_ANGLE_X, static_cast<size_t>(ng_span.first_prop) + 0u);
                bind_input(IN_ANGLE_Y, static_cast<size_t>(ng_span.first_prop) + 1u);
                for (uint32_t k = 0; k < 6; ++k) {
                    bind_input(static_cast<InputSlot>(IN_IND_RX + k),
                               static_cast<size_t>(ng_span.first_prop) + 2u + k);
                }
            }

            ark_scenecontrol::ScModuleSpan dr_span{};
            if (graph->module_span(uid, ark_scenecontrol::ScModuleId::DropRate, &dr_span) &&
                dr_span.present && dr_span.enabled && dr_span.prop_count >= 1) {
                rb.ctrl.base_state_flags |= ARK_NOTE_GROUP_STATE_DROPRATE;
                bind_input(IN_DROPRATE, dr_span.first_prop);
            }

            // Merge any static AFF flags for this timing group onto this controller
            for (auto& se : static_groups_) {
                if (se.group_id == gid) {
                    se.has_dynamic_controller = true;
                    if (se.static_flags != 0) {
                        rb.ctrl.base_state_flags |= ARK_NOTE_GROUP_STATE_STATIC_FLAGS;
                        rb.ctrl.cached_state.static_flags = se.static_flags;
                    }
                    if (se.has_angle) {
                        rb.ctrl.base_state_flags |= ARK_NOTE_GROUP_STATE_ANGLE;
                        rb.ctrl.aff_angle_x = se.angle_x;
                        rb.ctrl.aff_angle_y = se.angle_y;
                    }
                    if (se.has_drop_rate) {
                        // GroupProperties.DropRateSC checks NaN, so zero and negative rates are explicit.
                        rb.ctrl.has_aff_drop_rate = true;
                        rb.ctrl.aff_drop_rate = se.drop_rate;
                        rb.ctrl.base_state_flags |= ARK_NOTE_GROUP_STATE_DROPRATE;
                    }
                    break;
                }
            }

            raw.push_back(std::move(rb));
            has_any_work_ = true;
        }

        // Order entries parent-before-child so parent group matrix is always fresh
        std::vector<uint8_t> placed(raw.size(), 0);
        std::vector<int32_t> node_to_entry(raw.size(), -1);
        entries_.reserve(raw.size());
        auto find_raw_by_node = [&](uint32_t nid) -> int32_t {
            for (size_t i = 0; i < raw.size(); ++i) {
                if (raw[i].node_id == nid) return static_cast<int32_t>(i);
            }
            return -1;
        };
        auto place = [&](auto& self, size_t idx, int depth) -> int32_t {
            if (placed[idx] == 2) return node_to_entry[idx];
            if (placed[idx] == 1 || depth > 32) return -1;
            placed[idx] = 1;
            int32_t p_entry = -1;
            if (raw[idx].parent_node_id != ark_scenecontrol::kInvalidNode) {
                const int32_t p_raw = find_raw_by_node(raw[idx].parent_node_id);
                if (p_raw >= 0) p_entry = self(self, static_cast<size_t>(p_raw), depth + 1);
            }
            raw[idx].ctrl.parent_entry_idx = p_entry;
            const int32_t out_idx = static_cast<int32_t>(entries_.size());
            entries_.push_back(raw[idx].ctrl);
            node_to_entry[idx] = out_idx;
            placed[idx] = 2;
            return out_idx;
        };
        for (size_t i = 0; i < raw.size(); ++i) {
            (void)place(place, i, 0);
        }
    }

    group_count_ = std::min<uint32_t>(max_gid + 1u, ARK_NOTE_GROUP_MAX_GROUPS);
}

void ScNoteGroupAdapter::stage_build_palette(std::string_view song_id,
                                             int32_t difficulty,
                                             uint64_t scene_generation) noexcept {
    if (!api_ || !ctx_) return;
    if (ARK_API_HAS_FIELD(api_, ArkNoteGroupRenderAPI, stage_chart_build_palette) &&
        api_->stage_chart_build_palette) {
        ArkChartBuildPaletteDesc desc{};
        desc.struct_size = static_cast<uint32_t>(sizeof(desc));
        desc.difficulty = difficulty;
        desc.scene_generation = scene_generation;
        std::string id_copy(song_id);
        desc.song_id = id_copy.empty() ? nullptr : id_copy.c_str();
        const ArkNoteGroupRenderStatus st = api_->stage_chart_build_palette(
            ctx_, &desc, palette_.empty() ? nullptr : palette_.data(), palette_.size());
        if (st == ARK_NOTE_GROUP_OK) {
            palette_uploaded_ = !palette_.empty();
        }
        return;
    }
    if (!palette_.empty()) ensure_session_started_and_upload_static();
}

void ScNoteGroupAdapter::clear_build_palette() noexcept {
    if (!api_ || !ctx_) return;
    if (ARK_API_HAS_FIELD(api_, ArkNoteGroupRenderAPI, stage_chart_build_palette) &&
        api_->stage_chart_build_palette) {
        (void)api_->stage_chart_build_palette(ctx_, nullptr, nullptr, 0u);
    }
}

void ScNoteGroupAdapter::set_player_forced_theme(bool forced) noexcept {
    if (forced_theme_ == forced) return;
    forced_theme_ = forced;
    if (!static_groups_.empty()) has_any_work_ = true;
    for (auto& group : static_groups_) group.pushed = false;
    for (auto& entry : entries_) entry.sampled = false;
}

void ScNoteGroupAdapter::ensure_session_started_and_upload_static() noexcept {
    if (!api_ || !ctx_) return;
    if (session_id_ == 0 && api_->begin_group_session) {
        const uint32_t count = std::max(group_count_, 1u);
        if (api_->begin_group_session(ctx_, count, &session_id_) != ARK_NOTE_GROUP_OK) {
            session_id_ = 0;
            return;
        }
    }
    if (session_id_ == 0) return;

    if (!palette_uploaded_ && !palette_.empty() && api_->set_arc_palette) {
        if (api_->set_arc_palette(ctx_, session_id_, palette_.data(), palette_.size()) == ARK_NOTE_GROUP_OK) {
            palette_uploaded_ = true;
        }
    }
    if (!depth_clip_uploaded_ && has_depth_clip_ && api_->set_note_depth_clip) {
        if (api_->set_note_depth_clip(ctx_, session_id_, depth_clip_mask_, entrance_plane_.data()) == ARK_NOTE_GROUP_OK) {
            depth_clip_uploaded_ = true;
        }
    }
}

ArkNoteGroupRenderStatus ScNoteGroupAdapter::sample_and_push(const ark_scenecontrol::ScGraph* graph,
                                                             bool discontinuity,
                                                             bool mirror,
                                                             float global_drop_rate) noexcept {
    last_pushed_count_ = 0;
    if (!has_any_work_) return ARK_NOTE_GROUP_OK;
    if (!api_ || !ctx_) return ARK_NOTE_GROUP_UNAVAILABLE;

    // Reevaluate constant channels too when a host setting changes without a graph revision.
    if (mirror != mirror_ || global_drop_rate != global_drop_rate_) {
        mirror_ = mirror;
        global_drop_rate_ = global_drop_rate;
        for (auto& se : static_groups_) {
            if (se.has_angle || se.has_drop_rate) se.pushed = false;
        }
        for (auto& e : entries_) {
            if (e.base_state_flags & (ARK_NOTE_GROUP_STATE_ANGLE | ARK_NOTE_GROUP_STATE_DROPRATE)) e.sampled = false;
        }
    }
    const auto send = [&](uint32_t gid, ArkNoteGroupRenderState state) noexcept {
        if (mirror && (state.flags & ARK_NOTE_GROUP_STATE_ANGLE)) state.angle_y = -state.angle_y;
        if (state.flags & ARK_NOTE_GROUP_STATE_DROPRATE) {
            if (!std::isfinite(global_drop_rate) || global_drop_rate <= 0.0f) return ARK_NOTE_GROUP_UNAVAILABLE;
            // The host scales an already-scrolled native Z. The graph uses absolute DropRate.
            state.drop_rate /= global_drop_rate;
        }
        return api_->set_group_render_state(ctx_, session_id_, gid, &state);
    };

    if (session_id_ == 0) {
        if (!api_->begin_group_session) return ARK_NOTE_GROUP_UNAVAILABLE;
        const uint32_t count = std::max(group_count_, 1u);
        const ArkNoteGroupRenderStatus bst = api_->begin_group_session(ctx_, count, &session_id_);
        if (bst != ARK_NOTE_GROUP_OK) {
            session_id_ = 0;
            return bst;
        }
    }
    ensure_session_started_and_upload_static();

    if (discontinuity && api_->reproject_groups) {
        const ArkNoteGroupRenderStatus rst = api_->reproject_groups(ctx_, session_id_);
        if (rst != ARK_NOTE_GROUP_OK) return rst;
    }

    if (!api_->set_group_render_state) return ARK_NOTE_GROUP_UNAVAILABLE;

    const uint32_t theme_mask = forced_theme_
        ? ~(ARK_NOTE_GROUP_STATIC_LIGHT | ARK_NOTE_GROUP_STATIC_CONFLICT) : ~0u;

    // 1. Push static-only AFF timing groups (zero-alloc, pushed once or on discontinuity)
    for (auto& se : static_groups_) {
        if (se.has_dynamic_controller) continue;
        if (se.pushed && !discontinuity) continue;
        ArkNoteGroupRenderState st{};
        st.struct_size = static_cast<uint32_t>(sizeof(st));
        mat4_identity(st.matrix);
        mat4_identity(st.individual);
        st.color[0] = st.color[1] = st.color[2] = st.color[3] = 1.0f;
        st.arc_gain = 1.0f;
        st.visible = 1u;
        if (se.static_flags != 0) {
            st.flags |= ARK_NOTE_GROUP_STATE_STATIC_FLAGS;
            st.static_flags = se.static_flags & theme_mask;
        }
        if (se.has_angle) {
            st.flags |= ARK_NOTE_GROUP_STATE_ANGLE;
            st.angle_x = se.angle_x;
            st.angle_y = se.angle_y;
        }
        if (se.has_drop_rate) {
            st.flags |= ARK_NOTE_GROUP_STATE_DROPRATE;
            st.drop_rate = se.drop_rate;
        }
        const ArkNoteGroupRenderStatus pst = send(se.group_id, st);
        if (pst != ARK_NOTE_GROUP_OK) return pst;
        se.pushed = true;
        ++last_pushed_count_;
    }

    // 2. Dirty-revision-driven update of ScGraph tg.<id> controllers (zero heap allocations)
    if (!graph) return ARK_NOTE_GROUP_OK;

    for (auto& e : entries_) {
        const bool reset = discontinuity || !e.sampled;
        const BoundGroupController* parent =
            (e.parent_entry_idx >= 0) ? &entries_[static_cast<size_t>(e.parent_entry_idx)] : nullptr;
        const bool parent_changed = parent && (e.parent_matrix_revision != parent->matrix_revision);
        if (parent_changed) e.parent_matrix_revision = parent->matrix_revision;

        const uint32_t scan_mask = reset ? e.input_mask : e.varying_mask;
        uint32_t changed_mask = 0;
        for (uint32_t m = scan_mask; m != 0u; m &= (m - 1u)) {
            uint32_t bit = 0;
            uint32_t tmp = m;
            while ((tmp & 1u) == 0u) {
                tmp >>= 1u;
                ++bit;
            }
            const uint32_t rid = e.input_refs[bit];
            const uint64_t rev = graph->node_revision(rid);
            if (reset || rev != e.last_revisions[bit]) {
                e.last_revisions[bit] = rev;
                changed_mask |= (1u << bit);
            }
        }

        if (!reset && !parent_changed && changed_mask == 0u) {
            continue; // Strictly skip untouched controllers at 120Hz
        }

        auto val = [&](InputSlot s, float def) noexcept -> float {
            const uint32_t rid = e.input_refs[s];
            return (rid != ark_scenecontrol::kInvalidNode) ? graph->number_value_or(rid, def) : def;
        };

        const bool parent_active = !parent || parent->active;
        const bool now_active = parent_active && (val(IN_ACTIVE, 1.0f) >= 0.5f);
        const bool active_changed = (now_active != e.active);
        e.active = now_active;
        // A failed matrix build or a rejected submission must be retried even for constant channels.
        e.sampled = false;

        bool bumped_child_rev = false;
        if (active_changed) {
            ++e.matrix_revision;
            bumped_child_rev = true;
        }

        if (!reset && !active_changed && !now_active) {
            e.sampled = true;
            continue;
        }

        ArkNoteGroupRenderState& dst = e.cached_state;
        dst.struct_size = static_cast<uint32_t>(sizeof(dst));
        dst.visible = now_active ? 1u : 0u;
        dst.flags = now_active
                        ? e.base_state_flags
                        : ((e.base_state_flags & (ARK_NOTE_GROUP_STATE_VISIBILITY | ARK_NOTE_GROUP_STATE_STATIC_FLAGS)));

        if (now_active) {
            if ((e.base_state_flags & ARK_NOTE_GROUP_STATE_MATRIX) != 0 &&
                (reset || parent_changed || active_changed || (changed_mask & kPoseMask) != 0u)) {
                const float* pmat = parent ? parent->cached_state.matrix : nullptr;
                if (!build_cocos_notegroup_matrix(
                        val(IN_TX, 0.0f), val(IN_TY, 0.0f), val(IN_TZ, 0.0f),
                        val(IN_RX, 0.0f), val(IN_RY, 0.0f), val(IN_RZ, 0.0f),
                        val(IN_SX, 1.0f), val(IN_SY, 1.0f), val(IN_SZ, 1.0f),
                        pmat, dst.matrix)) {
                    return ARK_NOTE_GROUP_INVALID_ARG;
                }
                if (!bumped_child_rev) {
                    ++e.matrix_revision;
                }
            }
            if ((e.base_state_flags & ARK_NOTE_GROUP_STATE_INDIVIDUAL) != 0 &&
                (reset || active_changed || (changed_mask & kIndividualMask) != 0u)) {
                if (!build_cocos_individual_matrix(
                        val(IN_IND_RX, 0.0f), val(IN_IND_RY, 0.0f), val(IN_IND_RZ, 0.0f),
                        val(IN_IND_SX, 1.0f), val(IN_IND_SY, 1.0f), val(IN_IND_SZ, 1.0f),
                        dst.individual)) {
                    return ARK_NOTE_GROUP_INVALID_ARG;
                }
            }
            if ((e.base_state_flags & ARK_NOTE_GROUP_STATE_COLOR) != 0 &&
                (reset || active_changed || (changed_mask & kColorMask) != 0u)) {
                synthesize_arccreate_rgba_hsv(
                    val(IN_CR, 255.0f), val(IN_CG, 255.0f), val(IN_CB, 255.0f), val(IN_CA, 255.0f),
                    val(IN_CH, 0.0f), val(IN_CS, 0.0f), val(IN_CV, 0.0f),
                    dst.color, &dst.arc_gain);
            }
            if ((e.base_state_flags & ARK_NOTE_GROUP_STATE_ANGLE) != 0 &&
                (reset || active_changed || (changed_mask & kAngleMask) != 0u)) {
                dst.angle_x = e.aff_angle_x + val(IN_ANGLE_X, 0.0f);
                dst.angle_y = e.aff_angle_y + val(IN_ANGLE_Y, 0.0f);
            }
            if ((e.base_state_flags & ARK_NOTE_GROUP_STATE_DROPRATE) != 0 &&
                (reset || active_changed || (changed_mask & kDropRateMask) != 0u)) {
                // ArcFormula.cs falls back to global DropRate only when DropRateSC is NaN;
                // finite zero and negative values are explicit overrides.
                const float raw_dr = e.has_aff_drop_rate ? e.aff_drop_rate : val(IN_DROPRATE, global_drop_rate);
                dst.drop_rate = std::isfinite(raw_dr) ? raw_dr : global_drop_rate;
            }
        }

        auto pushed = dst;
        pushed.static_flags &= theme_mask;
        const ArkNoteGroupRenderStatus pst = send(e.group_id, pushed);
        if (pst != ARK_NOTE_GROUP_OK) return pst;
        e.sampled = true;
        ++last_pushed_count_;
    }

    return ARK_NOTE_GROUP_OK;
}

void ScNoteGroupAdapter::end_session() noexcept {
    if (session_id_ != 0 && api_ && api_->end_group_session && ctx_) {
        (void)api_->end_group_session(ctx_, session_id_);
    }
    session_id_ = 0;
    palette_uploaded_ = false;
    depth_clip_uploaded_ = false;
    last_pushed_count_ = 0;
    for (auto& se : static_groups_) se.pushed = false;
    for (auto& e : entries_) {
        e.sampled = false;
        e.active = true;
        e.matrix_revision = 0;
        e.parent_matrix_revision = 0;
    }
}

void ScNoteGroupAdapter::reset_all() noexcept {
    clear_build_palette();
    end_session();
    static_groups_.clear();
    entries_.clear();
    palette_.clear();
    group_count_ = 0;
    has_any_work_ = false;
    forced_theme_ = false;
    has_depth_clip_ = false;
    depth_clip_mask_ = 0;
    entrance_plane_ = {0.0f, 0.0f, 0.0f, 0.0f};
}

} // namespace ark_scenecontrol_ext
