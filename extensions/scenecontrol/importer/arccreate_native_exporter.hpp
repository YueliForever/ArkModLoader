#pragma once

#include "arccreate_chart_ir.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace ark_scenecontrol_ext {

enum class AcLossyCategory : uint8_t {
    NegativeTimestampClamped = 0,
    NegativeLaneFormattedAsFloat,
    NegativeColorClamped,
    NegativeDurationClamped,
    TimingZeroBeatsNormalized,
    SceneControlCustomStripped,
    SceneControlArgsNormalized,
    SceneControlUnsupportedSignatureStripped,
    ArcResolutionCombined,
    ArcResolutionClampedToOne,
    WideArcTapDegraded,
    TimingGroupNameStripped,
    TimingGroupArcCreateAttrsStripped,
    ReferenceDirectiveFlattened,
};

struct AcNativeLossyItem {
    AcLossyCategory category = AcLossyCategory::NegativeTimestampClamped;
    AcEventId event_id = kInvalidEventId;
    int32_t timing_group = 0;
    std::string field;
    std::string original_value;
    std::string lowered_value;
    std::string detail;
};

struct AcNativeExportResult {
    bool ok = false;
    std::string error;
    std::string native_aff;
    bool modified_for_native = false;
    std::vector<AcNativeLossyItem> lossy_items;
    std::vector<std::string> warnings;
};

/**
 * Standalone native Arcaea AFF compatibility exporter.
 *
 * Strictly read-only with respect to `AcChartDocument`: converts an immutable
 * ArcCreate Chart IR into a native-lexer-safe `.aff` while recording every
 * lossy transformation, stripped field, clamp, or degradation in `lossy_items`.
 */
class ArcCreateNativeAffExporter {
public:
    [[nodiscard]] static bool is_native_scenecontrol_type(std::string_view sc_type) noexcept;
    [[nodiscard]] static std::string format_aff_float(float v);
    [[nodiscard]] static std::string format_lane(float lane);
    [[nodiscard]] static AcNativeExportResult export_native(const AcChartDocument& doc);
};

} // namespace ark_scenecontrol_ext
