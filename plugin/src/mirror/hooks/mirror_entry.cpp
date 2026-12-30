/**
 * @file mirror_entry.cpp
 * @brief Registers core and v3.6.6 mirror hook lifecycle callbacks into the shell.
 *
 * Key Mechanisms:
 * - Wires EngineLog and TextDictionary->MasterLocal predicate before installing hooks.
 * - Loads dictionaries, description order config, and voice subtitle catalog on a
 *   managed Runtime::SpawnWorker thread (no detached threads).
 * - Conditionally integrates hooks-v365 headers via __has_include so standalone builds pass.
 */

#include "mirror/hooks/font_hooks.hpp"
#include "mirror/hooks/master_hooks.hpp"
#include "mirror/hooks/mirror_state.hpp"
#include "mirror/hooks/spacing_hooks.hpp"
#include "mirror/hooks/text_hooks.hpp"
#include "mirror/hooks/texture_hooks.hpp"
#include "shell/il2cpp/api.hpp"
#include "shell/host/mirror_entry.hpp"
#include "shell/host/runtime.hpp"

#if __has_include("mirror/hooks/description_hooks.hpp")
#include "mirror/hooks/description_hooks.hpp"
#define GKM_HAS_DESCRIPTION_HOOKS 1
#else
#define GKM_HAS_DESCRIPTION_HOOKS 0
#endif

#if __has_include("mirror/hooks/voice_subtitle_hooks.hpp")
#include "mirror/hooks/voice_subtitle_hooks.hpp"
#define GKM_HAS_VOICE_SUBTITLE_HOOKS 1
#else
#define GKM_HAS_VOICE_SUBTITLE_HOOKS 0
#endif

