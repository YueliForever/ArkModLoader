#pragma once

#include <jni.h>

#include "net_service/net_service.hpp"

namespace ark::android {

runtime::NetService::Transport make_http_transport(JavaVM* vm);
runtime::NetCredentialStore make_android_credential_store(JavaVM* vm);

} // namespace ark::android
