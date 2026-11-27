# =============================================================================
# ArkModLoader Build-Graph Enforced Runtime Target Topology
#
# Architectural invariants enforced at compile time:
#   1. ZERO targets add `${CMAKE_CURRENT_SOURCE_DIR}/runtime` as an include root.
#   2. Every runtime target (infra / kernel / extension / composition) owns its own
#      exclusive `include/` directory and independent CMake STATIC target.
#   3. Every runtime target's CMake declaration, layer direction
#      (infra <= kernel <= extension <= composition), C++ `id()` / `depends_on()` /
#      `required_in_safe_mode()`, and factory registration are generated from a
#      single authoritative `runtime/**/module.yaml` manifest via
#      `python tools/gen_module_topology.py` (`runtime_modules.generated.cmake`).
#   4. ZERO hand-written `add_library(...)` target definitions exist in this file.
# =============================================================================

function(ark_apply_strict_cxx target)
    set_target_properties(${target} PROPERTIES POSITION_INDEPENDENT_CODE ON)
    # Compile-time enforcement that runtime/ targets consume layout offsets,
    # vtable slots, and data RVAs dynamically via ResolvedBindings / typed Native Views.
    target_compile_definitions(${target} PRIVATE ARK_RUNTIME_FORBID_RAW_BINDING_OFFSETS=1)
    if (MSVC)
        target_compile_options(${target} PRIVATE /W4 /permissive- /utf-8)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    ark_apply_sanitizers(${target})
endfunction()

# Map module ID -> CMake target name
set(ARK_INFRA_LIBRARY_TARGETS "" CACHE INTERNAL "All runtime infrastructure library targets")
set(ARK_KERNEL_MODULE_TARGETS "" CACHE INTERNAL "All kernel IRuntimeModule CMake targets")
set(ARK_EXTENSION_PRESENTATION_TARGETS "" CACHE INTERNAL "Presentation extension module targets")
set(ARK_EXTENSION_PLAY_TARGETS "" CACHE INTERNAL "Play extension module targets")
set(ARK_COMPOSITION_LIBRARY_TARGETS "" CACHE INTERNAL "All runtime composition library targets")

