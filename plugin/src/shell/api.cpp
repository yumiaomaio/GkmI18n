/**
 * @file api.cpp
 * @brief Universal C ABI v1 entry point wiring the localization plugin shell to GkmCore host callbacks,
 *        event bus subscriptions, declarative status/action rows, and mirror hooks.
 *
 * Key Mechanisms:
 * - Startup Ordering: Loads config, applies staged data updates, binds IL2CPP, subscribes to host
 *   ADV lifecycle events, then invokes mirror init.
 * - Declarative Status & Actions: Exposes translation dictionary and texture pack rows via
 *   getStatusRow()/invokeAction() instead of localization-specific ABI structs.
 * - Single Export: Exports only GkmPluginGetApi so all internal symbols remain hidden.
 */

#include <gkm_plugin/abi.h>

#include "shell/host/config.hpp"
#include "shell/data/updater.hpp"
#include "shell/host/hook_bridge.hpp"
#include "shell/il2cpp/api.hpp"
#include "shell/host/mirror_entry.hpp"
#include "shell/host/runtime.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <string>

namespace GkmLocalization {
namespace {

std::atomic<bool> isInitialized{false};
std::atomic<bool> hooksInstalledOnInit{false};
std::atomic<bool> isReloading{false};

std::filesystem::path ConfigFilePath() {
    return Runtime::GetRootDir() / L"config.json";
}

void CopyCString(char* dst, size_t dstSize, std::string_view src) noexcept {
    if (dstSize == 0) {
        return;
    }
    const size_t copyLen = src.size() < dstSize - 1 ? src.size() : dstSize - 1;
    std::memcpy(dst, src.data(), copyLen);
    dst[copyLen] = '\0';
}

void FormatPhaseText(
    Data::Updater::DownloadPhase phase,
    float progress,
    std::string& outZh,
    std::string& outEn
) {
    const int pct = (progress >= 0.0f)
        ? std::clamp(static_cast<int>(std::lround(progress * 100.0f)), 0, 100)
        : -1;
    switch (phase) {
    case Data::Updater::DownloadPhase::Checking:
        outZh = "正在检查更新…";
        outEn = "Checking for updates…";
        return;
    case Data::Updater::DownloadPhase::Downloading:
        if (pct >= 0) {
            outZh = std::format("正在下载 {}%", pct);
            outEn = std::format("Downloading {}%", pct);
        } else {
            outZh = "正在下载…";
            outEn = "Downloading…";
        }
        return;
    case Data::Updater::DownloadPhase::Extracting:
        outZh = "正在解压…";
        outEn = "Extracting…";
        return;
    case Data::Updater::DownloadPhase::Verifying:
        outZh = "正在校验…";
        outEn = "Verifying…";
        return;
    default:
        outZh.clear();
        outEn.clear();
        return;
    }
}

void OnAdvPlay(void* advEngine) {
    if (!isInitialized.load(std::memory_order_acquire) || !Config::IsEnabled()) {
        return;
    }
    const MirrorEntry::MirrorCallbacks& mirror = MirrorEntry::GetCallbacks();
    if (mirror.onAdvPlay) {
        mirror.onAdvPlay(advEngine);
    }
}

void OnAdvStop(void* advEngine) {
    // Always forward ADV stop regardless of Config::IsEnabled() so Playback::dialogues
    // and ADV spacing state never stay stuck if the user toggles enabled off mid-ADV.
    if (!isInitialized.load(std::memory_order_acquire)) {
        return;
    }
    const MirrorEntry::MirrorCallbacks& mirror = MirrorEntry::GetCallbacks();
    if (mirror.onAdvStop) {
        mirror.onAdvStop(advEngine);
    }
}

void OnHostEvent(const char* eventName, void* payload, void*) {
    if (!eventName) {
        return;
    }
    if (std::strcmp(eventName, GKM_PLUGIN_EVENT_ADV_PLAY) == 0) {
        OnAdvPlay(payload);
    } else if (std::strcmp(eventName, GKM_PLUGIN_EVENT_ADV_STOP) == 0) {
        OnAdvStop(payload);
    }
}

int32_t Init(const GkmPluginHost* host, const char* rootDir) {
    if (!host || !rootDir || rootDir[0] == '\0') {
        return GKM_PLUGIN_INVALID_ARGUMENT;
    }
    if (host->abiVersion != GKM_PLUGIN_ABI_VERSION) {
        return GKM_PLUGIN_UNSUPPORTED;
    }
    if (host->structSize < sizeof(GkmPluginHost)) {
        return GKM_PLUGIN_INVALID_ARGUMENT;
    }
    if (isInitialized.load(std::memory_order_acquire)) {
        return GKM_PLUGIN_OK;
    }

    Runtime::Initialize(*host, rootDir);

    const std::filesystem::path configPath = ConfigFilePath();
    const bool configLoaded = Config::LoadFromFile(configPath);
    {
        std::error_code comicEc;
        const auto root = Runtime::GetRootDir();
        const bool comicsPresent =
            std::filesystem::is_directory(root / L"texture2d" / L"image" / L"comic" / L"1ko", comicEc) ||
            std::filesystem::is_directory(root / L"texture2d" / L"image" / L"comic" / L"4ko", comicEc);
        if (comicsPresent && Config::ReplaceTexture()) {
            Config::MigrateComicTextureDefault(true);
        }
    }
    if (!configLoaded) {
        (void)Config::SaveToFile(configPath);
    }

    const Data::Updater::ApplyResult applyResult = Data::Updater::ApplyPendingUpdate(Runtime::GetRootDir());
    if (applyResult.applied) {
        Runtime::Log(GKM_PLUGIN_LOG_INFO, "{}", applyResult.message);
        Runtime::Toast(
            "loc-update",
            "已应用新版本汉化数据 v" + applyResult.appliedVersion + "。",
            GKM_PLUGIN_TONE_SUCCESS,
            3500
        );
    } else if (applyResult.error) {
        Runtime::Log(GKM_PLUGIN_LOG_WARN, "{}", applyResult.message);
    }

    Data::Updater::Initialize(
        Runtime::GetRootDir(),
        Config::GetFallbackDataUrl(),
        Config::GetTextureApiUrl()
    );
    Data::Updater::SetTextureUpdatedCallback([] {
        const MirrorEntry::MirrorCallbacks& mirror = MirrorEntry::GetCallbacks();
        if (mirror.onTextureDataUpdated) {
            mirror.onTextureDataUpdated();
        }
    });

    if (!Config::IsEnabled()) {
        hooksInstalledOnInit.store(false, std::memory_order_release);
        Runtime::SetState(GKM_PLUGIN_STATE_DISABLED);
        isInitialized.store(true, std::memory_order_release);
        Runtime::LogRaw(GKM_PLUGIN_LOG_INFO, "Localization disabled by config.");
        return GKM_PLUGIN_OK;
    }

    if (host->subscribeEvent) {
        (void)host->subscribeEvent(host->context, GKM_PLUGIN_EVENT_ADV_PLAY, &OnHostEvent, nullptr);
        (void)host->subscribeEvent(host->context, GKM_PLUGIN_EVENT_ADV_STOP, &OnHostEvent, nullptr);
    }

    auto failInit = []() -> int32_t {
        hooksInstalledOnInit.store(false, std::memory_order_release);
        Runtime::Shutdown();
        Data::Updater::Shutdown();
        HookBridge::ResetDiagnostics();
        Il2Cpp::ResetImageCache();
        Runtime::SetState(GKM_PLUGIN_STATE_ERROR);
        return GKM_PLUGIN_FAILED;
    };

    if (HMODULE gameAssembly = GetModuleHandleW(L"GameAssembly.dll")) {
        if (!Il2Cpp::BindFromModule(gameAssembly)) {
            Runtime::LogRaw(GKM_PLUGIN_LOG_ERROR, "Failed to bind required IL2CPP exports from GameAssembly.dll.");
            return failInit();
        }
    } else {
        Runtime::LogRaw(GKM_PLUGIN_LOG_WARN, "GameAssembly.dll is not loaded; IL2CPP binding skipped.");
    }

    const MirrorEntry::MirrorCallbacks& mirror = MirrorEntry::GetCallbacks();
    if (mirror.init && !mirror.init()) {
        Runtime::LogRaw(GKM_PLUGIN_LOG_ERROR, "Mirror localization initialization failed.");
        return failInit();
    }

    hooksInstalledOnInit.store(true, std::memory_order_release);
    Runtime::SetState(GKM_PLUGIN_STATE_READY);
    isInitialized.store(true, std::memory_order_release);

    if (Config::AutoCheckUpdates() && host->confirm) {
        Data::Updater::CheckForUpdatesOnStartupAsync();
    }
    return GKM_PLUGIN_OK;
}

void Shutdown() {
    if (!isInitialized.exchange(false, std::memory_order_acq_rel)) {
        return;
    }
    hooksInstalledOnInit.store(false, std::memory_order_release);
    // Stop and join all background workers (including in-flight updater HTTP tasks)
    // before tearing down updater state and mirror hooks.
    Runtime::Shutdown();
    Data::Updater::Shutdown();
    const MirrorEntry::MirrorCallbacks& mirror = MirrorEntry::GetCallbacks();
    if (mirror.shutdown) {
        mirror.shutdown();
    }
    HookBridge::ResetDiagnostics();
    Il2Cpp::ResetImageCache();
}

int32_t Reload() {
    if (!isInitialized.load(std::memory_order_acquire)) {
        return GKM_PLUGIN_NOT_INITIALIZED;
    }
    bool expected = false;
    if (!isReloading.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        return GKM_PLUGIN_DUPLICATE;
    }
    struct ReloadGuard {
        ~ReloadGuard() { isReloading.store(false, std::memory_order_release); }
    } guard;

    (void)Config::LoadFromFile(ConfigFilePath());
    Data::Updater::UpdateFallbackUrl(Config::GetFallbackDataUrl());
    Data::Updater::UpdateTextureApiUrl(Config::GetTextureApiUrl());
    Data::Updater::RefreshVersions();

    if (!Config::IsEnabled()) {
        Runtime::SetState(GKM_PLUGIN_STATE_DISABLED);
        return GKM_PLUGIN_OK;
    }

    if (!hooksInstalledOnInit.load(std::memory_order_acquire)) {
        Runtime::SetState(GKM_PLUGIN_STATE_DISABLED);
        Runtime::LogRaw(GKM_PLUGIN_LOG_INFO, "Reload skipped: plugin started disabled and requires a game restart to install hooks.");
        Runtime::Toast("loc-reload", "插件启动时处于禁用状态，需重启游戏后生效。", GKM_PLUGIN_TONE_WARNING, 2600);
        return GKM_PLUGIN_OK;
    }

    const MirrorEntry::MirrorCallbacks& mirror = MirrorEntry::GetCallbacks();
    if (mirror.reload && !mirror.reload()) {
        Runtime::SetState(GKM_PLUGIN_STATE_ERROR);
        return GKM_PLUGIN_FAILED;
    }
    Runtime::SetState(GKM_PLUGIN_STATE_READY);
    return GKM_PLUGIN_OK;
}

int32_t GetState() {
    return static_cast<int32_t>(Runtime::GetState());
}

uint32_t GetTabCount() {
    return Config::GetTabCount();
}

int32_t GetTabDef(uint32_t index, GkmPluginTabDef* outDef) {
    return Config::GetTabDef(index, outDef);
}

uint32_t GetSettingCount() {
    return Config::GetSettingCount();
}

int32_t GetSettingDef(uint32_t index, GkmPluginSettingDef* outDef) {
    return Config::GetSettingDef(index, outDef);
}

int32_t GetSettingValue(const char* id, GkmPluginValue* outValue) {
    return Config::GetSettingValue(id, outValue);
}

int32_t SetSettingValue(const char* id, const GkmPluginValue* value) {
    return Config::SetSettingValue(id, value);
}

int32_t GetStringSettingValue(const char* id, char* buffer, uint32_t capacity) {
    return Config::GetStringValue(id, buffer, capacity);
}

int32_t SetStringSettingValue(const char* id, const char* utf8Value) {
    return Config::SetStringValue(id, utf8Value);
}

int32_t SaveSettings() {
    if (!isInitialized.load(std::memory_order_acquire)) {
        return GKM_PLUGIN_NOT_INITIALIZED;
    }
    if (!Config::SaveToFile(ConfigFilePath())) {
        return GKM_PLUGIN_FAILED;
    }
    Data::Updater::UpdateFallbackUrl(Config::GetFallbackDataUrl());
    Data::Updater::UpdateTextureApiUrl(Config::GetTextureApiUrl());
    return GKM_PLUGIN_OK;
}

uint32_t GetStatusRowCount() {
    return 3u;
}

int32_t GetStatusRow(uint32_t index, GkmPluginStatusRow* outRow) {
    if (!outRow || index >= 3u) {
        return index >= 3u ? GKM_PLUGIN_NOT_FOUND : GKM_PLUGIN_INVALID_ARGUMENT;
    }
    if (outRow->structSize != 0 && outRow->structSize < sizeof(GkmPluginStatusRow)) {
        return GKM_PLUGIN_INVALID_ARGUMENT;
    }

    std::memset(outRow, 0, sizeof(GkmPluginStatusRow));
    outRow->structSize = sizeof(GkmPluginStatusRow);
    outRow->tabIndex = 1u;

    const Data::Updater::UpdateStatusSnapshot upd = Data::Updater::GetStatusSnapshot();
    MirrorEntry::MirrorStats stats{};
    const MirrorEntry::MirrorCallbacks& mirror = MirrorEntry::GetCallbacks();
    if (mirror.getStats) {
        stats = mirror.getStats();
    }

    const bool anyBusy = upd.updateDownloading || upd.activeDownloadKind != Data::Updater::DownloadKind::None;

    if (index == 0u) {
        CopyCString(outRow->id, sizeof(outRow->id), "data_pack");
        CopyCString(outRow->labelZh, sizeof(outRow->labelZh), "翻译词库");
        CopyCString(outRow->labelEn, sizeof(outRow->labelEn), "Translation");

        std::string verZh = upd.dataVersion.empty() ? "未安装" : upd.dataVersion;
        std::string verEn = upd.dataVersion.empty() ? "Not Installed" : upd.dataVersion;
        if (upd.updatePending && !upd.stagedVersion.empty()) {
            verZh += "→" + upd.stagedVersion;
            verEn += "→" + upd.stagedVersion;
        }
        CopyCString(outRow->valueZh, sizeof(outRow->valueZh), verZh);
        CopyCString(outRow->valueEn, sizeof(outRow->valueEn), verEn);

        const std::string metaZh = std::format(
            "{}词 · {}音 · {}规则",
            stats.i18nCount, stats.voiceLineCount, stats.descriptionRuleCount
        );
        const std::string metaEn = std::format(
            "{} entries · {} voice",
            stats.i18nCount, stats.voiceLineCount
        );
        CopyCString(outRow->badgeZh, sizeof(outRow->badgeZh), metaZh);
        CopyCString(outRow->badgeEn, sizeof(outRow->badgeEn), metaEn);

        CopyCString(outRow->actionLabelZh, sizeof(outRow->actionLabelZh), "更新");
        CopyCString(outRow->actionLabelEn, sizeof(outRow->actionLabelEn), "Update");
        outRow->actionBusy = anyBusy ? 1 : 0;

        if (upd.activeDownloadKind == Data::Updater::DownloadKind::Data) {
            outRow->showProgress = 1;
            outRow->progress = upd.downloadProgress;
            std::string pZh;
            std::string pEn;
            FormatPhaseText(upd.activeDownloadPhase, upd.downloadProgress, pZh, pEn);
            CopyCString(outRow->progressTextZh, sizeof(outRow->progressTextZh), pZh);
            CopyCString(outRow->progressTextEn, sizeof(outRow->progressTextEn), pEn);
        } else {
            outRow->progress = -1.0f;
        }
        return GKM_PLUGIN_OK;
    }

    if (index == 2u) {
        CopyCString(outRow->id, sizeof(outRow->id), "comic_pack");
        CopyCString(outRow->labelZh, sizeof(outRow->labelZh), "漫画贴图");
        CopyCString(outRow->labelEn, sizeof(outRow->labelEn), "Comics");

        std::string verZh = upd.comicVersion.empty() ? "未安装" : upd.comicVersion;
        std::string verEn = upd.comicVersion.empty() ? "Not Installed" : upd.comicVersion;
        if (upd.comicUpdatePending && !upd.stagedComicVersion.empty()) {
            verZh += "→" + upd.stagedComicVersion;
            verEn += "→" + upd.stagedComicVersion;
        }
        CopyCString(outRow->valueZh, sizeof(outRow->valueZh), verZh);
        CopyCString(outRow->valueEn, sizeof(outRow->valueEn), verEn);

        const std::string stateZh = Config::EnableComicTextures() ? "已启用漫画替换" : "漫画替换已关闭";
        const std::string stateEn = Config::EnableComicTextures() ? "Comic replacement on" : "Comic replacement off";
        CopyCString(outRow->badgeZh, sizeof(outRow->badgeZh), stateZh);
        CopyCString(outRow->badgeEn, sizeof(outRow->badgeEn), stateEn);

        CopyCString(outRow->actionLabelZh, sizeof(outRow->actionLabelZh), "更新");
        CopyCString(outRow->actionLabelEn, sizeof(outRow->actionLabelEn), "Update");
        outRow->actionBusy = anyBusy ? 1 : 0;

        if (upd.activeDownloadKind == Data::Updater::DownloadKind::Comic) {
            outRow->showProgress = 1;
            outRow->progress = upd.downloadProgress;
            std::string pZh;
            std::string pEn;
            FormatPhaseText(upd.activeDownloadPhase, upd.downloadProgress, pZh, pEn);
            CopyCString(outRow->progressTextZh, sizeof(outRow->progressTextZh), pZh);
            CopyCString(outRow->progressTextEn, sizeof(outRow->progressTextEn), pEn);
        } else {
            outRow->progress = -1.0f;
        }
        return GKM_PLUGIN_OK;
    }

    // index == 1u: texture pack row
    CopyCString(outRow->id, sizeof(outRow->id), "texture_pack");
    CopyCString(outRow->labelZh, sizeof(outRow->labelZh), "贴图替换");
    CopyCString(outRow->labelEn, sizeof(outRow->labelEn), "Textures");

    std::string verZh = upd.textureVersion.empty() ? "未安装" : upd.textureVersion;
    std::string verEn = upd.textureVersion.empty() ? "Not Installed" : upd.textureVersion;
    if (upd.textureUpdatePending && !upd.stagedTextureVersion.empty()) {
        verZh += "→" + upd.stagedTextureVersion;
        verEn += "→" + upd.stagedTextureVersion;
    }
    CopyCString(outRow->valueZh, sizeof(outRow->valueZh), verZh);
    CopyCString(outRow->valueEn, sizeof(outRow->valueEn), verEn);

    CopyCString(outRow->badgeZh, sizeof(outRow->badgeZh), std::format("已替换贴图 {}", stats.replacedTextureCount));
    CopyCString(outRow->badgeEn, sizeof(outRow->badgeEn), std::format("Replaced {}", stats.replacedTextureCount));

    CopyCString(outRow->actionLabelZh, sizeof(outRow->actionLabelZh), "更新");
    CopyCString(outRow->actionLabelEn, sizeof(outRow->actionLabelEn), "Update");
    outRow->actionBusy = anyBusy ? 1 : 0;

    if (upd.activeDownloadKind == Data::Updater::DownloadKind::Texture) {
        outRow->showProgress = 1;
        outRow->progress = upd.downloadProgress;
        std::string pZh;
        std::string pEn;
        FormatPhaseText(upd.activeDownloadPhase, upd.downloadProgress, pZh, pEn);
        CopyCString(outRow->progressTextZh, sizeof(outRow->progressTextZh), pZh);
        CopyCString(outRow->progressTextEn, sizeof(outRow->progressTextEn), pEn);
    } else {
        outRow->progress = -1.0f;
    }
    return GKM_PLUGIN_OK;
}

int32_t InvokeAction(const char* actionId) {
    if (!actionId || !*actionId) {
        return GKM_PLUGIN_INVALID_ARGUMENT;
    }
    if (!isInitialized.load(std::memory_order_acquire)) {
        return GKM_PLUGIN_NOT_INITIALIZED;
    }
    if (std::strcmp(actionId, "data_pack") == 0) {
        if (Data::Updater::CheckForUpdateAsync(true)) {
            Runtime::Toast("loc-update", "已发起翻译包更新检查", GKM_PLUGIN_TONE_NEUTRAL, 1800);
        }
        return GKM_PLUGIN_OK;
    }
    if (std::strcmp(actionId, "texture_pack") == 0) {
        if (Data::Updater::CheckForTextureUpdateAsync(true)) {
            Runtime::Toast("loc-texture-update", "已发起贴图包更新检查", GKM_PLUGIN_TONE_NEUTRAL, 1800);
        }
        return GKM_PLUGIN_OK;
    }
    if (std::strcmp(actionId, "comic_pack") == 0) {
        if (Data::Updater::CheckForComicUpdateAsync(true)) {
            Runtime::Toast("loc-comic-update", "已发起漫画包更新检查", GKM_PLUGIN_TONE_NEUTRAL, 1800);
        }
        return GKM_PLUGIN_OK;
    }
    return GKM_PLUGIN_NOT_FOUND;
}

constexpr GkmPluginApi kApi{
    .structSize = sizeof(GkmPluginApi),
    .abiVersion = GKM_PLUGIN_ABI_VERSION,
    .init = &Init,
    .shutdown = &Shutdown,
    .reload = &Reload,
    .getState = &GetState,
    .getTabCount = &GetTabCount,
    .getTabDef = &GetTabDef,
    .getSettingCount = &GetSettingCount,
    .getSettingDef = &GetSettingDef,
    .getSettingValue = &GetSettingValue,
    .setSettingValue = &SetSettingValue,
    .getStringSettingValue = &GetStringSettingValue,
    .setStringSettingValue = &SetStringSettingValue,
    .saveSettings = &SaveSettings,
    .getStatusRowCount = &GetStatusRowCount,
    .getStatusRow = &GetStatusRow,
    .invokeAction = &InvokeAction,
};

} // namespace
} // namespace GkmLocalization

extern "C" GKM_PLUGIN_EXPORT const GkmPluginApi* GkmPluginGetApi(uint32_t hostAbiVersion) {
    if (hostAbiVersion != GKM_PLUGIN_ABI_VERSION) {
        return nullptr;
    }
    return &GkmLocalization::kApi;
}
