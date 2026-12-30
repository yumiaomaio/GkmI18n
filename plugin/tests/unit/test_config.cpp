/**
 * @file test_config.cpp
 * @brief Unit tests for shell configuration tabs, dependencies, string settings, and atomic JSON persistence.
 */

#include "shell/host/config.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

namespace {

#define CHECK(expr)                                                                                                    \
    do {                                                                                                               \
        if (!(expr)) {                                                                                                 \
            std::cerr << "CHECK failed at " << __FILE__ << ":" << __LINE__ << ": " << #expr << "\n";                  \
            std::exit(1);                                                                                              \
        }                                                                                                              \
    } while (false)

std::filesystem::path MakeTempDir(const char* name) {
    char* envTemp = nullptr;
    size_t len = 0;
    std::filesystem::path base = std::filesystem::temp_directory_path();
    if (_dupenv_s(&envTemp, &len, "TEMP") == 0 && envTemp) {
        base = envTemp;
        std::free(envTemp);
    }
    const std::filesystem::path dir = base / name;
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);
    return dir;
}

void WriteFilePlain(const std::filesystem::path& path, const std::string& content) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << content;
}

void TestTabsAndDefaults() {
    using namespace GkmLocalization::Config;
    ResetToDefaults();
    CHECK(IsEnabled());
    CHECK(ReplaceFont());
    CHECK(ReplaceTexture());
    CHECK(UseMasterTrans());
    CHECK(AdvResourceTranslation());
    CHECK(DescriptionOrdering());
    CHECK(TextSpacing());
    CHECK(AutoCheckUpdates());
    CHECK(BubbleSubtitles());
    CHECK(BubbleHome());
    CHECK(BubbleDearness());
    CHECK(BubbleCostume());
    CHECK(BubbleSchedule());
    CHECK(BubbleLogin());
    CHECK(!EnableComicTextures());
    CHECK(GetFallbackDataUrl().empty());
    CHECK(GetTextureApiUrl() == "https://texture.gakumas.cn/api/gkms_texture_base");

    CHECK(GetTabCount() == 2);
    GkmPluginTabDef tab{};
    tab.structSize = sizeof(tab);
    CHECK(GetTabDef(0, &tab) == GKM_PLUGIN_OK);
    CHECK(std::string(tab.id) == "general");
    CHECK(tab.labelZh != nullptr && tab.labelEn != nullptr);

    CHECK(GetTabDef(1, &tab) == GKM_PLUGIN_OK);
    CHECK(std::string(tab.id) == "data");

    CHECK(GetTabDef(2, &tab) == GKM_PLUGIN_NOT_FOUND);
    CHECK(GetTabDef(0, nullptr) == GKM_PLUGIN_INVALID_ARGUMENT);

    const uint32_t count = GetSettingCount();
    CHECK(count == 17);

    uint32_t boolCount = 0;
    uint32_t stringCount = 0;
    for (uint32_t i = 0; i < count; ++i) {
        GkmPluginSettingDef def{};
        def.structSize = sizeof(def);
        CHECK(GetSettingDef(i, &def) == GKM_PLUGIN_OK);
        CHECK(def.id != nullptr);
        CHECK(def.titleZh != nullptr && def.titleEn != nullptr);

        const std::string id(def.id);
        if (def.type == GKM_PLUGIN_SETTING_BOOLEAN) {
            ++boolCount;
            if (id == "enabled") {
                CHECK(def.tabIndex == 0);
                CHECK(def.dependsOn == nullptr);
            } else if (id == "auto_check_updates") {
                CHECK(def.tabIndex == 0);
                CHECK(def.dependsOn == nullptr);
            } else if (id == "bubble_subtitles") {
                CHECK(def.tabIndex == 0);
                CHECK(def.dependsOn != nullptr && std::string(def.dependsOn) == "enabled");
            } else if (id == "enable_comic_textures") {
                CHECK(def.tabIndex == 0);
                CHECK(def.dependsOn != nullptr && std::string(def.dependsOn) == "replace_texture");
            } else if (id.starts_with("bubble_")) {
                CHECK(def.tabIndex == 0);
                CHECK(def.dependsOn != nullptr && std::string(def.dependsOn) == "bubble_subtitles");
            } else {
                CHECK(def.tabIndex == 0);
                CHECK(def.dependsOn != nullptr && std::string(def.dependsOn) == "enabled");
            }
        } else if (def.type == GKM_PLUGIN_SETTING_STRING) {
            ++stringCount;
            CHECK(def.tabIndex == 1);
            CHECK(def.defaultString != nullptr);
            CHECK(def.placeholderZh != nullptr && def.placeholderEn != nullptr);
        } else {
            CHECK(false);
        }
    }
    CHECK(boolCount == 15);
    CHECK(stringCount == 2);

    GkmPluginSettingDef outOfRange{};
    CHECK(GetSettingDef(count, &outOfRange) == GKM_PLUGIN_NOT_FOUND);
    CHECK(GetSettingDef(0, nullptr) == GKM_PLUGIN_INVALID_ARGUMENT);
}

