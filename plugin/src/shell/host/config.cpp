/**
 * @file config.cpp
 * @brief Data-driven plugin configuration with tabs, lock-free atomic bitmask reads, and atomic JSON writes.
 *
 * Key Mechanisms:
 * - Hot-Path Reads: Packs all boolean toggles into a single std::atomic<uint32_t> bitmask.
 * - Tabbed Metadata: Exposes General/Voice/Data tabs and dependsOn hints for ABI v2 hosts.
 * - Atomic Persistence: Writes config.json.tmp then replaces via MoveFileExW(WRITE_THROUGH).
 */

#include "shell/host/config.hpp"

#include "shell/host/runtime.hpp"

#include <nlohmann/json.hpp>

#include <windows.h>

#include <array>
#include <atomic>
#include <cstring>
#include <fstream>
#include <mutex>

namespace GkmLocalization::Config {
namespace {

constexpr const char* kDefaultFallbackDataUrl = "";
constexpr const char* kDefaultTextureApiUrl = "https://texture.gakumas.cn/api/gkms_texture_base";
constexpr size_t kMaxStringSettingLength = 2048;

struct TabMeta {
    const char* id;
    const char* labelZh;
    const char* labelEn;
    uint32_t flags;
};

constexpr std::array<TabMeta, 2> kTabs{{
    {
        .id = "general",
        .labelZh = "功能与字幕",
        .labelEn = "Features",
        .flags = GKM_PLUGIN_TAB_FLAG_NONE,
    },
    {
        .id = "data",
        .labelZh = "数据与更新",
        .labelEn = "Data & Updates",
        .flags = GKM_PLUGIN_TAB_FLAG_SHOW_HOST_UPDATE,
    },
}};

struct BoolSettingMeta {
    const char* id;
    Flag flag;
    bool defaultValue;
    uint32_t abiFlags;
    uint32_t tabIndex;
    const char* dependsOn;
    const char* titleZh;
    const char* titleEn;
    const char* descZh;
    const char* descEn;
};

constexpr std::array<BoolSettingMeta, 15> kBoolSettings{{
    {
        .id = "enabled",
        .flag = Flag::Enabled,
        .defaultValue = true,
        .abiFlags = GKM_PLUGIN_SETTING_FLAG_REQUIRES_RESTART,
        .tabIndex = 0,
        .dependsOn = nullptr,
        .titleZh = "启用汉化插件",
        .titleEn = "Enable Localization",
        .descZh = "总开关；关闭后不再安装汉化 Hook 并停用文本替换。",
        .descEn = "Master toggle for all localization hooks and text replacement.",
    },
    {
        .id = "replace_font",
        .flag = Flag::ReplaceFont,
        .defaultValue = true,
        .abiFlags = GKM_PLUGIN_SETTING_FLAG_REQUIRES_RESTART,
        .tabIndex = 0,
        .dependsOn = "enabled",
        .titleZh = "替换字体",
        .titleEn = "Replace Font",
        .descZh = "使用中文字体资源替换游戏内 TMP 字体。",
        .descEn = "Replace in-game TMP fonts with CJK font assets.",
    },
    {
        .id = "replace_texture",
        .flag = Flag::ReplaceTexture,
        .defaultValue = true,
        .abiFlags = GKM_PLUGIN_SETTING_FLAG_REQUIRES_RESTART,
        .tabIndex = 0,
        .dependsOn = "enabled",
        .titleZh = "替换贴图",
        .titleEn = "Replace Texture",
        .descZh = "启用本地化 UI 图片与贴图替换。",
        .descEn = "Enable replacement of localized UI textures and sprites.",
    },
    {
        .id = "enable_comic_textures",
        .flag = Flag::EnableComicTextures,
        .defaultValue = false,
        .abiFlags = GKM_PLUGIN_SETTING_FLAG_NONE,
        .tabIndex = 0,
        .dependsOn = "replace_texture",
        .titleZh = "漫画贴图",
        .titleEn = "Comic Textures",
        .descZh = "启用独立漫画包（texture2d/image/comic）的贴图替换；关闭后保留漫画文件但不替换。",
        .descEn = "Enable replacement from the separate comic pack (texture2d/image/comic); files are kept when disabled.",
    },
    {
        .id = "use_master_trans",
        .flag = Flag::UseMasterTrans,
        .defaultValue = true,
        .abiFlags = GKM_PLUGIN_SETTING_FLAG_REQUIRES_RESTART,
        .tabIndex = 0,
        .dependsOn = "enabled",
        .titleZh = "主数据表",
        .titleEn = "Master Tables",
        .descZh = "翻译卡牌、偶像、技能与道具等 Master 表数据。",
        .descEn = "Translate cards, idols, skills, and items in master tables.",
    },
    {
        .id = "adv_resource_translation",
        .flag = Flag::AdvResourceTranslation,
        .defaultValue = true,
        .abiFlags = GKM_PLUGIN_SETTING_FLAG_REQUIRES_RESTART,
        .tabIndex = 0,
        .dependsOn = "enabled",
        .titleZh = "剧情资源",
        .titleEn = "ADV Stories",
        .descZh = "替换 ADV 剧情脚本与文本资源。",
        .descEn = "Translate ADV story scripts and dialogue resources.",
    },
    {
        .id = "description_ordering",
        .flag = Flag::DescriptionOrdering,
        .defaultValue = true,
        .abiFlags = GKM_PLUGIN_SETTING_FLAG_REQUIRES_RESTART,
        .tabIndex = 0,
        .dependsOn = "enabled",
        .titleZh = "技能重排",
        .titleEn = "Desc Order",
        .descZh = "按中文语序重组技能与卡牌效果描述并自适应列表高度。",
        .descEn = "Reorder skill/card effect descriptions and adjust list height.",
    },
    {
        .id = "text_spacing",
        .flag = Flag::TextSpacing,
        .defaultValue = true,
        .abiFlags = GKM_PLUGIN_SETTING_FLAG_NONE,
        .tabIndex = 0,
        .dependsOn = "enabled",
        .titleZh = "文本间距",
        .titleEn = "Text Spacing",
        .descZh = "优化中英混排与剧情文本字间距及行距。",
        .descEn = "Adjust glyph and line spacing for localized Chinese text.",
    },
    {
        .id = "auto_check_updates",
        .flag = Flag::AutoCheckUpdates,
        .defaultValue = true,
        .abiFlags = GKM_PLUGIN_SETTING_FLAG_NONE,
        .tabIndex = 0,
        .dependsOn = nullptr,
        .titleZh = "自动检查",
        .titleEn = "Auto Update",
        .descZh = "启动时后台依次检查汉化数据包与贴图包新版本。",
        .descEn = "Automatically check for localization and texture pack updates on startup.",
    },
    {
        .id = "bubble_subtitles",
        .flag = Flag::BubbleSubtitles,
        .defaultValue = true,
        .abiFlags = GKM_PLUGIN_SETTING_FLAG_NONE,
        .tabIndex = 0,
        .dependsOn = "enabled",
        .titleZh = "语音气泡字幕",
        .titleEn = "Voice Bubble Subtitles",
        .descZh = "语音气泡字幕总开关。",
        .descEn = "Master toggle for floating voice subtitle bubbles.",
    },
    {
        .id = "bubble_home",
        .flag = Flag::BubbleHome,
        .defaultValue = true,
        .abiFlags = GKM_PLUGIN_SETTING_FLAG_NONE,
        .tabIndex = 0,
        .dependsOn = "bubble_subtitles",
        .titleZh = "主页",
        .titleEn = "Home",
        .descZh = "在主界面显示角色语音气泡字幕。",
        .descEn = "Show voice subtitle bubbles on the home screen.",
    },
    {
        .id = "bubble_dearness",
        .flag = Flag::BubbleDearness,
        .defaultValue = true,
        .abiFlags = GKM_PLUGIN_SETTING_FLAG_NONE,
        .tabIndex = 0,
        .dependsOn = "bubble_subtitles",
        .titleZh = "亲爱度",
        .titleEn = "Dearness",
        .descZh = "在亲爱度界面显示角色语音气泡字幕。",
        .descEn = "Show voice subtitle bubbles on the dearness screen.",
    },
    {
        .id = "bubble_costume",
        .flag = Flag::BubbleCostume,
        .defaultValue = true,
        .abiFlags = GKM_PLUGIN_SETTING_FLAG_NONE,
        .tabIndex = 0,
        .dependsOn = "bubble_subtitles",
        .titleZh = "换装",
        .titleEn = "Costume",
        .descZh = "在换装界面显示角色语音气泡字幕。",
        .descEn = "Show voice subtitle bubbles on the costume screen.",
    },
    {
        .id = "bubble_schedule",
        .flag = Flag::BubbleSchedule,
        .defaultValue = true,
        .abiFlags = GKM_PLUGIN_SETTING_FLAG_NONE,
        .tabIndex = 0,
        .dependsOn = "bubble_subtitles",
        .titleZh = "日程",
        .titleEn = "Schedule",
        .descZh = "在育成日程界面显示角色语音气泡字幕。",
        .descEn = "Show voice subtitle bubbles on the schedule screen.",
    },
    {
        .id = "bubble_login",
        .flag = Flag::BubbleLogin,
        .defaultValue = true,
        .abiFlags = GKM_PLUGIN_SETTING_FLAG_NONE,
        .tabIndex = 0,
        .dependsOn = "bubble_subtitles",
        .titleZh = "登录",
        .titleEn = "Login",
        .descZh = "在登录奖励界面显示角色语音气泡字幕。",
        .descEn = "Show voice subtitle bubbles on the login screen.",
    },
}};

enum class StringSettingKey {
    FallbackDataUrl,
    TextureApiUrl,
};

struct StringSettingMeta {
    const char* id;
    StringSettingKey key;
    uint32_t tabIndex;
    const char* defaultString;
    const char* placeholderZh;
    const char* placeholderEn;
    const char* titleZh;
    const char* titleEn;
    const char* descZh;
    const char* descEn;
};

constexpr std::array<StringSettingMeta, 2> kStringSettings{{
    {
        .id = "fallback_data_url",
        .key = StringSettingKey::FallbackDataUrl,
        .tabIndex = 1,
        .defaultString = kDefaultFallbackDataUrl,
        .placeholderZh = "留空使用默认 GitHub 通道",
        .placeholderEn = "Leave empty for GitHub",
        .titleZh = "备用数据通道 URL",
        .titleEn = "Fallback Data URL",
        .descZh = "当 GitHub 不可达时使用的备用汉化包基址 URL，留空则仅使用默认 GitHub 通道。",
        .descEn = "Optional mirror base URL when GitHub is unreachable; leave empty for default GitHub channel.",
    },
    {
        .id = "texture_api_url",
        .key = StringSettingKey::TextureApiUrl,
        .tabIndex = 1,
        .defaultString = kDefaultTextureApiUrl,
        .placeholderZh = "输入贴图包 API 地址",
        .placeholderEn = "Enter texture pack API URL",
        .titleZh = "贴图包 API 地址",
        .titleEn = "Texture Pack API URL",
        .descZh = "用于检查和下载本地化贴图包的 Release API 地址。",
        .descEn = "Release API endpoint used to check and download localized texture packs.",
    },
}};

constexpr uint32_t ComputeDefaultFlags() noexcept {
    uint32_t bits = 0;
    for (const auto& meta : kBoolSettings) {
        if (meta.defaultValue) {
            bits |= static_cast<uint32_t>(meta.flag);
        }
    }
    return bits;
}

std::atomic<uint32_t> flags{ComputeDefaultFlags()};
std::mutex stringMutex;
std::string fallbackDataUrl{kDefaultFallbackDataUrl};
std::string textureApiUrl{kDefaultTextureApiUrl};
bool comicSettingSpecified = false;

std::string NormalizeTextureApiUrl(std::string value) {
    const auto start = value.find_first_not_of(" \r\n\t");
    if (start == std::string::npos) {
        return kDefaultTextureApiUrl;
    }
    value.erase(0, start);
    value.erase(value.find_last_not_of(" \r\n\t") + 1);
    auto key = value;
    while (key.ends_with('/')) {
        key.pop_back();
    }
    if (key == "http://texture.gakumas.cn/api/gkms_texture_data" ||
        key == "https://texture.gakumas.cn/api/gkms_texture_data" ||
        key == "http://texture.gakumas.cn/api/gkms_texture_base" ||
        key == "https://github.com/chihya72/gkms_texture_data" ||
        key == "https://api.github.com/repos/chihya72/gkms_texture_data/releases" ||
        key == "https://api.github.com/repos/chihya72/gkms_texture_data/releases/latest") {
        return kDefaultTextureApiUrl;
    }
    return value;
}

const BoolSettingMeta* FindBoolMetaById(std::string_view id) noexcept {
    for (const auto& meta : kBoolSettings) {
        if (id == meta.id) {
            return &meta;
        }
    }
    return nullptr;
}

const StringSettingMeta* FindStringMetaById(std::string_view id) noexcept {
    for (const auto& meta : kStringSettings) {
        if (id == meta.id) {
            return &meta;
        }
    }
    return nullptr;
}

std::string& SelectStringSlot(StringSettingKey key) noexcept {
    switch (key) {
    case StringSettingKey::FallbackDataUrl:
        return fallbackDataUrl;
    case StringSettingKey::TextureApiUrl:
    default:
        return textureApiUrl;
    }
}

void ApplyFlagBit(Flag flag, bool value) noexcept {
    const uint32_t bit = static_cast<uint32_t>(flag);
    if (value) {
        flags.fetch_or(bit, std::memory_order_relaxed);
    } else {
        flags.fetch_and(~bit, std::memory_order_relaxed);
    }
}

} // namespace

bool IsFlagSet(Flag flag) noexcept {
    return (flags.load(std::memory_order_relaxed) & static_cast<uint32_t>(flag)) != 0;
}

uint32_t GetFlagsSnapshot() noexcept {
    return flags.load(std::memory_order_relaxed);
}

void ResetToDefaults() noexcept {
    flags.store(ComputeDefaultFlags(), std::memory_order_relaxed);
    comicSettingSpecified = false;
    std::scoped_lock lock(stringMutex);
    fallbackDataUrl = kDefaultFallbackDataUrl;
    textureApiUrl = kDefaultTextureApiUrl;
}

bool LoadFromFile(const std::filesystem::path& path) {
    ResetToDefaults();

    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec)) {
        return false;
    }

    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) {
        Runtime::Log(GKM_PLUGIN_LOG_WARN, "Failed to open config file for reading.");
        return false;
    }

    nlohmann::json json;
    try {
        in >> json;
    } catch (const nlohmann::json::exception& ex) {
        Runtime::Log(GKM_PLUGIN_LOG_WARN, "Invalid config JSON ({}); using defaults.", ex.what());
        return false;
    }
    if (!json.is_object()) {
        Runtime::LogRaw(GKM_PLUGIN_LOG_WARN, "Config JSON root is not an object; using defaults.");
        return false;
    }

    uint32_t nextFlags = ComputeDefaultFlags();
    for (const auto& meta : kBoolSettings) {
        if (!json.contains(meta.id)) {
            continue;
        }
        const auto& node = json[meta.id];
        if (!node.is_boolean()) {
            continue;
        }
        const uint32_t bit = static_cast<uint32_t>(meta.flag);
        if (node.get<bool>()) {
            nextFlags |= bit;
        } else {
            nextFlags &= ~bit;
        }
    }
    flags.store(nextFlags, std::memory_order_relaxed);
    comicSettingSpecified = json.contains("enable_comic_textures");

    std::scoped_lock lock(stringMutex);
    for (const auto& meta : kStringSettings) {
        if (const auto it = json.find(meta.id); it != json.end() && it->is_string()) {
            SelectStringSlot(meta.key) = it->get<std::string>();
        }
    }
    textureApiUrl = NormalizeTextureApiUrl(textureApiUrl);
    return true;
}

