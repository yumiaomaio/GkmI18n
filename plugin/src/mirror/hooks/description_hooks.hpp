#pragma once

#include <cstdint>
#include <filesystem>
#include <string_view>

namespace GakumasLocal::Vfs {
class OverlayVfs;
}

namespace GkmLocalization::MirrorHooks::Description {

using SuggestionOriginCallback = void (*)(
    void* item,
    std::string_view table,
    std::string_view field,
    void* list
) noexcept;

void SetSuggestionOriginCallback(SuggestionOriginCallback callback) noexcept;

bool LoadConfig(
    const std::filesystem::path& localFilesDir,
    const GakumasLocal::Vfs::OverlayVfs* vfs = nullptr
);
int InstallHooks();
[[nodiscard]] uint32_t GetRuleCount() noexcept;
void Reset();

} // namespace GkmLocalization::MirrorHooks::Description