function(ark_add_runtime_library)
    cmake_parse_arguments(LIB
        "PRIVATE_GENERATED_INCLUDE;POSIX_THREADS_PUBLIC;LINK_ALL_KERNEL_MODULES"
        "ID;CMAKE_TARGET;LAYER"
        "INCLUDES;SOURCES;GENERATED_SOURCES;CODEGEN_DEPENDENCIES;PUBLIC_DEPENDS;DEPENDS;PUBLIC_LINKS;EXTRA_LINKS;COMPILE_DEFINITIONS;PUBLIC_COMPILE_DEFINITIONS"
        ${ARGN}
    )

    if (NOT LIB_ID OR NOT LIB_CMAKE_TARGET)
        message(FATAL_ERROR "ark_add_runtime_library: missing ID or CMAKE_TARGET")
    endif()

    set(_target "${LIB_CMAKE_TARGET}")
    set_property(GLOBAL PROPERTY "ARK_MODULE_TARGET_${LIB_ID}" "${_target}")

    set(_all_sources ${LIB_SOURCES})
    foreach(_gen_var IN LISTS LIB_GENERATED_SOURCES)
        list(APPEND _all_sources "${${_gen_var}}")
    endforeach()

    add_library(${_target} STATIC ${_all_sources})
    ark_apply_strict_cxx(${_target})

    if (LIB_CODEGEN_DEPENDENCIES)
        add_dependencies(${_target} ${LIB_CODEGEN_DEPENDENCIES})
    endif()

    foreach(_inc IN LISTS LIB_INCLUDES)
        target_include_directories(${_target} PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/${_inc}")
    endforeach()
    if (LIB_PRIVATE_GENERATED_INCLUDE)
        target_include_directories(${_target} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
    endif()

    foreach(_dep IN LISTS LIB_PUBLIC_DEPENDS)
        get_property(_dep_tgt GLOBAL PROPERTY "ARK_MODULE_TARGET_${_dep}")
        if (NOT _dep_tgt)
            message(FATAL_ERROR "Runtime library '${LIB_ID}' PUBLIC_DEPENDS on undeclared/out-of-order target '${_dep}'")
        endif()
        target_link_libraries(${_target} PUBLIC ${_dep_tgt})
    endforeach()

    foreach(_dep IN LISTS LIB_DEPENDS)
        get_property(_dep_tgt GLOBAL PROPERTY "ARK_MODULE_TARGET_${_dep}")
        if (NOT _dep_tgt)
            message(FATAL_ERROR "Runtime library '${LIB_ID}' DEPENDS on undeclared/out-of-order target '${_dep}'")
        endif()
        target_link_libraries(${_target} PRIVATE ${_dep_tgt})
    endforeach()

    if (LIB_LINK_ALL_KERNEL_MODULES)
        target_link_libraries(${_target} PRIVATE ${ARK_KERNEL_MODULE_TARGETS})
    endif()

    if (LIB_PUBLIC_LINKS)
        target_link_libraries(${_target} PUBLIC ${LIB_PUBLIC_LINKS})
    endif()
    if (LIB_EXTRA_LINKS)
        target_link_libraries(${_target} PRIVATE ${LIB_EXTRA_LINKS})
    endif()

    if (LIB_POSIX_THREADS_PUBLIC AND NOT WIN32 AND NOT ANDROID AND NOT IOS)
        find_package(Threads REQUIRED)
        target_link_libraries(${_target} PUBLIC Threads::Threads)
    endif()

    if (LIB_COMPILE_DEFINITIONS)
        target_compile_definitions(${_target} PRIVATE ${LIB_COMPILE_DEFINITIONS})
    endif()
    if (LIB_PUBLIC_COMPILE_DEFINITIONS)
        target_compile_definitions(${_target} PUBLIC ${LIB_PUBLIC_COMPILE_DEFINITIONS})
    endif()

    if (LIB_LAYER STREQUAL "INFRA")
        set(_list "${ARK_INFRA_LIBRARY_TARGETS}")
        list(APPEND _list "${_target}")
        set(ARK_INFRA_LIBRARY_TARGETS "${_list}" CACHE INTERNAL "")
    elseif (LIB_LAYER STREQUAL "COMPOSITION")
        set(_list "${ARK_COMPOSITION_LIBRARY_TARGETS}")
        list(APPEND _list "${_target}")
        set(ARK_COMPOSITION_LIBRARY_TARGETS "${_list}" CACHE INTERNAL "")
    endif()
endfunction()

function(ark_add_runtime_module)
    cmake_parse_arguments(MOD
        ""
        "ID;KIND;GROUP"
        "INCLUDES;SOURCES;PUBLIC_DEPENDS;DEPENDS;ORDER_DEPENDS;EXTRA_LINKS;PUBLIC_LINKS"
        ${ARGN}
    )

    if (NOT MOD_ID)
        message(FATAL_ERROR "ark_add_runtime_module: missing ID")
    endif()
    if (MOD_KIND STREQUAL "EXTENSION")
        set(_target "ark_ext_${MOD_ID}")
    else()
        set(_target "ark_mod_${MOD_ID}")
    endif()

    # Record module-id -> target mapping so downstream modules can resolve both kernel & extension deps
    set_property(GLOBAL PROPERTY "ARK_MODULE_TARGET_${MOD_ID}" "${_target}")

    add_library(${_target} STATIC ${MOD_SOURCES})
    ark_apply_strict_cxx(${_target})

    foreach(_inc IN LISTS MOD_INCLUDES)
        target_include_directories(${_target} PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/${_inc}")
    endforeach()

    # Base runtime contract is available to every module
    target_link_libraries(${_target} PUBLIC ark_host_base)

    foreach(_dep IN LISTS MOD_PUBLIC_DEPENDS)
        get_property(_dep_tgt GLOBAL PROPERTY "ARK_MODULE_TARGET_${_dep}")
        if (NOT _dep_tgt)
            message(FATAL_ERROR "Module '${MOD_ID}' PUBLIC_DEPENDS on undeclared/out-of-order module '${_dep}'")
        endif()
        target_link_libraries(${_target} PUBLIC ${_dep_tgt})
    endforeach()

    foreach(_dep IN LISTS MOD_DEPENDS)
        get_property(_dep_tgt GLOBAL PROPERTY "ARK_MODULE_TARGET_${_dep}")
        if (NOT _dep_tgt)
            message(FATAL_ERROR "Module '${MOD_ID}' DEPENDS on undeclared/out-of-order module '${_dep}'")
        endif()
        target_link_libraries(${_target} PRIVATE ${_dep_tgt})
    endforeach()

    foreach(_dep IN LISTS MOD_ORDER_DEPENDS)
        get_property(_dep_tgt GLOBAL PROPERTY "ARK_MODULE_TARGET_${_dep}")
        if (NOT _dep_tgt)
            message(FATAL_ERROR "Module '${MOD_ID}' ORDER_DEPENDS on undeclared/out-of-order module '${_dep}'")
        endif()
        target_link_libraries(${_target} PRIVATE $<LINK_ONLY:${_dep_tgt}>)
    endforeach()

    if (MOD_PUBLIC_LINKS)
        target_link_libraries(${_target} PUBLIC ${MOD_PUBLIC_LINKS})
    endif()
    if (MOD_EXTRA_LINKS)
        target_link_libraries(${_target} PRIVATE ${MOD_EXTRA_LINKS})
    endif()

    if (MOD_KIND STREQUAL "EXTENSION")
        if (MOD_GROUP STREQUAL "PRESENTATION")
            set(_list "${ARK_EXTENSION_PRESENTATION_TARGETS}")
            list(APPEND _list "${_target}")
            set(ARK_EXTENSION_PRESENTATION_TARGETS "${_list}" CACHE INTERNAL "")
        elseif (MOD_GROUP STREQUAL "PLAY")
            set(_list "${ARK_EXTENSION_PLAY_TARGETS}")
            list(APPEND _list "${_target}")
            set(ARK_EXTENSION_PLAY_TARGETS "${_list}" CACHE INTERNAL "")
        endif()
    else()
        set(_list "${ARK_KERNEL_MODULE_TARGETS}")
        list(APPEND _list "${_target}")
        set(ARK_KERNEL_MODULE_TARGETS "${_list}" CACHE INTERNAL "")
    endif()
endfunction()

# Generated single-source runtime target declarations from runtime/**/module.yaml
include("${CMAKE_CURRENT_LIST_DIR}/runtime_modules.generated.cmake")

# Layer 1: Runtime Infrastructure Libraries (strict topological order, infra -> infra only)
ark_define_infra_libraries()

# Layer 2: Independent Kernel Modules (strict topological order, kernel -> infra|kernel only)
ark_define_kernel_modules()

# Layer 3: Runtime Composition Roots (strict topological order, composition -> all lower layers)
ark_define_composition_libraries()
