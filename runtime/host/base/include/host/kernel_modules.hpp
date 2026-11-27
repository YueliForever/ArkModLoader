#pragma once

#include <string>

namespace ark::runtime {

class ModuleRegistry;

/**
 * Registers all built-in kernel `IRuntimeModule` implementations into `registry`.
 *
 * Implemented outside `runtime/host/` (`runtime/kernel_modules.cpp`) so adding or removing
 * a kernel service never modifies `RuntimeHost`.
 */
bool register_default_kernel_modules(ModuleRegistry& registry, std::string& error);

} // namespace ark::runtime
