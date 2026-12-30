/**
 * @file test_dll_api.cpp
 * @brief Smoke test loading gkms-localization.dll and exercising the universal GkmPlugin C ABI v1 contract.
 */

#include <gkm_plugin/abi.h>

#include <windows.h>

#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

#ifndef GKM_LOCALIZATION_DLL_PATH
#error "GKM_LOCALIZATION_DLL_PATH must be defined"
#endif

namespace {

#define CHECK(expr)                                                                                                    \
    do {                                                                                                               \
        if (!(expr)) {                                                                                                 \
            std::cerr << "CHECK failed at " << __FILE__ << ":" << __LINE__ << ": " << #expr << "\n";                  \
            std::exit(1);                                                                                              \
        }                                                                                                              \
    } while (false)

int logCount = 0;

struct SubEntry {
    std::string eventName;
    GkmPluginEventCallback callback = nullptr;
    void* userData = nullptr;
};
std::vector<SubEntry> subscriptions;

void MockLog(void*, int32_t, const char*) {
    ++logCount;
}

int32_t MockRegisterHook(void*, const char*, void*, void*, void**) {
    return GKM_PLUGIN_OK;
}

int32_t MockSubscribeEvent(void*, const char* eventName, GkmPluginEventCallback cb, void* userData) {
    if (!eventName || !cb) return GKM_PLUGIN_INVALID_ARGUMENT;
    subscriptions.push_back({eventName, cb, userData});
    return GKM_PLUGIN_OK;
}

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

} // namespace

