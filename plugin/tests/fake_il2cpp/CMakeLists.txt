set(GKM_LOCALIZATION_FAKE_SHELL_SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/../../src/shell/host/config.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../src/shell/host/hook_bridge.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../src/shell/il2cpp/api.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../src/shell/host/mirror_entry.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../src/shell/host/runtime.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../src/shell/host/text_util.cpp"
)

add_library(gkms_loc_fake_il2cpp STATIC
    "${CMAKE_CURRENT_SOURCE_DIR}/fake_il2cpp_runtime.cpp"
    ${GKM_LOCALIZATION_FAKE_SHELL_SOURCES}
)
target_include_directories(gkms_loc_fake_il2cpp PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}"
)
target_link_libraries(gkms_loc_fake_il2cpp PUBLIC
    gkms_localization_common
)
if(MSVC)
    target_compile_options(gkms_loc_fake_il2cpp PRIVATE /W4)
endif()

# Reusable helper for L2 Fake-IL2CPP hook behavior tests.
# Usage: gkm_add_fake_il2cpp_test(<target_name> <source_files...>)
function(gkm_add_fake_il2cpp_test target_name)
    add_executable(${target_name} ${ARGN})
    target_link_libraries(${target_name} PRIVATE
        gkms_loc_fake_il2cpp
        gkms_localization_mirror_engine
    )
    if(MSVC)
        target_compile_options(${target_name} PRIVATE /W4)
    endif()

    set(_test_tmp "${CMAKE_CURRENT_BINARY_DIR}/test-tmp/${target_name}")
    file(MAKE_DIRECTORY "${_test_tmp}")
    add_test(NAME ${target_name} COMMAND ${target_name})
    set_tests_properties(${target_name} PROPERTIES
        ENVIRONMENT "TEMP=${_test_tmp};TMP=${_test_tmp}"
    )
endfunction()

gkm_add_fake_il2cpp_test(loc_fake_il2cpp_smoke
    "${CMAKE_CURRENT_SOURCE_DIR}/test_fake_il2cpp_smoke.cpp"
)

# Optional modular L2 test manifests owned by parallel hook test workers.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/cmake/fake_core_tests.cmake")
    include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/fake_core_tests.cmake")
endif()

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/cmake/fake_v365_tests.cmake")
    include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/fake_v365_tests.cmake")
endif()
