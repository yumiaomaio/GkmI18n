# Discover sibling upstream checkout if present (packages/localization/tests -> worktrees/upstream-v365)
get_filename_component(
    _gkm_default_upstream_dir
    "${CMAKE_CURRENT_SOURCE_DIR}/../../../../upstream-v365"
    ABSOLUTE
)
if(EXISTS "${_gkm_default_upstream_dir}")
    set(GKM_LOCALIZATION_UPSTREAM_DIR
        "${_gkm_default_upstream_dir}"
        CACHE PATH "Path to upstream gkms-localify-dmm checkout for differential tests"
    )
else()
    set(GKM_LOCALIZATION_UPSTREAM_DIR
        ""
        CACHE PATH "Path to upstream gkms-localify-dmm checkout for differential tests"
    )
endif()

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/unit/CMakeLists.txt")
    add_subdirectory(unit)
endif()

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/fake_il2cpp/CMakeLists.txt")
    add_subdirectory(fake_il2cpp)
endif()

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/differential/CMakeLists.txt")
    add_subdirectory(differential)
endif()
