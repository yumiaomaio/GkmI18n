#pragma once

#include <cstdint>
#include <filesystem>

namespace GakumasLocal::Vfs {
class OverlayVfs;
}

namespace GkmLocalization::MirrorHooks::VoiceSubtitle {

bool LoadCatalog(
    const std::filesystem::path& localFilesDir,
    const GakumasLocal::Vfs::OverlayVfs* vfs = nullptr
);
int InstallHooks();
void OnNativeDialogue(void* advEngine, bool started);
[[nodiscard]] uint32_t GetCatalogLineCount() noexcept;
void Shutdown();

} // namespace GkmLocalization::MirrorHooks::VoiceSubtitle
