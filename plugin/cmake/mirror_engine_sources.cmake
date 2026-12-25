# Upstream-faithful localization engine mirror sources (src/mirror/engine/).
# Compiled into gkms_localization_mirror_engine for both the plugin DLL and test suites.
list(APPEND GKM_LOCALIZATION_MIRROR_ENGINE_SOURCES
    "${CMAKE_CURRENT_LIST_DIR}/../src/mirror/engine/string_parser.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../src/mirror/engine/vfs.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../src/mirror/engine/local.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../src/mirror/engine/master_local_rules.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../src/mirror/engine/description_phrases.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../src/mirror/engine/description_origins.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../src/mirror/engine/voice_subtitle.cpp"
)