bool SaveToFile(const std::filesystem::path& path) {
    std::error_code ec;
    if (const auto parent = path.parent_path(); !parent.empty()) {
        std::filesystem::create_directories(parent, ec);
        if (ec) {
            Runtime::Log(GKM_PLUGIN_LOG_ERROR, "Failed to create config directory: {}", ec.message());
            return false;
        }
    }

    nlohmann::json json = nlohmann::json::object();
    const uint32_t snapshot = flags.load(std::memory_order_relaxed);
    for (const auto& meta : kBoolSettings) {
        json[meta.id] = (snapshot & static_cast<uint32_t>(meta.flag)) != 0;
    }
    {
        std::scoped_lock lock(stringMutex);
        if (!fallbackDataUrl.empty()) {
            json["fallback_data_url"] = fallbackDataUrl;
        }
        if (!textureApiUrl.empty()) {
            json["texture_api_url"] = textureApiUrl;
        }
    }

    std::filesystem::path tmpPath = path;
    tmpPath += L".tmp";

    {
        std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc);
        if (!out.is_open()) {
            Runtime::LogRaw(GKM_PLUGIN_LOG_ERROR, "Failed to open temporary config file for writing.");
            return false;
        }
        const std::string serialized = json.dump(2) + '\n';
        out.write(serialized.data(), static_cast<std::streamsize>(serialized.size()));
        out.flush();
        if (!out) {
            out.close();
            std::filesystem::remove(tmpPath, ec);
            Runtime::LogRaw(GKM_PLUGIN_LOG_ERROR, "Failed to write temporary config file.");
            return false;
        }
    }

    if (!MoveFileExW(
            tmpPath.c_str(),
            path.c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH
        )) {
        const DWORD err = GetLastError();
        std::filesystem::remove(tmpPath, ec);
        Runtime::Log(GKM_PLUGIN_LOG_ERROR, "Atomic config rename failed (Win32 error {}).", err);
        return false;
    }
    return true;
}

