# =============================================================================
# ArkModLoader iOS ARM64 Cross-Compilation Toolchain (Windows / Linux -> iOS)
#
# Uses Clang + LLVM `ld.lld -flavor darwin` + an extracted iPhoneOS*.sdk sysroot
# so contributors on Windows or Linux can build real `arm64` Mach-O `.dylib`
# binaries (`libarkloader.dylib` and `libark_*_ext.dylib`) without macOS/Xcode.
#
# Usage:
#   cmake --preset ios-arm64-cross \
#     -DIOS_SDK_ROOT=/path/to/iPhoneOS16.5.sdk
#   cmake --build --preset ios-arm64-cross
#
# Environment variables (optional auto-discovery):
#   IOS_SDK_ROOT        Path to extracted iPhoneOS*.sdk directory
#   IOS_CROSS_LLVM_BIN  Path to directory containing clang, clang++, ld.lld, llvm-ar
#   ANDROID_HOME        Fallback on Windows/Linux to locate NDK 28.2 LLVM bin
# =============================================================================

set(CMAKE_SYSTEM_NAME iOS)
set(CMAKE_SYSTEM_PROCESSOR arm64)
set(APPLE TRUE)
set(IOS TRUE)
set(UNIX TRUE)

# Deployment target
if (NOT DEFINED IOS_DEPLOYMENT_TARGET OR "${IOS_DEPLOYMENT_TARGET}" STREQUAL "")
    set(IOS_DEPLOYMENT_TARGET "14.0" CACHE STRING "Minimum iOS deployment target")
endif()
set(CMAKE_OSX_ARCHITECTURES "arm64" CACHE STRING "" FORCE)
set(CMAKE_OSX_DEPLOYMENT_TARGET "${IOS_DEPLOYMENT_TARGET}" CACHE STRING "" FORCE)

# 1. Discover iPhoneOS SDK sysroot
if (NOT DEFINED IOS_SDK_ROOT OR "${IOS_SDK_ROOT}" STREQUAL "")
    if (DEFINED ENV{IOS_SDK_ROOT} AND NOT "$ENV{IOS_SDK_ROOT}" STREQUAL "")
        set(IOS_SDK_ROOT "$ENV{IOS_SDK_ROOT}")
    else()
        file(GLOB _ark_local_sdks LIST_DIRECTORIES true
            "${CMAKE_CURRENT_LIST_DIR}/../Others/local_tools/ios_sdk/iPhoneOS*.sdk")
        if (_ark_local_sdks)
            list(SORT _ark_local_sdks ORDER DESCENDING)
            list(GET _ark_local_sdks 0 IOS_SDK_ROOT)
        endif()
    endif()
endif()
if (NOT IOS_SDK_ROOT OR NOT EXISTS "${IOS_SDK_ROOT}/SDKSettings.plist")
    message(FATAL_ERROR
        "IOS_SDK_ROOT not found (checked -DIOS_SDK_ROOT, $ENV{IOS_SDK_ROOT}, and "
        "Others/local_tools/ios_sdk/iPhoneOS*.sdk). Provide an extracted iPhoneOS SDK sysroot.")
endif()
file(TO_CMAKE_PATH "${IOS_SDK_ROOT}" IOS_SDK_ROOT)
set(IOS_SDK_ROOT "${IOS_SDK_ROOT}" CACHE PATH "Extracted iPhoneOS SDK sysroot" FORCE)
set(CMAKE_SYSROOT "${IOS_SDK_ROOT}")
set(CMAKE_OSX_SYSROOT "${IOS_SDK_ROOT}" CACHE PATH "" FORCE)

# Parse SDK version from directory name (e.g. iPhoneOS16.5.sdk -> 16.5)
string(REGEX MATCH "iPhoneOS([0-9]+\\.[0-9]+)" _sdk_ver_match "${IOS_SDK_ROOT}")
if (CMAKE_MATCH_1)
    set(IOS_SDK_VERSION "${CMAKE_MATCH_1}")
else()
    set(IOS_SDK_VERSION "16.5")