void TestAbiSetGetAndValidation() {
    using namespace GkmLocalization::Config;
    ResetToDefaults();

    GkmPluginValue val{
        .type = GKM_PLUGIN_SETTING_BOOLEAN,
        .boolValue = 0,
        .intValue = 0,
        .floatValue = 0.0f,
    };
    CHECK(SetSettingValue("bubble_home", &val) == GKM_PLUGIN_OK);
    CHECK(!BubbleHome());
    CHECK(BubbleDearness());

    GkmPluginValue readBack{};
    CHECK(GetSettingValue("bubble_home", &readBack) == GKM_PLUGIN_OK);
    CHECK(readBack.type == GKM_PLUGIN_SETTING_BOOLEAN);
    CHECK(readBack.boolValue == 0);

    GkmPluginValue wrongType{
        .type = GKM_PLUGIN_SETTING_INTEGER,
        .boolValue = 1,
        .intValue = 1,
        .floatValue = 0.0f,
    };
    CHECK(SetSettingValue("bubble_home", &wrongType) == GKM_PLUGIN_INVALID_ARGUMENT);
    CHECK(SetSettingValue("unknown_key", &val) == GKM_PLUGIN_NOT_FOUND);
    CHECK(GetSettingValue("fallback_data_url", &readBack) == GKM_PLUGIN_INVALID_ARGUMENT);
    CHECK(SetSettingValue("fallback_data_url", &val) == GKM_PLUGIN_INVALID_ARGUMENT);

    char buf[256]{};
    CHECK(GetStringValue("texture_api_url", buf, sizeof(buf)) == GKM_PLUGIN_OK);
    CHECK(std::string(buf) == "https://texture.gakumas.cn/api/gkms_texture_base");
    // Legacy combined feed URLs migrate to the split base feed.
    CHECK(SetStringValue("texture_api_url", "https://texture.gakumas.cn/api/gkms_texture_data") == GKM_PLUGIN_OK);
    CHECK(GetTextureApiUrl() == "https://texture.gakumas.cn/api/gkms_texture_base");

    CHECK(SetStringValue("fallback_data_url", "https://mirror.example.com/data/") == GKM_PLUGIN_OK);
    CHECK(GetStringValue("fallback_data_url", buf, sizeof(buf)) == GKM_PLUGIN_OK);
    CHECK(std::string(buf) == "https://mirror.example.com/data/");

    // Truncation / invalid argument checks.
    char tiny[8]{};
    CHECK(GetStringValue("fallback_data_url", tiny, sizeof(tiny)) == GKM_PLUGIN_INVALID_ARGUMENT);
    CHECK(tiny[7] == '\0');
    CHECK(GetStringValue("fallback_data_url", buf, 0) == GKM_PLUGIN_INVALID_ARGUMENT);
    CHECK(GetStringValue("fallback_data_url", nullptr, 64) == GKM_PLUGIN_INVALID_ARGUMENT);
    CHECK(GetStringValue("bubble_home", buf, sizeof(buf)) == GKM_PLUGIN_INVALID_ARGUMENT);
    CHECK(GetStringValue("missing_key", buf, sizeof(buf)) == GKM_PLUGIN_NOT_FOUND);
    CHECK(SetStringValue("bubble_home", "abc") == GKM_PLUGIN_INVALID_ARGUMENT);
    CHECK(SetStringValue("missing_key", "abc") == GKM_PLUGIN_NOT_FOUND);
    CHECK(SetStringValue("fallback_data_url", nullptr) == GKM_PLUGIN_INVALID_ARGUMENT);

    const std::string tooLong(3000, 'a');
    CHECK(SetStringValue("fallback_data_url", tooLong.c_str()) == GKM_PLUGIN_INVALID_ARGUMENT);
}