std::string GetFallbackDataUrl() {
    std::scoped_lock lock(stringMutex);
    return fallbackDataUrl;
}

void SetFallbackDataUrl(std::string_view url) {
    std::scoped_lock lock(stringMutex);
    fallbackDataUrl.assign(url);
}

std::string GetTextureApiUrl() {
    std::scoped_lock lock(stringMutex);
    return textureApiUrl;
}

void SetTextureApiUrl(std::string_view url) {
    std::scoped_lock lock(stringMutex);
    textureApiUrl = NormalizeTextureApiUrl(std::string(url));
}

void MigrateComicTextureDefault(bool comicsPresent) noexcept {
    if (comicsPresent && !comicSettingSpecified) {
        ApplyFlagBit(Flag::EnableComicTextures, true);
    }
    comicSettingSpecified = true;
}

uint32_t GetTabCount() noexcept {
    return static_cast<uint32_t>(kTabs.size());
}

int32_t GetTabDef(uint32_t index, GkmPluginTabDef* outDef) noexcept {
    if (!outDef) {
        return GKM_PLUGIN_INVALID_ARGUMENT;
    }
    if (outDef->structSize != 0 && outDef->structSize < sizeof(GkmPluginTabDef)) {
        return GKM_PLUGIN_INVALID_ARGUMENT;
    }
    if (index >= kTabs.size()) {
        return GKM_PLUGIN_NOT_FOUND;
    }

    const TabMeta& tab = kTabs[index];
    *outDef = GkmPluginTabDef{
        .structSize = sizeof(GkmPluginTabDef),
        .id = tab.id,
        .labelZh = tab.labelZh,
        .labelEn = tab.labelEn,
        .flags = tab.flags,
    };
    return GKM_PLUGIN_OK;
}

