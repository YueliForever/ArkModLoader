# WAMR's upstream scripts use directory-scoped flags.
set(WAMR_ROOT_DIR "${PROJECT_SOURCE_DIR}/third_party/wamr")
if(ANDROID)
    set(WAMR_BUILD_PLATFORM android)
elseif(APPLE)
    set(WAMR_BUILD_PLATFORM darwin)
elseif(WIN32)
    set(WAMR_BUILD_PLATFORM windows)
else()
    set(WAMR_BUILD_PLATFORM linux)
endif()
if(ANDROID OR IOS)
    set(WAMR_BUILD_TARGET AARCH64)
endif()

set(WAMR_BUILD_INTERP 1)
set(WAMR_BUILD_FAST_INTERP 1)
set(WAMR_BUILD_INSTRUCTION_METERING 1)
set(WAMR_BUILD_BULK_MEMORY 1)
set(WAMR_BUILD_INVOKE_NATIVE_GENERAL 1)
set(WAMR_DISABLE_HW_BOUND_CHECK 1)
set(WAMR_DISABLE_APP_ENTRY 1)
foreach(feature AOT JIT FAST_JIT LIBC_BUILTIN LIBC_WASI LIBC_UVWASI
        THREAD_MGR LIB_PTHREAD LIB_PTHREAD_SEMAPHORE LIB_WASI_THREADS MULTI_MODULE
        MULTI_MEMORY MEMORY64 SHARED_MEMORY SHARED_HEAP DEBUG_INTERP WASI_NN
        SIMD GC STRINGREF REF_TYPES TAIL_CALL EXCE_HANDLING MEMORY_PROFILING SHRUNK_MEMORY
        LIBC_EMCC LIB_RATS WASM_CACHE MINI_LOADER)
    set(WAMR_BUILD_${feature} 0)
endforeach()

include("${WAMR_ROOT_DIR}/build-scripts/runtime_lib.cmake")
add_library(ark_wamr STATIC ${WAMR_RUNTIME_LIB_SOURCE})
target_include_directories(ark_wamr SYSTEM PUBLIC "${WAMR_ROOT_DIR}/core/iwasm/include")
target_include_directories(ark_wamr PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
set_target_properties(ark_wamr PROPERTIES POSITION_INDEPENDENT_CODE ON C_VISIBILITY_PRESET hidden)
target_compile_definitions(ark_wamr PUBLIC WASM_RUNTIME_API_EXTERN=)
# Use WAMR's alignment-safe bytecode reads on all hosts.
target_compile_definitions(ark_wamr PRIVATE WASM_CPU_SUPPORTS_UNALIGNED_ADDR_ACCESS=0)
if(MSVC)
    target_compile_options(ark_wamr PRIVATE /utf-8)
endif()
if(WIN32)
    target_link_libraries(ark_wamr PRIVATE ws2_32)
endif()
ark_apply_sanitizers(ark_wamr)
if((ARK_ENABLE_SANITIZERS OR ARK_BUILD_FUZZERS) AND NOT MSVC AND NOT ANDROID AND NOT IOS)
    # WAMR fast-interpreter overlays WASMInterpFrame onto 4-byte operand stack cells by design.
    target_compile_options(ark_wamr PRIVATE -fno-sanitize=alignment)
endif()
