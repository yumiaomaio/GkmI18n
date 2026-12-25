#pragma once

#include <filesystem>

namespace GkmLocalization::MirrorHooks::Font {

// Configures the extra AssetBundle directory (typically <localFilesDir>).
void SetLocalFilesDir(const std::filesystem::path& localFilesDir);

// Installs AtlasBatch hooks (TMP_UpdateManager.DoRebuilds, TMP_FontAsset.TryAddCharacterInternal).
// Also pre-resolves font replacement reflection methods. Returns the number of hooks installed.
int InstallHooks();

// Ensures the TMP_Text's fontAsset uses the replacement Chinese font and 4096x4096 dynamic atlas.
void UpdateFont(void* tmpText);

// Clears bundle failure backoff so a subsequent UpdateFont retries loading gakumasassets.
void ResetBackoff() noexcept;

// Frees GC handles and clears all cached reflection metadata and per-asset state.
void Reset() noexcept;

} // namespace GkmLocalization::MirrorHooks::Font