uint32_t GetSettingCount() noexcept {
    return static_cast<uint32_t>(kBoolSettings.size() + kStringSettings.size());
}

int32_t GetSettingDef(uint32_t index, GkmPluginSettingDef* outDef) noexcept {
    if (!outDef) {
        return GKM_PLUGIN_INVALID_ARGUMENT;
    }
    if (outDef->structSize != 0 && outDef->structSize < sizeof(GkmPluginSettingDef)) {
        return GKM_PLUGIN_INVALID_ARGUMENT;
    }

    if (index < kBoolSettings.size()) {
        const BoolSettingMeta& meta = kBoolSettings[index];
        *outDef = GkmPluginSettingDef{
            .structSize = sizeof(GkmPluginSettingDef),
            .id = meta.id,
            .type = GKM_PLUGIN_SETTING_BOOLEAN,
            .flags = meta.abiFlags,
            .defaultValue = GkmPluginValue{
                .type = GKM_PLUGIN_SETTING_BOOLEAN,
                .boolValue = meta.defaultValue ? 1 : 0,
                .intValue = 0,
                .floatValue = 0.0f,
            },
            .minValue = 0.0f,
            .maxValue = 1.0f,
            .step = 1.0f,
            .titleZh = meta.titleZh,
            .titleEn = meta.titleEn,
            .descZh = meta.descZh,
            .descEn = meta.descEn,
            .options = nullptr,
            .optionCount = 0,
            .tabIndex = meta.tabIndex,
            .dependsOn = meta.dependsOn,
            .defaultString = nullptr,
            .placeholderZh = nullptr,
            .placeholderEn = nullptr,
        };
        return GKM_PLUGIN_OK;
    }

    const size_t strIndex = index - kBoolSettings.size();
    if (strIndex < kStringSettings.size()) {
        const StringSettingMeta& meta = kStringSettings[strIndex];
        *outDef = GkmPluginSettingDef{
            .structSize = sizeof(GkmPluginSettingDef),
            .id = meta.id,
            .type = GKM_PLUGIN_SETTING_STRING,
            .flags = GKM_PLUGIN_SETTING_FLAG_NONE,
            .defaultValue = GkmPluginValue{
                .type = GKM_PLUGIN_SETTING_STRING,
                .boolValue = 0,
                .intValue = 0,
                .floatValue = 0.0f,
            },
            .minValue = 0.0f,
            .maxValue = 0.0f,
            .step = 0.0f,
            .titleZh = meta.titleZh,
            .titleEn = meta.titleEn,
            .descZh = meta.descZh,
            .descEn = meta.descEn,
            .options = nullptr,
            .optionCount = 0,
            .tabIndex = meta.tabIndex,
            .dependsOn = nullptr,
            .defaultString = meta.defaultString,
            .placeholderZh = meta.placeholderZh,
            .placeholderEn = meta.placeholderEn,
        };
        return GKM_PLUGIN_OK;
    }

    return GKM_PLUGIN_NOT_FOUND;
}

