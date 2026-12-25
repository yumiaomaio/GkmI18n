cmake_minimum_required(VERSION 3.20)
project(gkms_localization LANGUAGES C CXX)

if(NOT WIN32)
    message(FATAL_ERROR "gkms-localization is a Windows-only package.")
endif()

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Directory-scope compiler and platform settings shared by plugin and test targets
add_compile_definitions(
    NOMINMAX
    WIN32_LEAN_AND_MEAN
    _WIN32_WINNT=0x0A00
)

if(MSVC)
    add_compile_options(
        $<$<COMPILE_LANGUAGE:C,CXX>:/utf-8>
        $<$<COMPILE_LANGUAGE:C,CXX>:/MP>
        $<$<COMPILE_LANGUAGE:CXX>:/std:c++latest>
        $<$<COMPILE_LANGUAGE:CXX>:/W4>
        $<$<COMPILE_LANGUAGE:CXX>:/EHsc>
        $<$<AND:$<COMPILE_LANGUAGE:C,CXX>,$<CONFIG:Release>>:/Zi>
    )
    add_link_options(
        $<$<CONFIG:Release>:/DEBUG>
        $<$<CONFIG:Release>:/OPT:REF>
        $<$<CONFIG:Release>:/OPT:ICF>
    )
endif()

# External GkmPlugin C ABI SDK header (prefers sibling ../sdk in public repo, else ../../GkmCore/include)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../sdk/gkm_plugin/abi.h")
    set(_gkm_default_sdk_include_dir "${CMAKE_CURRENT_SOURCE_DIR}/../sdk")
else()
    set(_gkm_default_sdk_include_dir "${CMAKE_CURRENT_SOURCE_DIR}/../../GkmCore/include")
endif()
set(GKM_PLUGIN_SDK_INCLUDE_DIR
    "${_gkm_default_sdk_include_dir}"
    CACHE PATH "Include directory containing gkm_plugin/abi.h"
)
if(NOT EXISTS "${GKM_PLUGIN_SDK_INCLUDE_DIR}/gkm_plugin/abi.h")
    message(FATAL_ERROR
        "Could not find gkm_plugin/abi.h under GKM_PLUGIN_SDK_INCLUDE_DIR="
        "'${GKM_PLUGIN_SDK_INCLUDE_DIR}'."
    )
endif()

# External nlohmann/json header-only dependency (prefers sibling ../sdk/nlohmann/include, else ../../GkmCore/deps/nlohmann/include)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../sdk/nlohmann/include/nlohmann/json.hpp")
    set(_gkm_default_nlohmann_include_dir "${CMAKE_CURRENT_SOURCE_DIR}/../sdk/nlohmann/include")
else()
    set(_gkm_default_nlohmann_include_dir "${CMAKE_CURRENT_SOURCE_DIR}/../../GkmCore/deps/nlohmann/include")
endif()
set(GKM_LOCALIZATION_NLOHMANN_INCLUDE_DIR
    "${_gkm_default_nlohmann_include_dir}"
    CACHE PATH "Include directory containing nlohmann/json.hpp"
)
if(NOT EXISTS "${GKM_LOCALIZATION_NLOHMANN_INCLUDE_DIR}/nlohmann/json.hpp")
    message(FATAL_ERROR
        "Could not find nlohmann/json.hpp under GKM_LOCALIZATION_NLOHMANN_INCLUDE_DIR="
        "'${GKM_LOCALIZATION_NLOHMANN_INCLUDE_DIR}'."
    )
endif()

# Third-party miniz (MIT) compiled separately without /W4 noise
add_library(gkms_localization_miniz STATIC
    third_party/miniz/miniz.c
)
target_include_directories(gkms_localization_miniz PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/miniz"
)
if(MSVC)
    target_compile_options(gkms_localization_miniz PRIVATE /W0)
endif()

# Common interface target shared by the DLL and standalone test binaries
add_library(gkms_localization_common INTERFACE)
target_include_directories(gkms_localization_common INTERFACE
    "${GKM_PLUGIN_SDK_INCLUDE_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${GKM_LOCALIZATION_NLOHMANN_INCLUDE_DIR}"
)
target_link_libraries(gkms_localization_common INTERFACE
    gkms_localization_miniz
)

