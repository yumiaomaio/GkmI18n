#pragma once

#include "mirror/engine/local.hpp"
#include "mirror/engine/master_local_rules.hpp"
#include "mirror/engine/vfs.hpp"

#include <filesystem>
#include <memory>

namespace GkmLocalization::MirrorHooks::State {

// Returns process-wide mirror engine singletons owned by the DLL.
[[nodiscard]] GakumasLocal::Local::TextDictionary& Text() noexcept;
[[nodiscard]] GakumasLocal::Local::ResourceIndex& Resources() noexcept;
[[nodiscard]] GakumasLocal::MasterLocal::Dictionary& Master() noexcept;
[[nodiscard]] std::shared_ptr<const GakumasLocal::Vfs::OverlayVfs> Vfs() noexcept;

// Wires EngineLog::SetSink -> Runtime::LogRaw and
// TextDictionary::SetExternalTranslatedPredicate -> Master::IsTranslated.
void WireCallbacks() noexcept;

// Mounts OverlayVfs (overrides/ -> local-files/ -> local-files.zip) and ensures
// native Unity assets (gakumasassets) are extracted to disk if missing.
std::shared_ptr<const GakumasLocal::Vfs::OverlayVfs> MountVfs(
    const std::filesystem::path& rootDir,
    const std::filesystem::path& localFilesDir
);

// Loads TextDictionary, ResourceIndex, and MasterLocal::Dictionary via the mounted OverlayVfs.
// Respects Config::UseMasterTrans() for master tables.
void LoadAllDictionaries(
    const std::filesystem::path& rootDir,
    const std::filesystem::path& localFilesDir
);

// Clears all dictionary snapshots and unmounts VFS on shutdown.
void ClearAll() noexcept;

} // namespace GkmLocalization::MirrorHooks::State
