#pragma once

namespace ark::runtime {

struct RuntimeHostConfig;

/* Selects the first-party extensions enabled when ark_runtime was built. */
void configure_first_party_extensions(RuntimeHostConfig& config);

} // namespace ark::runtime