int32_t GetSettingValue(const char* id, GkmPluginValue* outValue) noexcept {
    if (!id || !outValue) {
        return GKM_PLUGIN_INVALID_ARGUMENT;
    }
    if (const BoolSettingMeta* meta = FindBoolMetaById(id)) {
        *outValue = GkmPluginValue{
            .type = GKM_PLUGIN_SETTING_BOOLEAN,
            .boolValue = IsFlagSet(meta->flag) ? 1 : 0,
            .intValue = 0,
            .floatValue = 0.0f,
        };
        return GKM_PLUGIN_OK;
    }
    if (FindStringMetaById(id)) {
        return GKM_PLUGIN_INVALID_ARGUMENT;
    }
    return GKM_PLUGIN_NOT_FOUND;
}

int32_t SetSettingValue(const char* id, const GkmPluginValue* value) noexcept {
    if (!id || !value) {
        return GKM_PLUGIN_INVALID_ARGUMENT;
    }
    if (value->type != GKM_PLUGIN_SETTING_BOOLEAN) {
        return GKM_PLUGIN_INVALID_ARGUMENT;
    }
    const BoolSettingMeta* meta = FindBoolMetaById(id);
    if (!meta) {
        return FindStringMetaById(id) ? GKM_PLUGIN_INVALID_ARGUMENT : GKM_PLUGIN_NOT_FOUND;
    }
    ApplyFlagBit(meta->flag, value->boolValue != 0);
    return GKM_PLUGIN_OK;
}