endif()

# 2. Discover LLVM/Clang + ld.lld + llvm-ar
set(_llvm_candidates "")
if (DEFINED ENV{IOS_CROSS_LLVM_BIN} AND NOT "$ENV{IOS_CROSS_LLVM_BIN}" STREQUAL "")
    list(APPEND _llvm_candidates "$ENV{IOS_CROSS_LLVM_BIN}")
endif()
if (CMAKE_HOST_WIN32)
    set(_ndk_roots "")
    if (DEFINED ENV{ANDROID_HOME} AND NOT "$ENV{ANDROID_HOME}" STREQUAL "")
        list(APPEND _ndk_roots "$ENV{ANDROID_HOME}/ndk")
    endif()
    if (DEFINED ENV{ANDROID_SDK_ROOT} AND NOT "$ENV{ANDROID_SDK_ROOT}" STREQUAL "")
        list(APPEND _ndk_roots "$ENV{ANDROID_SDK_ROOT}/ndk")
    endif()
    list(APPEND _ndk_roots "D:/WorkingTable/AndroidSDK/Sdk/ndk")
    foreach(_nroot IN LISTS _ndk_roots)
        if (EXISTS "${_nroot}/28.2.13676358/toolchains/llvm/prebuilt/windows-x86_64/bin")
            list(APPEND _llvm_candidates "${_nroot}/28.2.13676358/toolchains/llvm/prebuilt/windows-x86_64/bin")
        endif()
        file(GLOB _ndk_bins LIST_DIRECTORIES true
            "${_nroot}/*/toolchains/llvm/prebuilt/windows-x86_64/bin")
        if (_ndk_bins)
            list(SORT _ndk_bins ORDER DESCENDING)
            list(APPEND _llvm_candidates ${_ndk_bins})
        endif()
    endforeach()
else()
    if (DEFINED ENV{ANDROID_HOME} AND NOT "$ENV{ANDROID_HOME}" STREQUAL "")
        file(GLOB _ndk_bins LIST_DIRECTORIES true
            "$ENV{ANDROID_HOME}/ndk/*/toolchains/llvm/prebuilt/linux-x86_64/bin")
        if (_ndk_bins)
            list(SORT _ndk_bins ORDER DESCENDING)
            list(APPEND _llvm_candidates ${_ndk_bins})
        endif()
    endif()
endif()

find_program(IOS_CROSS_CLANG NAMES clang HINTS ${_llvm_candidates} NO_CMAKE_FIND_ROOT_PATH)
find_program(IOS_CROSS_CLANGXX NAMES clang++ HINTS ${_llvm_candidates} NO_CMAKE_FIND_ROOT_PATH)
find_program(IOS_CROSS_LLD NAMES ld.lld lld HINTS ${_llvm_candidates} NO_CMAKE_FIND_ROOT_PATH)
find_program(IOS_CROSS_AR NAMES llvm-ar ar HINTS ${_llvm_candidates} NO_CMAKE_FIND_ROOT_PATH)
find_program(IOS_CROSS_RANLIB NAMES llvm-ranlib ranlib HINTS ${_llvm_candidates} NO_CMAKE_FIND_ROOT_PATH)
find_program(IOS_CROSS_INSTALL_NAME_TOOL NAMES llvm-install-name-tool install_name_tool HINTS ${_llvm_candidates} NO_CMAKE_FIND_ROOT_PATH)
find_program(IOS_CROSS_PYTHON NAMES python3 python NO_CMAKE_FIND_ROOT_PATH)

if (NOT IOS_CROSS_CLANG OR NOT IOS_CROSS_CLANGXX OR NOT IOS_CROSS_LLD)
    message(FATAL_ERROR
        "iOS cross toolchain requires clang, clang++, and ld.lld. "
        "Set IOS_CROSS_LLVM_BIN or install LLVM / Android NDK 28.2.")
endif()

