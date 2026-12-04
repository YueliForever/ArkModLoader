#pragma once

#include "wasm_host/wasm_import_context.hpp"

namespace ark::core {
class VirtualFileSystem;
}

namespace ark::runtime {

class CocosBridge;
class IAudioPort;
class IModStoragePort;
class LayoutEngine;
class UiTreeService;

struct WasmImportServices {
    core::VirtualFileSystem* vfs = nullptr;
    CocosBridge* ui = nullptr;
    UiTreeService* tree = nullptr;
    LayoutEngine* layout = nullptr;
    IAudioPort* audio = nullptr;
    IModStoragePort* storage = nullptr;
};

WasmImportBindings::Handler make_wasm_domain_handler(WasmImportServices services);

} // namespace ark::runtime