int32_t GetStringValue(const char* id, char* buffer, uint32_t capacity) noexcept {
    if (!id || !buffer || capacity == 0) {
        return GKM_PLUGIN_INVALID_ARGUMENT;
    }
    const StringSettingMeta* meta = FindStringMetaById(id);
    if (!meta) {
        return FindBoolMetaById(id) ? GKM_PLUGIN_INVALID_ARGUMENT : GKM_PLUGIN_NOT_FOUND;
    }

    std::scoped_lock lock(stringMutex);
    const std::string& value = SelectStringSlot(meta->key);
    const size_t maxCopy = static_cast<size_t>(capacity - 1);
    const size_t copyLen = value.size() < maxCopy ? value.size() : maxCopy;
    if (copyLen > 0) {
        std::memcpy(buffer, value.data(), copyLen);
    }
    buffer[copyLen] = '\0';
    return value.size() < static_cast<size_t>(capacity) ? GKM_PLUGIN_OK : GKM_PLUGIN_INVALID_ARGUMENT;
}

int32_t SetStringValue(const char* id, const char* utf8Value) noexcept {
    if (!id || !utf8Value) {
        return GKM_PLUGIN_INVALID_ARGUMENT;
    }
    const StringSettingMeta* meta = FindStringMetaById(id);
    if (!meta) {
        return FindBoolMetaById(id) ? GKM_PLUGIN_INVALID_ARGUMENT : GKM_PLUGIN_NOT_FOUND;
    }
    const std::string_view view(utf8Value);
    if (view.size() > kMaxStringSettingLength) {
        return GKM_PLUGIN_INVALID_ARGUMENT;
    }

    std::scoped_lock lock(stringMutex);
    if (meta->key == StringSettingKey::TextureApiUrl) {
        textureApiUrl = NormalizeTextureApiUrl(std::string(view));
    } else {
        SelectStringSlot(meta->key).assign(view);
    }
    return GKM_PLUGIN_OK;
}

} // namespace GkmLocalization::Config
