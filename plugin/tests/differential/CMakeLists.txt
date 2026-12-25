function(gkm_add_differential_test target_name source_file)
    add_executable(${target_name} ${source_file})
    target_link_libraries(${target_name} PRIVATE
        gkms_localization_mirror_engine
        ${ARGN}
    )
    add_test(NAME ${target_name} COMMAND ${target_name})
    set(_tmp_dir "${CMAKE_CURRENT_BINARY_DIR}/test-tmp/${target_name}")
    file(MAKE_DIRECTORY "${_tmp_dir}")
    set_tests_properties(${target_name} PROPERTIES
        ENVIRONMENT "TEMP=${_tmp_dir};TMP=${_tmp_dir}"
    )
endfunction()

gkm_add_differential_test(text_spacing_tests text_spacing_tests.cpp)
gkm_add_differential_test(voice_subtitle_tests voice_subtitle_tests.cpp)
gkm_add_differential_test(description_order_tests description_order_tests.cpp dwrite)
gkm_add_differential_test(string_parser_tests string_parser_tests.cpp)
gkm_add_differential_test(local_dictionary_tests local_dictionary_tests.cpp)
gkm_add_differential_test(master_rules_tests master_rules_tests.cpp)

if(GKM_LOCALIZATION_UPSTREAM_DIR AND EXISTS "${GKM_LOCALIZATION_UPSTREAM_DIR}/src/GakumasLocalify")
    add_executable(upstream_differential_tests upstream_differential_tests.cpp)
    target_link_libraries(upstream_differential_tests PRIVATE
        gkms_localization_mirror_engine
    )
    target_compile_definitions(upstream_differential_tests PRIVATE
        GKM_UPSTREAM_ROOT="${GKM_LOCALIZATION_UPSTREAM_DIR}"
    )
    target_include_directories(upstream_differential_tests PRIVATE
        "${GKM_LOCALIZATION_UPSTREAM_DIR}/src/GakumasLocalify"
    )
    add_test(NAME upstream_differential_tests COMMAND upstream_differential_tests)
    set(_diff_tmp_dir "${CMAKE_CURRENT_BINARY_DIR}/test-tmp/upstream_differential_tests")
    file(MAKE_DIRECTORY "${_diff_tmp_dir}")
    set_tests_properties(upstream_differential_tests PROPERTIES
        ENVIRONMENT "TEMP=${_diff_tmp_dir};TMP=${_diff_tmp_dir}"
    )
endif()
