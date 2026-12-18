#pragma once

#include "wasm_host/wasm_import_context.hpp"

namespace ark::core {
class VirtualFileSystem;
}

namespace ark::runtime {

class IUiBridgePort;
class IAudioPort;
class IModStoragePort;
class IUiTreePort;
class LayoutEngine;

struct WasmImportServices {
    core::VirtualFileSystem* vfs = nullptr;
    IUiBridgePort* ui = nullptr;
    IUiTreePort* tree = nullptr;
    LayoutEngine* layout = nullptr;
    IAudioPort* audio = nullptr;
    IModStoragePort* storage = nullptr;
};

WasmImportBindings::Handler make_wasm_domain_handler(WasmImportServices services);

} // namespace ark::runtime
