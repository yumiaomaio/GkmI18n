#pragma once

#include <cstdint>
#include <filesystem>

namespace GkmLocalization::MirrorHooks::Texture {

// Configures texture root directories (<rootDir>/texture2d, fallback <localFilesDir>/texture2d).
void SetRootDirs(
    const std::filesystem::path& rootDir,
    const std::filesystem::path& localFilesDir
);

// Installs UnityEngine.CanvasRenderer.SetTexture(UnityEngine.Texture) hook (Unity 6 active path).
int InstallHooks();

// Returns the count of distinct localized replacement textures currently cached.
[[nodiscard]] uint32_t GetReplacedTextureCount() noexcept;

// Clears directory scan cache, negative lookup cache, and loaded handle pins so updated PNGs reload live.
void ClearCaches() noexcept;

// Marks texture caches stale; Unity handles are released on the next game-thread lookup.
void RequestRefresh() noexcept;

// Frees all cached texture GCHandles and clears caches/metadata.
void Reset() noexcept;

} // namespace GkmLocalization::MirrorHooks::Texture
