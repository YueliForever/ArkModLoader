#pragma once

#include <cstddef>

#include "ark_api.h"

namespace ark::runtime {

struct ReloadSummary {
    bool safe_mode = false;
    bool requires_restart = false;
    bool safe_mode_exit_scheduled = false;
    size_t discovered = 0;
    size_t loaded = 0;
    size_t quarantined = 0;
    ArkSandboxMode effective_sandbox = ARK_SANDBOX_STANDARD;
};

} // namespace ark::runtime