namespace GkmLocalization::MirrorHooks {
namespace {

bool InitMirror() {
    State::WireCallbacks();

    const std::filesystem::path rootDir = Runtime::GetRootDir();
    const std::filesystem::path localFilesDir = Runtime::GetLocalFilesDir();
    const auto vfs = State::MountVfs(rootDir, localFilesDir);
    Font::SetLocalFilesDir(localFilesDir);
    Texture::SetRootDirs(rootDir, localFilesDir);

    if (!Il2Cpp::IsReady()) {
        Runtime::LogRaw(
            GKM_PLUGIN_LOG_WARN,
            "IL2CPP is not ready; skipping mirror hook installation."
        );
        return true;
    }

    int totalInstalled = 0;
    totalInstalled += Text::InstallHooks();
    totalInstalled += Master::InstallHooks();
    totalInstalled += Font::InstallHooks();
    totalInstalled += Spacing::InstallHooks();
    totalInstalled += Texture::InstallHooks();

#if GKM_HAS_DESCRIPTION_HOOKS
    Description::SetSuggestionOriginCallback(&Master::RegisterDescriptionList);
    const bool descConfigOk = Description::LoadConfig(localFilesDir, vfs.get());
    const int descHooks = descConfigOk ? Description::InstallHooks() : 0;
    totalInstalled += descHooks;
    Runtime::Log(
        GKM_PLUGIN_LOG_INFO,
        "[Description] config loaded={} installed={} hooks",
        descConfigOk,
        descHooks
    );
#endif
#if GKM_HAS_VOICE_SUBTITLE_HOOKS
    totalInstalled += VoiceSubtitle::InstallHooks();
#endif

    if (totalInstalled <= 0) {
        Runtime::LogRaw(GKM_PLUGIN_LOG_ERROR, "Mirror init failed: zero hooks installed.");
        return false;
    }

    Runtime::Log(GKM_PLUGIN_LOG_INFO, "Mirror hooks installed: {}", totalInstalled);

    const bool spawned = Runtime::SpawnWorker([rootDir, localFilesDir, vfs](std::stop_token stopToken) {
        if (stopToken.stop_requested()) {
            return;
        }
        State::LoadAllDictionaries(rootDir, localFilesDir);
#if GKM_HAS_VOICE_SUBTITLE_HOOKS
        if (!stopToken.stop_requested()) {
            (void)VoiceSubtitle::LoadCatalog(localFilesDir, vfs.get());
        }
#endif
    });
    if (!spawned) {
        Runtime::LogRaw(GKM_PLUGIN_LOG_WARN, "Mirror background load worker was not spawned.");
    }
    return true;
}

bool ReloadMirror() {
    const std::filesystem::path rootDir = Runtime::GetRootDir();
    const std::filesystem::path localFilesDir = Runtime::GetLocalFilesDir();

    const auto vfs = State::MountVfs(rootDir, localFilesDir);
    Font::SetLocalFilesDir(localFilesDir);
    Font::ResetBackoff();
    Texture::SetRootDirs(rootDir, localFilesDir);
    Texture::RequestRefresh();

    State::LoadAllDictionaries(rootDir, localFilesDir);
#if GKM_HAS_DESCRIPTION_HOOKS
    (void)Description::LoadConfig(localFilesDir, vfs.get());
#endif
#if GKM_HAS_VOICE_SUBTITLE_HOOKS
    (void)VoiceSubtitle::LoadCatalog(localFilesDir, vfs.get());
#endif
    return true;
}

void OnAdvPlayMirror(void* advEngine) {
    Spacing::OnAdvPlay(advEngine);
#if GKM_HAS_VOICE_SUBTITLE_HOOKS
    VoiceSubtitle::OnNativeDialogue(advEngine, true);
#endif
}

void OnAdvStopMirror(void* advEngine) {
    Spacing::OnAdvStop(advEngine);
#if GKM_HAS_VOICE_SUBTITLE_HOOKS
    VoiceSubtitle::OnNativeDialogue(advEngine, false);
#endif
}

void OnTextureDataUpdatedMirror() {
    // Update workers may not touch Unity handles; retire caches on the game thread.
    Texture::SetRootDirs(Runtime::GetRootDir(), Runtime::GetLocalFilesDir());
    Texture::RequestRefresh();
}

MirrorEntry::MirrorStats GetStatsMirror() {
    MirrorEntry::MirrorStats stats{};
    if (const auto snap = State::Text().GetSnapshot()) {
        stats.i18nCount = static_cast<uint32_t>(snap->i18nData.size());
        stats.genericCount = static_cast<uint32_t>(
            snap->genericText.size() + snap->genericSplitText.size() + snap->genericFmtText.size()
        );
    }
    stats.masterTableCount = static_cast<uint32_t>(State::Master().TableCount());
    stats.replacedTextureCount = Texture::GetReplacedTextureCount();
#if GKM_HAS_VOICE_SUBTITLE_HOOKS
    stats.voiceLineCount = VoiceSubtitle::GetCatalogLineCount();
#endif
#if GKM_HAS_DESCRIPTION_HOOKS
    stats.descriptionRuleCount = Description::GetRuleCount();
#endif
    return stats;
}

void ShutdownMirror() {
#if GKM_HAS_VOICE_SUBTITLE_HOOKS
    VoiceSubtitle::Shutdown();
#endif
#if GKM_HAS_DESCRIPTION_HOOKS
    Description::SetSuggestionOriginCallback(nullptr);
    Description::Reset();
#endif
    Texture::Reset();
    Spacing::Reset();
    Font::Reset();
    Master::Reset();
    Text::Reset();
    State::ClearAll();
}

const MirrorEntry::MirrorCallbacks kMirrorCallbacks{
    .init = &InitMirror,
    .shutdown = &ShutdownMirror,
    .reload = &ReloadMirror,
    .onAdvPlay = &OnAdvPlayMirror,
    .onAdvStop = &OnAdvStopMirror,
    .onTextureDataUpdated = &OnTextureDataUpdatedMirror,
    .getStats = &GetStatsMirror,
};

MirrorEntry::AutoRegister mirrorAutoRegister(kMirrorCallbacks);

} // namespace
} // namespace GkmLocalization::MirrorHooks