# Modular source manifests (owned by independent feature tracks to avoid merge conflicts)
set(GKM_LOCALIZATION_SHELL_SOURCES "")
set(GKM_LOCALIZATION_SHELL_LIBS "")
set(GKM_LOCALIZATION_MIRROR_ENGINE_SOURCES "")
set(GKM_LOCALIZATION_MIRROR_ENGINE_LIBS "")
set(GKM_LOCALIZATION_MIRROR_HOOKS_SOURCES "")
set(GKM_LOCALIZATION_MIRROR_HOOKS_LIBS "")

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/shell_sources.cmake")
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/mirror_engine_sources.cmake")
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/mirror_hooks_sources.cmake")

# Mirror engine library target (reusable by unit and differential tests)
if(GKM_LOCALIZATION_MIRROR_ENGINE_SOURCES)
    add_library(gkms_localization_mirror_engine STATIC
        ${GKM_LOCALIZATION_MIRROR_ENGINE_SOURCES}
    )
    target_link_libraries(gkms_localization_mirror_engine PUBLIC
        gkms_localization_common
        ${GKM_LOCALIZATION_MIRROR_ENGINE_LIBS}
    )
    if(MSVC)
        set_target_properties(gkms_localization_mirror_engine PROPERTIES
            VS_GLOBAL_UseMultiToolTask "true"
            VS_GLOBAL_EnforceProcessCountAcrossBuilds "true"
        )
    endif()
else()
    add_library(gkms_localization_mirror_engine INTERFACE)
    target_link_libraries(gkms_localization_mirror_engine INTERFACE
        gkms_localization_common
        ${GKM_LOCALIZATION_MIRROR_ENGINE_LIBS}
    )
endif()

set(GKM_LOCALIZATION_VERSION "" CACHE STRING "Plugin package version string (YYYY.MM.DD; empty = current build date)")
if(NOT GKM_LOCALIZATION_VERSION)
    string(TIMESTAMP GKM_LOCALIZATION_EFFECTIVE_VERSION "%Y.%m.%d")
else()
    set(GKM_LOCALIZATION_EFFECTIVE_VERSION "${GKM_LOCALIZATION_VERSION}")
endif()
set(GKM_LOCALIZATION_MANIFEST_URL
    "https://raw.githubusercontent.com/yumiaomaio/GkmI18n/main/manifest.json"
    CACHE STRING "Default remote manifest.json URL for plugin self-updates"
)
set(GKM_LOCALIZATION_HOMEPAGE
    "https://github.com/yumiaomaio/GkmI18n"
    CACHE STRING "Plugin project homepage URL"
)

configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/plugin.json.in"
    "${CMAKE_CURRENT_BINARY_DIR}/plugin.json"
    @ONLY
)

# Primary plugin DLL: gkms-localization.dll (exports only GkmPluginGetApi)
add_library(gkms-localization SHARED
    ${GKM_LOCALIZATION_SHELL_SOURCES}
    ${GKM_LOCALIZATION_MIRROR_HOOKS_SOURCES}
)
set_target_properties(gkms-localization PROPERTIES
    OUTPUT_NAME "gkms-localization"
    PREFIX ""
    SUFFIX ".dll"
)
if(MSVC)
    set_target_properties(gkms-localization PROPERTIES
        VS_GLOBAL_UseMultiToolTask "true"
        VS_GLOBAL_EnforceProcessCountAcrossBuilds "true"
    )
endif()
add_custom_command(TARGET gkms-localization POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_BINARY_DIR}/plugin.json"
        "$<TARGET_FILE_DIR:gkms-localization>/plugin.json"
    COMMENT "Copying plugin.json alongside gkms-localization.dll"
)
target_compile_definitions(gkms-localization PRIVATE
    GKM_PLUGIN_EXPORTS
)
target_link_libraries(gkms-localization PRIVATE
    gkms_localization_common
    gkms_localization_mirror_engine
    ${GKM_LOCALIZATION_SHELL_LIBS}
    ${GKM_LOCALIZATION_MIRROR_HOOKS_LIBS}
)

# Optional test suite
option(GKM_LOCALIZATION_BUILD_TESTS "Build gkms-localization test targets" ON)
if(GKM_LOCALIZATION_BUILD_TESTS AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/CMakeLists.txt")
    enable_testing()
    add_subdirectory(tests)
endif()
