gkm_add_fake_il2cpp_test(loc_fake_description_hooks
    "${CMAKE_CURRENT_SOURCE_DIR}/test_description_hooks.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../src/mirror/hooks/description_hooks.cpp"
)

gkm_add_fake_il2cpp_test(loc_fake_voice_subtitle_hooks
    "${CMAKE_CURRENT_SOURCE_DIR}/test_voice_subtitle_hooks.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../src/mirror/hooks/voice_subtitle_hooks.cpp"
)