void TestPersistenceAndStringUrls() {
    using namespace GkmLocalization::Config;
    const auto dir = MakeTempDir("config_roundtrip");
    const auto path = dir / "config.json";

    ResetToDefaults();
    GkmPluginValue off{
        .type = GKM_PLUGIN_SETTING_BOOLEAN,
        .boolValue = 0,
        .intValue = 0,
        .floatValue = 0.0f,
    };
    CHECK(SetSettingValue("enabled", &off) == GKM_PLUGIN_OK);
    CHECK(SetSettingValue("replace_texture", &off) == GKM_PLUGIN_OK);
    CHECK(SetSettingValue("bubble_login", &off) == GKM_PLUGIN_OK);
    CHECK(SetStringValue("fallback_data_url", "https://mirror.example.com/gakumas/") == GKM_PLUGIN_OK);
    CHECK(SetStringValue("texture_api_url", "https://custom.example.com/api/tex") == GKM_PLUGIN_OK);

    CHECK(SaveToFile(path));
    CHECK(std::filesystem::exists(path));
    CHECK(!std::filesystem::exists(dir / "config.json.tmp"));

    ResetToDefaults();
    CHECK(IsEnabled());
    CHECK(GetFallbackDataUrl().empty());
    CHECK(GetTextureApiUrl() == "https://texture.gakumas.cn/api/gkms_texture_base");

    CHECK(LoadFromFile(path));
    CHECK(!IsEnabled());
    CHECK(!ReplaceTexture());
    CHECK(!BubbleLogin());
    CHECK(ReplaceFont());
    CHECK(GetFallbackDataUrl() == "https://mirror.example.com/gakumas/");
    CHECK(GetTextureApiUrl() == "https://custom.example.com/api/tex");

    {
        std::ofstream bad(path, std::ios::binary | std::ios::trunc);
        bad << "{not valid json";
    }
    CHECK(!LoadFromFile(path));
    CHECK(IsEnabled());
    CHECK(GetFallbackDataUrl().empty());
    CHECK(GetTextureApiUrl() == "https://texture.gakumas.cn/api/gkms_texture_base");
}

void TestComicMigration() {
    using namespace GkmLocalization::Config;
    const auto dir = MakeTempDir("config_comic_migration");
    const auto path = dir / "config.json";

    ResetToDefaults();
    MigrateComicTextureDefault(true);
    CHECK(EnableComicTextures());

    // A config that never stored the comic key keeps the legacy comics enabled.
    WriteFilePlain(path, R"({"enabled":true,"replace_texture":true})");
    CHECK(LoadFromFile(path));
    CHECK(!EnableComicTextures());
    MigrateComicTextureDefault(true);
    CHECK(EnableComicTextures());

    // An explicit stored choice is never overridden.
    WriteFilePlain(path, R"({"enable_comic_textures":false})");
    CHECK(LoadFromFile(path));
    CHECK(!EnableComicTextures());
    MigrateComicTextureDefault(true);
    CHECK(!EnableComicTextures());
}

} // namespace

int main() {
    TestTabsAndDefaults();
    TestAbiSetGetAndValidation();
    TestPersistenceAndStringUrls();
    TestComicMigration();
    std::cout << "loc_unit_config PASS\n";
    return 0;
}
