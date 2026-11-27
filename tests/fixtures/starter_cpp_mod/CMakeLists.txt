cmake_minimum_required(VERSION 3.22)
project(ArkCppStarter LANGUAGES CXX)

set(ARK_SDK_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../../sdk" CACHE PATH "Directory containing the Ark C++ and C SDKs")
if (NOT EXISTS "${ARK_SDK_ROOT}/cpp/CMakeLists.txt" OR NOT EXISTS "${ARK_SDK_ROOT}/c_api/ark_api.h")
    message(FATAL_ERROR "Set ARK_SDK_ROOT to the ArkModLoader sdk directory containing cpp/ and c_api/.")
endif()
add_subdirectory("${ARK_SDK_ROOT}/cpp" ark-sdk-cpp)

add_library(ark_starter_cpp SHARED plugin.cpp)
target_link_libraries(ark_starter_cpp PRIVATE ark_sdk_cpp)
set_target_properties(ark_starter_cpp PROPERTIES
    CXX_EXTENSIONS OFF
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN YES
)
if (MSVC)
    target_compile_options(ark_starter_cpp PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(ark_starter_cpp PRIVATE -Wall -Wextra -Wpedantic)
endif()
if (ANDROID)
    target_link_options(ark_starter_cpp PRIVATE -Wl,-z,max-page-size=16384 -Wl,--exclude-libs,ALL)
endif()
