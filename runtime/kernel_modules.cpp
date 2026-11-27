#include "host/kernel_modules.hpp"

#include <memory>
#include <string>

#include "host/module_registry.hpp"

namespace ark::runtime {

// Generated factory declarations & topological registration table from runtime/**/module.yaml.
#include "host/kernel_modules.generated.inc"

bool register_default_kernel_modules(ModuleRegistry& registry, std::string& error) {
    for (const GeneratedModuleFactory make : kKernelModuleFactories) {
        if (!registry.register_module(make(), &error)) {
            return false;
        }
    }
    return true;
}

} // namespace ark::runtime
