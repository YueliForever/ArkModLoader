#pragma once

#include "sandbox_service/online_sync_isolator.hpp"

namespace ark::tests {

// The Host has synthetic GameScene memory and no installed native hooks.
// Supply only the hook evidence used by the real result policy.
struct ProtectedRunIsolation : runtime::OnlineSyncIsolator {
    ProtectedRunIsolation() { set_sandbox_mode(ARK_SANDBOX_OFFLINE); }
    bool available = true;
    runtime::IsolationRuntimeStatus runtime_status() const override {
        auto status = OnlineSyncIsolator::runtime_status();
        status.online_eligible_hooked = status.normal_submit_hooked = available;
        status.result_builders_hooked = available ? 5 : 0;
        status.result_submits_hooked = available ? 7 : 0;
        status.http_send_guard_hooked = status.cloud_scores_hooked = status.cloud_clears_hooked = available;
        status.score_manager_save_score_hooked = status.score_manager_save_clear_hooked = available;
        return status;
    }
};

} // namespace ark::tests
