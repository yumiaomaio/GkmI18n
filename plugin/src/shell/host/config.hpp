#pragma once

#include <gkm_plugin/abi.h>

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace GkmLocalization::Config {

enum class Flag : uint32_t {
    Enabled = 1u << 0,
    ReplaceFont = 1u << 1,
    ReplaceTexture = 1u << 2,
    UseMasterTrans = 1u << 3,
    AdvResourceTranslation = 1u << 4,
    DescriptionOrdering = 1u << 5,
    TextSpacing = 1u << 6,
    AutoCheckUpdates = 1u << 7,
    BubbleSubtitles = 1u << 8,
    BubbleHome = 1u << 9,
    BubbleDearness = 1u << 10,
    BubbleCostume = 1u << 11,
    BubbleSchedule = 1u << 12,
    BubbleLogin = 1u << 13,
    EnableComicTextures = 1u << 14,
};

// Lock-free hot-path flag read (relaxed atomic load, zero mutex contention).
[[nodiscard]] bool IsFlagSet(Flag flag) noexcept;
[[nodiscard]] uint32_t GetFlagsSnapshot() noexcept;

[[nodiscard]] inline bool IsEnabled() noexcept { return IsFlagSet(Flag::Enabled); }
[[nodiscard]] inline bool ReplaceFont() noexcept { return IsFlagSet(Flag::ReplaceFont); }
[[nodiscard]] inline bool ReplaceTexture() noexcept { return IsFlagSet(Flag::ReplaceTexture); }
[[nodiscard]] inline bool UseMasterTrans() noexcept { return IsFlagSet(Flag::UseMasterTrans); }
[[nodiscard]] inline bool AdvResourceTranslation() noexcept { return IsFlagSet(Flag::AdvResourceTranslation); }
[[nodiscard]] inline bool DescriptionOrdering() noexcept { return IsFlagSet(Flag::DescriptionOrdering); }
[[nodiscard]] inline bool TextSpacing() noexcept { return IsFlagSet(Flag::TextSpacing); }
[[nodiscard]] inline bool AutoCheckUpdates() noexcept { return IsFlagSet(Flag::AutoCheckUpdates); }
[[nodiscard]] inline bool BubbleSubtitles() noexcept { return IsFlagSet(Flag::BubbleSubtitles); }
[[nodiscard]] inline bool BubbleHome() noexcept { return IsFlagSet(Flag::BubbleHome); }
[[nodiscard]] inline bool BubbleDearness() noexcept { return IsFlagSet(Flag::BubbleDearness); }
[[nodiscard]] inline bool BubbleCostume() noexcept { return IsFlagSet(Flag::BubbleCostume); }
[[nodiscard]] inline bool BubbleSchedule() noexcept { return IsFlagSet(Flag::BubbleSchedule); }
[[nodiscard]] inline bool BubbleLogin() noexcept { return IsFlagSet(Flag::BubbleLogin); }
[[nodiscard]] inline bool EnableComicTextures() noexcept { return IsFlagSet(Flag::EnableComicTextures); }

void ResetToDefaults() noexcept;

[[nodiscard]] bool LoadFromFile(const std::filesystem::path& path);
[[nodiscard]] bool SaveToFile(const std::filesystem::path& path);

[[nodiscard]] std::string GetFallbackDataUrl();
void SetFallbackDataUrl(std::string_view url);

[[nodiscard]] std::string GetTextureApiUrl();
void SetTextureApiUrl(std::string_view url);

// Old installs upgrading from the combined texture feed get comics enabled once.
void MigrateComicTextureDefault(bool comicsPresent) noexcept;

[[nodiscard]] uint32_t GetTabCount() noexcept;
[[nodiscard]] int32_t GetTabDef(uint32_t index, GkmPluginTabDef* outDef) noexcept;

[[nodiscard]] uint32_t GetSettingCount() noexcept;
[[nodiscard]] int32_t GetSettingDef(uint32_t index, GkmPluginSettingDef* outDef) noexcept;
[[nodiscard]] int32_t GetSettingValue(const char* id, GkmPluginValue* outValue) noexcept;
[[nodiscard]] int32_t SetSettingValue(const char* id, const GkmPluginValue* value) noexcept;
[[nodiscard]] int32_t GetStringValue(const char* id, char* buffer, uint32_t capacity) noexcept;
[[nodiscard]] int32_t SetStringValue(const char* id, const char* utf8Value) noexcept;

} // namespace GkmLocalization::Config
