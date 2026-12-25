# Upstream-faithful IL2CPP hook mirror sources (src/mirror/hooks/).
list(APPEND GKM_LOCALIZATION_MIRROR_HOOKS_SOURCES
    "${CMAKE_CURRENT_LIST_DIR}/../src/mirror/hooks/mirror_state.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../src/mirror/hooks/text_hooks.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../src/mirror/hooks/master_hooks.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../src/mirror/hooks/font_hooks.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../src/mirror/hooks/spacing_hooks.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../src/mirror/hooks/texture_hooks.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../src/mirror/hooks/mirror_entry.cpp"
)

if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/mirror_hooks_v365.cmake")
    include("${CMAKE_CURRENT_LIST_DIR}/mirror_hooks_v365.cmake")
endif()
