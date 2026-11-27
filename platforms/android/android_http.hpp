#pragma once

#include <jni.h>

#include "net_service/net_service.hpp"

namespace ark::android {

runtime::NetService::Transport make_http_transport(JavaVM* vm);

} // namespace ark::android
