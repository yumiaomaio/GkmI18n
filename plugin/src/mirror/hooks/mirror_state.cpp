/**
 * @file mirror_state.cpp
 * @brief Process-wide mirror engine singleton registry, OverlayVfs lifecycle, and callback wiring.
 *
 * Key Mechanisms:
 * - Wires EngineLog::SetSink to shell Runtime::LogRaw before any hooks run.
 * - Mounts 3-layer OverlayVfs (overrides/ -> local-files/ -> local-files.zip) and auto-extracts
 *   gakumasassets to disk when absent so Unity's AssetBundle.LoadFromFileAsync succeeds seamlessly.
 * - Wires TextDictionary external predicate to MasterLocal::Dictionary::IsTranslated
 *   so mixed-script spacing queries recognize master-table translations without allocation.
 */

#include "mirror/hooks/mirror_state.hpp"

#include "mirror/engine/engine_log.hpp"
#include "shell/host/config.hpp"
#include "shell/host/runtime.hpp"

#include <atomic>

namespace GkmLocalization::MirrorHooks::State {
namespace {

GakumasLocal::Local::TextDictionary textDictionary;
GakumasLocal::Local::ResourceIndex resourceIndex;
GakumasLocal::MasterLocal::Dictionary masterDictionary;
std::atomic<std::shared_ptr<const GakumasLocal::Vfs::OverlayVfs>> activeVfs{};

void EngineLogSink(int level, std::string_view message) {
    GkmPluginLogLevel mapped = GKM_PLUGIN_LOG_INFO;
    switch (level) {
    case 0:
        mapped = GKM_PLUGIN_LOG_DEBUG;
        break;
    case 1:
        mapped = GKM_PLUGIN_LOG_INFO;
        break;
    case 2:
        mapped = GKM_PLUGIN_LOG_WARN;
        break;
    case 3:
        mapped = GKM_PLUGIN_LOG_ERROR;
        break;
    default:
        mapped = GKM_PLUGIN_LOG_INFO;
        break;
    }
    Runtime::LogRaw(mapped, message);
}

bool MasterTranslatedPredicate(std::string_view text) {
    if (!Config::IsEnabled() || !Config::UseMasterTrans()) {
        return false;
    }
    return masterDictionary.IsTranslated(text);
}

} // namespace

GakumasLocal::Local::TextDictionary& Text() noexcept {
    return textDictionary;
}

GakumasLocal::Local::ResourceIndex& Resources() noexcept {
    return resourceIndex;
}

GakumasLocal::MasterLocal::Dictionary& Master() noexcept {
    return masterDictionary;
}

std::shared_ptr<const GakumasLocal::Vfs::OverlayVfs> Vfs() noexcept {
    return activeVfs.load(std::memory_order_acquire);
}

void WireCallbacks() noexcept {
    GakumasLocal::EngineLog::SetSink(&EngineLogSink);
    textDictionary.SetExternalTranslatedPredicate(&MasterTranslatedPredicate);
}

std::shared_ptr<const GakumasLocal::Vfs::OverlayVfs> MountVfs(
    const std::filesystem::path& rootDir,
    const std::filesystem::path& localFilesDir
) {
    auto vfs = std::make_shared<GakumasLocal::Vfs::OverlayVfs>();
    (void)vfs->Mount(rootDir, localFilesDir);

    if (vfs->HasZipArchive()) {
        Runtime::Log(
            GKM_PLUGIN_LOG_INFO,
            "OverlayVfs mounted archive ({} entries).",
            vfs->ZipEntryCount()
        );
        // Ensure Unity native font AssetBundle exists on disk for AssetBundle.LoadFromFileAsync.
        if (vfs->Exists("gakumasassets")) {
            (void)vfs->ExtractToDisk("gakumasassets", localFilesDir / L"gakumasassets", false);
        }
    }

    std::shared_ptr<const GakumasLocal::Vfs::OverlayVfs> constVfs = std::move(vfs);
    activeVfs.store(constVfs, std::memory_order_release);
    return constVfs;
}

void LoadAllDictionaries(
    const std::filesystem::path& rootDir,
    const std::filesystem::path& localFilesDir
) {
    WireCallbacks();

    auto vfs = Vfs();
    if (!vfs) {
        vfs = MountVfs(rootDir, localFilesDir);
    }

    const bool textOk = textDictionary.LoadFromVfs(*vfs);
    if (!textOk) {
        Runtime::Log(
            GKM_PLUGIN_LOG_WARN,
            "TextDictionary failed to load from '{}'.",
            localFilesDir.string()
        );
    }

    const size_t resourceCount = resourceIndex.BuildFromVfs(vfs);
    Runtime::Log(
        GKM_PLUGIN_LOG_INFO,
        "ResourceIndex loaded {} entries.",
        resourceCount
    );

    if (Config::UseMasterTrans()) {
        const bool masterOk = masterDictionary.LoadFromVfs(*vfs);
        Runtime::Log(
            masterOk ? GKM_PLUGIN_LOG_INFO : GKM_PLUGIN_LOG_WARN,
            "MasterLocal loaded {} tables (ok={}).",
            masterDictionary.TableCount(),
            masterOk
        );
    } else {
        masterDictionary.Clear();
    }
}

void ClearAll() noexcept {
    textDictionary.Clear();
    resourceIndex.Clear();
    masterDictionary.Clear();
    activeVfs.store(nullptr, std::memory_order_release);
    textDictionary.SetExternalTranslatedPredicate(nullptr);
    GakumasLocal::EngineLog::SetSink(nullptr);
}

} // namespace GkmLocalization::MirrorHooks::State
