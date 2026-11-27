add_library(ark_sdk_cpp INTERFACE)
target_compile_features(ark_sdk_cpp INTERFACE cxx_std_20)
cmake_path(GET CMAKE_CURRENT_SOURCE_DIR PARENT_PATH ark_sdk_root)
target_include_directories(ark_sdk_cpp INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${ark_sdk_root}/c_api"
)