set(CMAKE_C_COMPILER "${IOS_CROSS_CLANG}" CACHE FILEPATH "" FORCE)
set(CMAKE_CXX_COMPILER "${IOS_CROSS_CLANGXX}" CACHE FILEPATH "" FORCE)
set(CMAKE_OBJCXX_COMPILER "${IOS_CROSS_CLANGXX}" CACHE FILEPATH "" FORCE)
if (IOS_CROSS_AR)
    set(CMAKE_AR "${IOS_CROSS_AR}" CACHE FILEPATH "" FORCE)
endif()
if (IOS_CROSS_RANLIB)
    set(CMAKE_RANLIB "${IOS_CROSS_RANLIB}" CACHE FILEPATH "" FORCE)
endif()
if (IOS_CROSS_INSTALL_NAME_TOOL)
    set(CMAKE_INSTALL_NAME_TOOL "${IOS_CROSS_INSTALL_NAME_TOOL}" CACHE FILEPATH "" FORCE)
else()
    # Cross builds set @rpath directly via -install_name; satisfy CMakeFindBinUtils on non-macOS hosts.
    set(CMAKE_INSTALL_NAME_TOOL "${IOS_CROSS_PYTHON}" CACHE FILEPATH "" FORCE)
endif()

set(_ios_triple "arm64-apple-ios${IOS_DEPLOYMENT_TARGET}")
set(CMAKE_ASM_COMPILER "${IOS_CROSS_CLANG}" CACHE FILEPATH "" FORCE)
set(CMAKE_ASM_COMPILER_TARGET "${_ios_triple}")
set(CMAKE_C_COMPILER_TARGET "${_ios_triple}")
set(CMAKE_CXX_COMPILER_TARGET "${_ios_triple}")
set(CMAKE_OBJCXX_COMPILER_TARGET "${_ios_triple}")

set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)

set(_common_flags "-target ${_ios_triple} -isysroot \"${IOS_SDK_ROOT}\" -fPIC")
set(CMAKE_C_FLAGS_INIT "${_common_flags}")
set(CMAKE_CXX_FLAGS_INIT "${_common_flags} -stdlib=libc++")
set(CMAKE_OBJCXX_FLAGS_INIT "${_common_flags} -stdlib=libc++")

# Shared library naming & Mach-O linker driver (`ld.lld -flavor darwin`)
set(CMAKE_SHARED_LIBRARY_PREFIX "lib")
set(CMAKE_SHARED_LIBRARY_SUFFIX ".dylib")
set(CMAKE_SHARED_LIBRARY_SONAME_C_FLAG "-install_name ")
set(CMAKE_SHARED_LIBRARY_SONAME_CXX_FLAG "-install_name ")
set(CMAKE_SHARED_LIBRARY_SONAME_OBJCXX_FLAG "-install_name ")
set(CMAKE_MACOSX_RPATH ON)

set(_ld64_driver "${CMAKE_CURRENT_LIST_DIR}/ios_cross_ld64.py")
set(ARK_IOS_CROSS_LD64_RULE
    "\"${IOS_CROSS_PYTHON}\" \"${_ld64_driver}\" --lld \"${IOS_CROSS_LLD}\" --syslibroot \"${IOS_SDK_ROOT}\" --min-ios ${IOS_DEPLOYMENT_TARGET} --sdk-version ${IOS_SDK_VERSION} <LINK_FLAGS> <SONAME_FLAG><TARGET_INSTALLNAME_DIR><TARGET_SONAME> -o <TARGET> <OBJECTS> <LINK_LIBRARIES>"
    CACHE STRING "Darwin ld64.lld cross-link rule" FORCE)

set(CMAKE_C_CREATE_SHARED_LIBRARY "${ARK_IOS_CROSS_LD64_RULE}")
set(CMAKE_CXX_CREATE_SHARED_LIBRARY "${ARK_IOS_CROSS_LD64_RULE}")
set(CMAKE_OBJCXX_CREATE_SHARED_LIBRARY "${ARK_IOS_CROSS_LD64_RULE}")

set(CMAKE_FIND_ROOT_PATH "${IOS_SDK_ROOT}")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
