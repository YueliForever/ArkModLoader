#pragma once

#include <string>

#include "host/runtime_host.hpp"

namespace ark::ios {

runtime::RuntimeHostConfig make_ios_runtime_config(const std::string& base_files_dir);

} // namespace ark::ios
