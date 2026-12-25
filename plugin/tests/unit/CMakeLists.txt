set(GKM_LOCALIZATION_UNIT_SHELL_SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/../../src/shell/host/config.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../src/shell/host/hook_bridge.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../src/shell/il2cpp/api.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../src/shell/host/runtime.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../src/shell/host/text_util.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../src/shell/data/http.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../src/shell/data/updater.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../src/shell/data/version.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../src/shell/data/zip_archive.cpp"
)

function(gkm_add_shell_unit_test target_name source_file)
    add_executable(${target_name}
        "${source_file}"
        ${GKM_LOCALIZATION_UNIT_SHELL_SOURCES}
    )
    target_link_libraries(${target_name} PRIVATE
        gkms_localization_common
        gkms_localization_mirror_engine
        winhttp.lib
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

gkm_add_shell_unit_test(loc_unit_config "${CMAKE_CURRENT_SOURCE_DIR}/test_config.cpp")
gkm_add_shell_unit_test(loc_unit_version "${CMAKE_CURRENT_SOURCE_DIR}/test_version.cpp")
gkm_add_shell_unit_test(loc_unit_zip_archive "${CMAKE_CURRENT_SOURCE_DIR}/test_zip_archive.cpp")
gkm_add_shell_unit_test(loc_unit_updater "${CMAKE_CURRENT_SOURCE_DIR}/test_updater.cpp")
gkm_add_shell_unit_test(loc_unit_vfs "${CMAKE_CURRENT_SOURCE_DIR}/test_vfs.cpp")
gkm_add_shell_unit_test(loc_unit_il2cpp_api "${CMAKE_CURRENT_SOURCE_DIR}/test_il2cpp_api.cpp")

add_executable(loc_unit_dll_api
    "${CMAKE_CURRENT_SOURCE_DIR}/test_dll_api.cpp"
)
target_link_libraries(loc_unit_dll_api PRIVATE
    gkms_localization_common
)
target_compile_definitions(loc_unit_dll_api PRIVATE
    GKM_LOCALIZATION_DLL_PATH="$<TARGET_FILE:gkms-localization>"
)
if(MSVC)
    target_compile_options(loc_unit_dll_api PRIVATE /W4)
endif()
add_dependencies(loc_unit_dll_api gkms-localization)

set(_dll_test_tmp "${CMAKE_CURRENT_BINARY_DIR}/test-tmp/loc_unit_dll_api")
file(MAKE_DIRECTORY "${_dll_test_tmp}")
add_test(NAME loc_unit_dll_api COMMAND loc_unit_dll_api)
set_tests_properties(loc_unit_dll_api PROPERTIES
    ENVIRONMENT "TEMP=${_dll_test_tmp};TMP=${_dll_test_tmp}"
)
