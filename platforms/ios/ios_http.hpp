#pragma once

#include "net_service/net_service.hpp"

namespace ark::ios {

runtime::NetService::Transport make_ios_http_transport();

} // namespace ark::ios