int main() {
    static_assert(GKM_PLUGIN_ABI_VERSION == 1u);

    HMODULE dll = LoadLibraryW(std::filesystem::path(GKM_LOCALIZATION_DLL_PATH).c_str());
    CHECK(dll != nullptr);

    auto getApi = reinterpret_cast<GkmPluginGetApiFn>(GetProcAddress(dll, "GkmPluginGetApi"));
    CHECK(getApi != nullptr);

    CHECK(getApi(0) == nullptr);
    CHECK(getApi(GKM_PLUGIN_ABI_VERSION + 1) == nullptr);

    const GkmPluginApi* api = getApi(GKM_PLUGIN_ABI_VERSION);
    CHECK(api != nullptr);
    CHECK(api->abiVersion == 1u);
    CHECK(api->structSize >= sizeof(GkmPluginApi));
    CHECK(api->getState != nullptr);
    CHECK(api->getTabCount != nullptr);
    CHECK(api->getTabDef != nullptr);
    CHECK(api->getStringSettingValue != nullptr);
    CHECK(api->setStringSettingValue != nullptr);
    CHECK(api->getStatusRowCount != nullptr);
    CHECK(api->getStatusRow != nullptr);
    CHECK(api->invokeAction != nullptr);

    const auto rootDir = MakeTempDir("dll_api_test");
    const std::string rootUtf8 = rootDir.string();

    CHECK(api->invokeAction("texture_pack") == GKM_PLUGIN_NOT_INITIALIZED);

    GkmPluginHost host{
        .abiVersion = GKM_PLUGIN_ABI_VERSION,
        .structSize = sizeof(GkmPluginHost),
        .context = nullptr,
        .log = &MockLog,
        .registerHook = &MockRegisterHook,
        .subscribeEvent = &MockSubscribeEvent,
        .notify = nullptr,
        .toast = nullptr,
        .confirm = nullptr,
    };

    CHECK(api->init(nullptr, rootUtf8.c_str()) == GKM_PLUGIN_INVALID_ARGUMENT);
    CHECK(api->init(&host, rootUtf8.c_str()) == GKM_PLUGIN_OK);
    CHECK(std::filesystem::exists(rootDir / "config.json"));
    CHECK(api->getState() == GKM_PLUGIN_STATE_READY);

    // Must subscribe to adv.play and adv.stop via generic host event bus.
    bool subPlay = false;
    bool subStop = false;
    for (const auto& s : subscriptions) {
        if (s.eventName == GKM_PLUGIN_EVENT_ADV_PLAY) {
            subPlay = true;
            s.callback(GKM_PLUGIN_EVENT_ADV_PLAY, nullptr, s.userData);
        }
        if (s.eventName == GKM_PLUGIN_EVENT_ADV_STOP) {
            subStop = true;
            s.callback(GKM_PLUGIN_EVENT_ADV_STOP, nullptr, s.userData);
        }
    }
    CHECK(subPlay);
    CHECK(subStop);

    CHECK(api->getTabCount() == 2);
    GkmPluginTabDef tab{};
    tab.structSize = sizeof(tab);
    CHECK(api->getTabDef(0, &tab) == GKM_PLUGIN_OK);
    CHECK(std::string(tab.id) == "general");
    CHECK(tab.flags == GKM_PLUGIN_TAB_FLAG_NONE);
    CHECK(api->getTabDef(1, &tab) == GKM_PLUGIN_OK);
    CHECK(std::string(tab.id) == "data");
    CHECK((tab.flags & GKM_PLUGIN_TAB_FLAG_SHOW_HOST_UPDATE) != 0u);

    const uint32_t settingCount = api->getSettingCount();
    CHECK(settingCount == 17);

    GkmPluginSettingDef def{};
    def.structSize = sizeof(def);
    CHECK(api->getSettingDef(0, &def) == GKM_PLUGIN_OK);
    CHECK(def.id != nullptr);
    CHECK(def.tabIndex == 0);

    GkmPluginValue off{
        .type = GKM_PLUGIN_SETTING_BOOLEAN,
        .boolValue = 0,
        .intValue = 0,
        .floatValue = 0.0f,
    };
    CHECK(api->setSettingValue("text_spacing", &off) == GKM_PLUGIN_OK);
    CHECK(api->setStringSettingValue("fallback_data_url", "https://mirror.example.com/") == GKM_PLUGIN_OK);
    CHECK(api->saveSettings() == GKM_PLUGIN_OK);

    GkmPluginValue readBack{};
    CHECK(api->getSettingValue("text_spacing", &readBack) == GKM_PLUGIN_OK);
    CHECK(readBack.boolValue == 0);

    char urlBuf[256]{};
    CHECK(api->getStringSettingValue("fallback_data_url", urlBuf, sizeof(urlBuf)) == GKM_PLUGIN_OK);
    CHECK(std::string(urlBuf) == "https://mirror.example.com/");

    // Declarative status rows on tab 1
    CHECK(api->getStatusRowCount() == 3u);
    GkmPluginStatusRow row0{};
    row0.structSize = sizeof(row0);
    CHECK(api->getStatusRow(0, &row0) == GKM_PLUGIN_OK);
    CHECK(row0.tabIndex == 1u);
    CHECK(std::string(row0.id) == "data_pack");
    CHECK(row0.showProgress == 0);
    CHECK(row0.progress < 0.0f);

    GkmPluginStatusRow row1{};
    row1.structSize = sizeof(row1);
    CHECK(api->getStatusRow(1, &row1) == GKM_PLUGIN_OK);
    CHECK(row1.tabIndex == 1u);
    CHECK(std::string(row1.id) == "texture_pack");
    GkmPluginStatusRow row2{};
    row2.structSize = sizeof(row2);
    CHECK(api->getStatusRow(2, &row2) == GKM_PLUGIN_OK);
    CHECK(row2.tabIndex == 1u);
    CHECK(std::string(row2.id) == "comic_pack");
    CHECK(api->getStatusRow(3, &row2) == GKM_PLUGIN_NOT_FOUND);
    CHECK(api->invokeAction("unknown_action") == GKM_PLUGIN_NOT_FOUND);

    CHECK(api->reload() == GKM_PLUGIN_OK);

    api->shutdown();
    CHECK(api->getState() == GKM_PLUGIN_STATE_UNINITIALIZED);

    FreeLibrary(dll);
    std::cout << "loc_unit_dll_api PASS\n";
    return 0;
}
