# Original Windows C++23 plugin shell sources and link libraries.
list(APPEND GKM_LOCALIZATION_SHELL_SOURCES
    src/shell/api.cpp
    src/shell/host/config.cpp
    src/shell/host/hook_bridge.cpp
    src/shell/il2cpp/api.cpp
    src/shell/host/mirror_entry.cpp
    src/shell/host/runtime.cpp
    src/shell/host/text_util.cpp
    src/shell/data/http.cpp
    src/shell/data/updater.cpp
    src/shell/data/version.cpp
    src/shell/data/zip_archive.cpp
)

list(APPEND GKM_LOCALIZATION_SHELL_LIBS
    winhttp.lib
)
