#pragma once

#include <cstdint>
#include <filesystem>

namespace GakumasLocal::Vfs {
class OverlayVfs;
}

namespace GkmLocalization::MirrorHooks::Description {

bool LoadConfig(
    const std::filesystem::path& localFilesDir,
    const GakumasLocal::Vfs::OverlayVfs* vfs = nullptr
);
int InstallHooks();
[[nodiscard]] uint32_t GetRuleCount() noexcept;
void Reset();

} // namespace GkmLocalization::MirrorHooks::Description
