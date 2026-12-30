/**
 * @file updater.cpp
 * @brief Translation data and texture pack updaters with staging, rollback, and sequential confirm flow.
 *
 * Key Mechanisms:
 * - Translation Staging Pipeline: Downloads ZIP -> extracts -> validates -> prompts restart.
 * - Texture Live Install: Downloads ZIP -> extracts -> verifies texture_version.txt -> atomically
 *   swaps texture2d/ with backup/rollback -> invokes live cache-clear callback.
 * - Sequential Startup Checks: Checks translation data first and only starts texture check after
 *   data is up-to-date or its confirm/download completes so two dialogs never collide.
 * - Safe Confirm Slot: Tracks pending confirm requests under a mutex so onConfirm/onDismiss never leak
 *   or double-free across overlapping checks or shutdown.
 */

#include "shell/data/updater.hpp"

#include "mirror/engine/vfs.hpp"
#include "shell/data/http.hpp"
#include "shell/data/version.hpp"
#include "shell/data/zip_archive.hpp"
#include "shell/host/runtime.hpp"
#include "shell/host/text_util.hpp"

#include <nlohmann/json.hpp>

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <format>
#include <fstream>
#include <memory>
#include <mutex>
#include <sstream>
#include <vector>

namespace GkmLocalization::Data::Updater {
namespace {

constexpr const char* kMainVersionUrl =
    "https://raw.githubusercontent.com/chinosk6/GakumasTranslationData/main/version.txt";
constexpr const char* kMainZipUrl =
    "https://github.com/chinosk6/GakumasTranslationData/releases/latest/download/GakumasTranslationData.zip";
constexpr const char* kUpstreamMirrorApiUrl =
    "https://uma.chinosk6.cn/api/gkms_trans_data";
constexpr const char* kPreferredDataZipName = "GakumasTranslationData.zip";
constexpr const char* kPreferredTextureZipName = "texture2d.zip";
constexpr const char* kPreferredComicZipName = "texture2d-comic.zip";
constexpr const char* kDefaultTextureApiUrl =
    "https://texture.gakumas.cn/api/gkms_texture_base";
constexpr const char* kDefaultComicApiUrl =
    "https://texture.gakumas.cn/api/gkms_comic_data";

constexpr int kMoveRetryCount = 5;
constexpr DWORD kMoveRetryDelayMs = 150;
constexpr size_t kMaxReleaseNotesBytes = 500;

struct PendingConfirmRequest {
    DownloadKind kind = DownloadKind::None;
    std::string version;
    std::vector<std::string> candidateZipUrls;
    bool usedMirrorApi = false;
    bool chainTextureCheck = false;
    std::atomic<bool> handled{false};
};

std::mutex stateMutex;
std::filesystem::path updaterRootDir;
std::string fallbackBaseUrlStr;
std::string textureApiUrlStr{kDefaultTextureApiUrl};
std::function<void()> textureUpdatedCallback;
std::string cachedDataVersion;
std::string cachedStagedVersion;
std::string cachedTextureVersion;
std::string cachedStagedTextureVersion;
std::string cachedComicVersion;
std::string cachedStagedComicVersion;

std::atomic<bool> isChecking{false};
std::atomic<bool> isDownloading{false};
std::atomic<bool> isUpdatePending{false};
std::atomic<bool> isTextureUpdatePending{false};
std::atomic<bool> isComicUpdatePending{false};
std::atomic<int32_t> activeKind{static_cast<int32_t>(DownloadKind::None)};
std::atomic<int32_t> activePhase{static_cast<int32_t>(DownloadPhase::Idle)};
std::atomic<float> currentProgress{-1.0f};

std::mutex confirmMutex;
std::shared_ptr<PendingConfirmRequest> activeConfirm;

void SetProgressState(DownloadKind kind, DownloadPhase phase, float progress) noexcept {
    activeKind.store(static_cast<int32_t>(kind), std::memory_order_release);
    activePhase.store(static_cast<int32_t>(phase), std::memory_order_release);
    currentProgress.store(progress, std::memory_order_release);
}

void ClearProgressState() noexcept {
    activeKind.store(static_cast<int32_t>(DownloadKind::None), std::memory_order_release);
    activePhase.store(static_cast<int32_t>(DownloadPhase::Idle), std::memory_order_release);
    currentProgress.store(-1.0f, std::memory_order_release);
}

Http::ProgressCallback MakeDownloadProgressCallback(DownloadKind kind) {
    return [kind](uint64_t downloaded, uint64_t total) {
        float progress = -1.0f;
        if (total > 0) {
            const double ratio = static_cast<double>(downloaded) / static_cast<double>(total);
            progress = static_cast<float>(std::clamp(ratio, 0.0, 1.0));
        }
        SetProgressState(kind, DownloadPhase::Downloading, progress);
    };
}

std::string ReadSmallTextFile(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) {
        return {};
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    std::string content = ss.str();
    if (content.starts_with("\xEF\xBB\xBF")) {
        content.erase(0, 3);
    }
    return std::string(TextUtil::TrimAscii(content));
}

bool WriteTextFile(const std::filesystem::path& path, std::string_view content) {
    std::error_code ec;
    if (const auto parent = path.parent_path(); !parent.empty()) {
        std::filesystem::create_directories(parent, ec);
    }
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        return false;
    }
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
    out.flush();
    return static_cast<bool>(out);
}

std::string JoinUrl(std::string_view base, std::string_view suffix) {
    std::string result(TextUtil::TrimAscii(base));
    if (result.empty()) {
        return {};
    }
    if (result.back() != '/') {
        result.push_back('/');
    }
    result.append(suffix);
    return result;
}

bool StartsWithAsciiIgnoreCase(std::string_view text, std::string_view prefix) noexcept {
    if (text.size() < prefix.size()) {
        return false;
    }
    for (size_t i = 0; i < prefix.size(); ++i) {
        const auto a = static_cast<unsigned char>(text[i]);
        const auto b = static_cast<unsigned char>(prefix[i]);
        const unsigned char la = (a >= 'A' && a <= 'Z') ? static_cast<unsigned char>(a - 'A' + 'a') : a;
        const unsigned char lb = (b >= 'A' && b <= 'Z') ? static_cast<unsigned char>(b - 'A' + 'a') : b;
        if (la != lb) {
            return false;
        }
    }
    return true;
}

bool IsHttpUrl(std::string_view url) noexcept {
    const std::string_view trimmed = TextUtil::TrimAscii(url);
    return StartsWithAsciiIgnoreCase(trimmed, "http://") ||
           StartsWithAsciiIgnoreCase(trimmed, "https://");
}

std::string TruncateUtf8(std::string_view input, size_t maxBytes) {
    const std::string_view trimmed = TextUtil::TrimAscii(input);
    if (trimmed.size() <= maxBytes) {
        return std::string(trimmed);
    }
    size_t cut = maxBytes;
    while (cut > 0 && (static_cast<unsigned char>(trimmed[cut]) & 0xC0u) == 0x80u) {
        --cut;
    }
    std::string result(trimmed.substr(0, cut));
    result.append("...");
    return result;
}

bool MoveDirectoryWithRetry(const std::filesystem::path& from, const std::filesystem::path& to, std::string& error) {
    DWORD lastError = 0;
    for (int attempt = 0; attempt < kMoveRetryCount; ++attempt) {
        // MOVEFILE_REPLACE_EXISTING is invalid for directories and fails with ERROR_INVALID_PARAMETER.
        if (MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_WRITE_THROUGH)) {
            return true;
        }
        lastError = GetLastError();
        if (lastError != ERROR_SHARING_VIOLATION && lastError != ERROR_ACCESS_DENIED) {
            break;
        }
        Sleep(kMoveRetryDelayMs);
    }

    std::error_code ec;
    std::filesystem::rename(from, to, ec);
    if (!ec) {
        return true;
    }
    error = std::format(
        "Failed to move '{}' -> '{}' (Win32 {}, fs {})",
        TextUtil::WideToUtf8(from.wstring()),
        TextUtil::WideToUtf8(to.wstring()),
        lastError,
        ec.value()
    );
    return false;
}

bool RemoveDirectoryQuietly(const std::filesystem::path& path) {
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) {
        return true;
    }
    std::filesystem::remove_all(path, ec);
    return !ec;
}

bool HasRequiredPayload(const std::filesystem::path& dataRoot, std::string& error) {
    std::error_code ec;
    const auto localFiles = dataRoot / L"local-files";
    if (!std::filesystem::is_directory(localFiles, ec)) {
        error = "Missing local-files/ directory";
        return false;
    }
    const auto localizationJson = localFiles / L"localization.json";
    if (!std::filesystem::is_regular_file(localizationJson, ec)) {
        error = "Missing local-files/localization.json";
        return false;
    }
    const auto masterTrans = localFiles / L"masterTrans";
    if (!std::filesystem::is_directory(masterTrans, ec)) {
        error = "Missing local-files/masterTrans/ directory";
        return false;
    }
    return true;
}

std::string ReadVersionFromDataRoot(const std::filesystem::path& dataRoot) {
    std::string version = ReadSmallTextFile(dataRoot / L"version.txt");
    if (version.empty()) {
        version = ReadSmallTextFile(dataRoot / L"local-files" / L"version.txt");
    }
    return version;
}

std::filesystem::path FindExtractedRoot(const std::filesystem::path& extractedDir) {
    std::error_code ec;
    if (std::filesystem::is_directory(extractedDir / L"local-files", ec)) {
        return extractedDir;
    }

    std::filesystem::path singleSubdir;
    int subdirCount = 0;
    for (const auto& entry : std::filesystem::directory_iterator(extractedDir, ec)) {
        if (entry.is_directory(ec)) {
            singleSubdir = entry.path();
            ++subdirCount;
            if (subdirCount > 1) {
                break;
            }
        }
    }
    if (subdirCount == 1 && std::filesystem::is_directory(singleSubdir / L"local-files", ec)) {
        return singleSubdir;
    }
    return extractedDir;
}

bool HasActiveConfirmDialog() {
    std::scoped_lock lock(confirmMutex);
    return activeConfirm != nullptr;
}

void NotifyTextureUpdated() {
    std::function<void()> callback;
    {
        std::scoped_lock lock(stateMutex);
        callback = textureUpdatedCallback;
    }
    if (callback) {
        callback();
    }
}

void AddUniqueUrl(std::vector<std::string>& urls, std::string_view url) {
    const std::string_view trimmed = TextUtil::TrimAscii(url);
    if (trimmed.empty()) {
        return;
    }
    if (std::find(urls.begin(), urls.end(), trimmed) == urls.end()) {
        urls.emplace_back(trimmed);
    }
}

bool TryFetchMirrorDataRelease(
    std::stop_token stopToken,
    ReleaseInfo& outRelease,
    std::string& outVersion,
    std::string& outError
) {
    const Http::HttpTextResult mirror = Http::FetchText(kUpstreamMirrorApiUrl, {}, stopToken);
    if (!mirror.ok) {
        outError = mirror.error;
        return false;
    }

    ReleaseInfo parsed = ParseReleaseJson(mirror.body, kPreferredDataZipName);
    if (!parsed.valid) {
        outError = parsed.error;
        return false;
    }

    const auto version = DottedVersion::Parse(parsed.tagName);
    if (!version) {
        outError = std::format("Mirror API tag_name '{}' is not a valid dotted version", parsed.tagName);
        return false;
    }

    outRelease = std::move(parsed);
    outVersion = version->Normalize();
    return true;
}

struct ResolvedDataUpdate {
    bool ok = false;
    std::string version;
    std::string releaseNotes;
    std::vector<std::string> candidateZipUrls;
    bool usedMirrorApi = false;
    std::string error;
};

ResolvedDataUpdate ResolveRemoteDataUpdate(
    std::string_view primaryVersionUrl,
    std::string_view fallbackVersionUrl,
    std::string_view fallbackZipUrl,
    std::stop_token stopToken
) {
    ResolvedDataUpdate result;

    Http::HttpTextResult primary = Http::FetchText(primaryVersionUrl, {}, stopToken);
    if (primary.ok) {
        const auto parsed = DottedVersion::Parse(primary.body);
        if (parsed) {
            result.ok = true;
            result.version = parsed->Normalize();
            AddUniqueUrl(result.candidateZipUrls, kMainZipUrl);
            AddUniqueUrl(result.candidateZipUrls, fallbackZipUrl);
            return result;
        }
        primary.error = "Remote version.txt is not a valid dotted version";
    }

    std::string lastError = primary.error;

    if (!stopToken.stop_requested() && !fallbackVersionUrl.empty()) {
        Runtime::Log(
            GKM_PLUGIN_LOG_WARN,
            "Primary version check failed ({}); trying fallback URL.",
            lastError
        );
        Http::HttpTextResult fallback = Http::FetchText(fallbackVersionUrl, {}, stopToken);
        if (fallback.ok) {
            const auto parsed = DottedVersion::Parse(fallback.body);
            if (parsed) {
                result.ok = true;
                result.version = parsed->Normalize();
                AddUniqueUrl(result.candidateZipUrls, fallbackZipUrl);
                AddUniqueUrl(result.candidateZipUrls, kMainZipUrl);
                return result;
            }
            fallback.error = "Fallback version.txt is not a valid dotted version";
        }
        lastError = fallback.error;
    }

    if (!stopToken.stop_requested()) {
        Runtime::Log(
            GKM_PLUGIN_LOG_WARN,
            "Version check failed ({}); trying upstream mirror API.",
            lastError
        );
        ReleaseInfo mirrorRelease;
        std::string mirrorVersion;
        std::string mirrorError;
        if (TryFetchMirrorDataRelease(stopToken, mirrorRelease, mirrorVersion, mirrorError)) {
            result.ok = true;
            result.version = std::move(mirrorVersion);
            result.releaseNotes = std::move(mirrorRelease.body);
            result.usedMirrorApi = true;
            AddUniqueUrl(result.candidateZipUrls, mirrorRelease.downloadUrl);
            AddUniqueUrl(result.candidateZipUrls, fallbackZipUrl);
            AddUniqueUrl(result.candidateZipUrls, kMainZipUrl);
            return result;
        }
        lastError = mirrorError;
    }

    result.error = std::move(lastError);
    return result;
}

void HandleConfirmCallback(void* userData);
void HandleDismissCallback(void* userData);

void PostConfirmDialog(
    const std::shared_ptr<PendingConfirmRequest>& req,
    std::string_view title,
    std::string_view message,
    std::string_view warning,
    std::string_view okText,
    std::string_view cancelText
) {
    {
        std::scoped_lock lock(confirmMutex);
        activeConfirm = req;
    }
    auto* holder = new std::shared_ptr<PendingConfirmRequest>(req);
    Runtime::Confirm(
        title,
        message,
        warning,
        okText,
        cancelText,
        &HandleConfirmCallback,
        &HandleDismissCallback,
        holder
    );
}

void RunPackUpdateCheck(bool manual, bool comic, std::stop_token stopToken) {
    const DownloadKind kind = comic ? DownloadKind::Comic : DownloadKind::Texture;
    const char* tag = comic ? "loc-comic-update" : "loc-texture-update";
    SetProgressState(kind, DownloadPhase::Checking, -1.0f);

    std::string apiUrl;
    std::string localVersion;
    {
        std::scoped_lock lock(stateMutex);
        apiUrl = comic ? std::string{kDefaultComicApiUrl} : textureApiUrlStr;
        localVersion = comic ? cachedComicVersion : cachedTextureVersion;
    }

    if (apiUrl.empty()) {
        apiUrl = comic ? kDefaultComicApiUrl : kDefaultTextureApiUrl;
    }

    const Http::HttpTextResult response = Http::FetchText(apiUrl, {}, stopToken);
    if (!response.ok) {
        Runtime::Log(
            GKM_PLUGIN_LOG_WARN,
            "{} update check failed: {}",
            comic ? "Comic" : "Texture",
            response.error
        );
        if (manual && !stopToken.stop_requested()) {
            Runtime::Toast(
                tag,
                std::format("检查{}更新失败：{}", comic ? "漫画包" : "贴图包", response.error),
                GKM_PLUGIN_TONE_WARNING,
                4000
            );
        }
        return;
    }

    if (stopToken.stop_requested()) {
        return;
    }

    const TextureReleaseInfo release = comic
        ? ParseComicReleaseJson(response.body)
        : ParseTextureReleaseJson(response.body);
    if (!release.valid) {
        Runtime::Log(
            GKM_PLUGIN_LOG_WARN,
            "Invalid {} API response: {}",
            comic ? "comic" : "texture",
            release.error
        );
        if (manual && !stopToken.stop_requested()) {
            Runtime::Toast(
                tag,
                std::format("解析{}信息失败：{}", comic ? "漫画包" : "贴图包", release.error),
                GKM_PLUGIN_TONE_WARNING,
                4000
            );
        }
        return;
    }

    if (!localVersion.empty() && localVersion == release.tagName) {
        Runtime::Log(
            GKM_PLUGIN_LOG_INFO,
            "{} pack is up to date (version={}).",
            comic ? "Comic" : "Texture",
            localVersion
        );
        if (manual) {
            Runtime::Toast(
                tag,
                std::format("{}已是最新版本 ({})。", comic ? "漫画包" : "贴图包", localVersion),
                GKM_PLUGIN_TONE_SUCCESS,
                3000
            );
        }
        return;
    }

    auto req = std::make_shared<PendingConfirmRequest>();
    req->kind = kind;
    req->version = release.tagName;
    AddUniqueUrl(req->candidateZipUrls, release.downloadUrl);

    std::string message = localVersion.empty()
        ? std::format("检测到{} {}，是否立即下载安装？", comic ? "漫画包" : "贴图包", release.tagName)
        : std::format("{} -> {}", localVersion, release.tagName);
    if (!release.body.empty()) {
        message.append("\n\n");
        message.append(TruncateUtf8(release.body, kMaxReleaseNotesBytes));
    }

    PostConfirmDialog(
        req,
        comic ? "发现漫画包更新" : "发现贴图包更新",
        message,
        comic
            ? "下载并校验完成后将只替换漫画目录并刷新缓存，无需重启游戏。"
            : "下载并校验完成后将自动替换贴图并刷新缓存，无需重启游戏。",
        "立即更新",
        "暂不更新"
    );
}

void RunTextureUpdateCheck(bool manual, std::stop_token stopToken) {
    RunPackUpdateCheck(manual, false, stopToken);
}

void RunDataUpdateCheck(bool manual, bool chainTextureCheck, std::stop_token stopToken) {
    SetProgressState(DownloadKind::Data, DownloadPhase::Checking, -1.0f);

    std::string fallbackBase;
    std::string localVersion;
    std::string stagedVersion;
    {
        std::scoped_lock lock(stateMutex);
        fallbackBase = fallbackBaseUrlStr;
        localVersion = cachedDataVersion;
        stagedVersion = cachedStagedVersion;
    }

    const std::string fallbackVersionUrl = JoinUrl(fallbackBase, "version.txt");
    const std::string fallbackZipUrl = JoinUrl(fallbackBase, "main.zip");

    const ResolvedDataUpdate resolved = ResolveRemoteDataUpdate(
        kMainVersionUrl,
        fallbackVersionUrl,
        fallbackZipUrl,
        stopToken
    );
    if (!resolved.ok) {
        Runtime::Log(GKM_PLUGIN_LOG_WARN, "Update check failed: {}", resolved.error);
        if (manual && !stopToken.stop_requested()) {
            Runtime::Toast(
                "loc-update",
                std::format("检查汉化数据更新失败：{}", resolved.error),
                GKM_PLUGIN_TONE_WARNING,
                4000
            );
        }
        if (chainTextureCheck && !stopToken.stop_requested()) {
            RunTextureUpdateCheck(false, stopToken);
        }
        return;
    }

    if (stopToken.stop_requested()) {
        return;
    }

    const std::string& effectiveVersion = !stagedVersion.empty() && IsVersionNewer(stagedVersion, localVersion)
        ? stagedVersion
        : localVersion;

    if (!effectiveVersion.empty() && !IsVersionNewer(resolved.version, effectiveVersion)) {
        Runtime::Log(
            GKM_PLUGIN_LOG_INFO,
            "Localization data is up to date (local={}, staged={}, remote={}).",
            localVersion,
            stagedVersion,
            resolved.version
        );
        if (manual) {
            Runtime::Toast(
                "loc-update",
                std::format("汉化数据已是最新版本 (v{})。", effectiveVersion),
                GKM_PLUGIN_TONE_SUCCESS,
                3000
            );
        }
        if (chainTextureCheck && !stopToken.stop_requested()) {
            RunTextureUpdateCheck(false, stopToken);
        }
        return;
    }

    auto req = std::make_shared<PendingConfirmRequest>();
    req->kind = DownloadKind::Data;
    req->version = resolved.version;
    req->candidateZipUrls = resolved.candidateZipUrls;
    req->usedMirrorApi = resolved.usedMirrorApi;
    req->chainTextureCheck = chainTextureCheck;

    std::string message = localVersion.empty()
        ? std::format("检测到汉化数据 v{}，是否立即下载？", resolved.version)
        : std::format("检测到新版本汉化数据 v{}（当前 v{}），是否立即下载？", resolved.version, localVersion);
    if (!resolved.releaseNotes.empty()) {
        message.append("\n\n");
        message.append(TruncateUtf8(resolved.releaseNotes, kMaxReleaseNotesBytes));
    }

    PostConfirmDialog(
        req,
        "发现汉化数据更新",
        message,
        "下载并校验完成后，需要重启游戏以应用新数据。",
        "立即下载",
        "暂不更新"
    );
}

TextureInstallResult InstallTextureArchiveInternal(
    const std::filesystem::path& zipPath,
    const std::filesystem::path& rootDir,
    std::string_view expectedVersion,
    bool updateLiveStatus,
    std::stop_token stopToken
) {
    TextureInstallResult result;
    std::error_code ec;

    if (!std::filesystem::is_regular_file(zipPath, ec)) {
        result.error = "Texture ZIP archive does not exist";
        return result;
    }

    const auto stagingDir = rootDir / L"update-staging-texture";
    const auto extractedDir = stagingDir / L"extracted";
    const auto installDir = rootDir / L"texture2d.tmp";
    const auto textureRoot = rootDir / L"texture2d";
    const auto previousTextureRoot = rootDir / L"previous-texture2d";

    RemoveDirectoryQuietly(extractedDir);
    RemoveDirectoryQuietly(installDir);
    std::filesystem::create_directories(extractedDir, ec);
    if (ec) {
        result.error = std::format("Failed to create texture extract directory: {}", ec.message());
        return result;
    }

    if (updateLiveStatus) {
        SetProgressState(DownloadKind::Texture, DownloadPhase::Extracting, -1.0f);
    }

    const ZipArchive::ExtractResult extracted = ZipArchive::ExtractToDirectory(
        zipPath,
        extractedDir,
        {},
        stopToken
    );
    if (!extracted.ok) {
        RemoveDirectoryQuietly(stagingDir);
        result.error = extracted.error;
        return result;
    }

    if (updateLiveStatus) {
        SetProgressState(DownloadKind::Texture, DownloadPhase::Verifying, -1.0f);
    }

    const std::filesystem::path sourceDir = FindTextureSourceDir(extractedDir);
    if (sourceDir.empty()) {
        RemoveDirectoryQuietly(stagingDir);
        result.error = "Texture archive validation failed: texture_version.txt not found";
        return result;
    }

    const std::string packageVersion = ReadSmallTextFile(sourceDir / L"texture_version.txt");
    if (packageVersion.empty() || TextUtil::EqualsIgnoreCaseAscii(packageVersion, "Unknown")) {
        RemoveDirectoryQuietly(stagingDir);
        result.error = "Texture archive validation failed: texture_version.txt is empty or invalid";
        return result;
    }

    const std::string_view expectedTrimmed = TextUtil::TrimAscii(expectedVersion);
    if (!expectedTrimmed.empty() && packageVersion != expectedTrimmed) {
        RemoveDirectoryQuietly(stagingDir);
        result.error = std::format(
            "Texture archive validation failed: texture_version.txt ({}) differs from release tag ({})",
            packageVersion,
            expectedTrimmed
        );
        return result;
    }

    std::string moveError;
    if (!MoveDirectoryWithRetry(sourceDir, installDir, moveError)) {
        ec.clear();
        std::filesystem::copy(
            sourceDir,
            installDir,
            std::filesystem::copy_options::recursive | std::filesystem::copy_options::overwrite_existing,
            ec
        );
        if (ec) {
            RemoveDirectoryQuietly(installDir);
            RemoveDirectoryQuietly(stagingDir);
            result.error = std::format("Failed to stage texture directory: {}", ec.message());
            return result;
        }
    }

    const bool localExists = std::filesystem::is_directory(textureRoot, ec);
    if (localExists) {
        RemoveDirectoryQuietly(previousTextureRoot);
        if (!MoveDirectoryWithRetry(textureRoot, previousTextureRoot, moveError)) {
            RemoveDirectoryQuietly(installDir);
            RemoveDirectoryQuietly(stagingDir);
            result.error = std::format("Failed to back up existing texture2d/: {}", moveError);
            return result;
        }
        // A base pack never owns image/comic; keep existing comics on the same volume.
        const std::filesystem::path liveComic = previousTextureRoot / L"image" / L"comic";
        const std::filesystem::path targetComic = installDir / L"image" / L"comic";
        std::error_code comicEc;
        const bool hasLiveComic = std::filesystem::is_directory(liveComic, comicEc) && !comicEc;
        comicEc.clear();
        const bool hasTargetComic = std::filesystem::is_directory(targetComic, comicEc) && !comicEc;
        if (hasLiveComic && !hasTargetComic) {
            comicEc.clear();
            std::filesystem::create_directories(installDir / L"image", comicEc);
            std::string comicMoveError;
            if (comicEc || !MoveDirectoryWithRetry(liveComic, targetComic, comicMoveError)) {
                if (comicEc) {
                    comicMoveError = comicEc.message();
                }
                std::string rollbackError;
                if (!MoveDirectoryWithRetry(previousTextureRoot, textureRoot, rollbackError)) {
                    result.error = std::format(
                        "Failed to preserve image/comic ({}); AND rollback failed ({})",
                        comicMoveError,
                        rollbackError
                    );
                } else {
                    result.error = std::format("Failed to preserve image/comic: {}", comicMoveError);
                }
                RemoveDirectoryQuietly(installDir);
                RemoveDirectoryQuietly(stagingDir);
                return result;
            }
        }
    }

    if (!MoveDirectoryWithRetry(installDir, textureRoot, moveError)) {
        if (localExists) {
            std::string rollbackError;
            if (!MoveDirectoryWithRetry(previousTextureRoot, textureRoot, rollbackError)) {
                result.error = std::format(
                    "Texture commit failed ({}) AND rollback failed ({})",
                    moveError,
                    rollbackError
                );
            } else {
                result.error = std::format(
                    "Texture commit failed ({}); rolled back previous texture2d/.",
                    moveError
                );
            }
        } else {
            result.error = std::format("Texture commit failed: {}", moveError);
        }
        RemoveDirectoryQuietly(installDir);
        RemoveDirectoryQuietly(stagingDir);
        return result;
    }

    RemoveDirectoryQuietly(stagingDir);
    RemoveDirectoryQuietly(previousTextureRoot);

    bool matchesConfiguredRoot = false;
    {
        std::scoped_lock lock(stateMutex);
        if (updaterRootDir.empty() || rootDir == updaterRootDir) {
            cachedTextureVersion = packageVersion;
            cachedStagedTextureVersion.clear();
            matchesConfiguredRoot = true;
        }
    }
    if (matchesConfiguredRoot) {
        isTextureUpdatePending.store(false, std::memory_order_release);
    }

    NotifyTextureUpdated();

    result.installed = true;
    result.version = packageVersion;
    return result;
}

std::filesystem::path FindComicPayload(
    const std::filesystem::path& extractedDir,
    std::string& version,
    std::string& error
) {
    std::error_code ec;
    if (!std::filesystem::is_directory(extractedDir, ec)) {
        error = "Comic archive extraction directory missing";
        return {};
    }
    for (std::filesystem::recursive_directory_iterator it(
             extractedDir,
             std::filesystem::directory_options::skip_permission_denied,
             ec
         );
         !ec && it != std::filesystem::recursive_directory_iterator();
         it.increment(ec)) {
        std::error_code fileEc;
        if (!it->is_regular_file(fileEc) || fileEc) {
            continue;
        }
        const std::string filename = TextUtil::WideToUtf8(it->path().filename().wstring());
        if (!TextUtil::EqualsIgnoreCaseAscii(filename, "comic_version.txt")) {
            continue;
        }
        const std::filesystem::path parent = it->path().parent_path();
        const std::string parentName = TextUtil::WideToUtf8(parent.filename().wstring());
        const std::string grandParentName = TextUtil::WideToUtf8(parent.parent_path().filename().wstring());
        std::filesystem::path payload;
        std::error_code dirEc;
        if (parentName == "comic" && grandParentName == "image") {
            payload = parent;
        } else if (std::filesystem::is_directory(parent / L"image" / L"comic", dirEc) && !dirEc) {
            payload = parent / L"image" / L"comic";
        } else {
            payload = parent;
        }
        version = ReadSmallTextFile(it->path());
        if (version.empty()) {
            error = "comic_version.txt is empty";
            return {};
        }
        return payload;
    }
    error = "comic_version.txt not found";
    return {};
}

TextureInstallResult InstallComicArchiveInternal(
    const std::filesystem::path& zipPath,
    const std::filesystem::path& rootDir,
    std::string_view expectedVersion,
    bool updateLiveStatus,
    std::stop_token stopToken
) {
    TextureInstallResult result;
    std::error_code ec;
    if (!std::filesystem::is_regular_file(zipPath, ec)) {
        result.error = "Comic ZIP archive does not exist";
        return result;
    }

    const auto stagingDir = rootDir / L"update-staging-comic";
    const auto extractedDir = stagingDir / L"extracted";
    const auto installDir = rootDir / L"texture2d-comic.tmp";
    const auto comicRoot = rootDir / L"texture2d" / L"image" / L"comic";
    const auto previousComicRoot = rootDir / L"previous-texture2d-comic";

    RemoveDirectoryQuietly(extractedDir);
    RemoveDirectoryQuietly(installDir);
    std::filesystem::create_directories(extractedDir, ec);
    if (ec) {
        result.error = std::format("Failed to create comic extract directory: {}", ec.message());
        return result;
    }

    if (updateLiveStatus) {
        SetProgressState(DownloadKind::Comic, DownloadPhase::Extracting, -1.0f);
    }
    const ZipArchive::ExtractResult extracted = ZipArchive::ExtractToDirectory(
        zipPath,
        extractedDir,
        {},
        stopToken
    );
    if (!extracted.ok) {
        RemoveDirectoryQuietly(stagingDir);
        result.error = extracted.error;
        return result;
    }

    if (updateLiveStatus) {
        SetProgressState(DownloadKind::Comic, DownloadPhase::Verifying, -1.0f);
    }
    std::string packageVersion;
    std::string findError;
    const std::filesystem::path payload = FindComicPayload(extractedDir, packageVersion, findError);
    if (payload.empty()) {
        RemoveDirectoryQuietly(stagingDir);
        result.error = std::format("Comic archive validation failed: {}", findError);
        return result;
    }
    const auto stripV = [](std::string value) {
        if (value.starts_with('v') || value.starts_with('V')) {
            value.erase(0, 1);
        }
        return value;
    };
    const std::string_view expectedTrimmed = TextUtil::TrimAscii(expectedVersion);
    if (packageVersion.empty() || TextUtil::EqualsIgnoreCaseAscii(packageVersion, "Unknown")) {
        RemoveDirectoryQuietly(stagingDir);
        result.error = "Comic archive validation failed: comic_version.txt is empty or invalid";
        return result;
    }
    if (!expectedTrimmed.empty() && stripV(packageVersion) != stripV(std::string(expectedTrimmed))) {
        RemoveDirectoryQuietly(stagingDir);
        result.error = std::format(
            "Comic archive validation failed: comic_version.txt ({}) differs from release tag ({})",
            packageVersion,
            expectedTrimmed
        );
        return result;
    }

    std::error_code treeEc;
    const bool hasOne = std::filesystem::is_directory(payload / L"1ko", treeEc) && !treeEc;
    treeEc.clear();
    const bool hasFour = std::filesystem::is_directory(payload / L"4ko", treeEc) && !treeEc;
    if (!hasOne && !hasFour) {
        RemoveDirectoryQuietly(stagingDir);
        result.error = "Comic archive validation failed: missing 1ko/ and 4ko/ directories";
        return result;
    }
    treeEc.clear();
    bool hasPng = false;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(
             payload,
             std::filesystem::directory_options::skip_permission_denied,
             treeEc
         )) {
        if (treeEc) {
            break;
        }
        std::error_code fileEc;
        if (!entry.is_regular_file(fileEc) || fileEc) {
            continue;
        }
        if (TextUtil::EqualsIgnoreCaseAscii(
                TextUtil::WideToUtf8(entry.path().extension().wstring()),
                ".png"
            )) {
            hasPng = true;
            break;
        }
    }
    if (!hasPng) {
        RemoveDirectoryQuietly(stagingDir);
        result.error = "Comic archive validation failed: no PNG files found";
        return result;
    }

    std::string moveError;
    if (!MoveDirectoryWithRetry(payload, installDir, moveError)) {
        std::error_code copyEc;
        std::filesystem::copy(
            payload,
            installDir,
            std::filesystem::copy_options::recursive | std::filesystem::copy_options::overwrite_existing,
            copyEc
        );
        if (copyEc) {
            RemoveDirectoryQuietly(installDir);
            RemoveDirectoryQuietly(stagingDir);
            result.error = std::format("Failed to stage comic directory: {}", copyEc.message());
            return result;
        }
    }
    if (!WriteTextFile(installDir / L"comic_version.txt", packageVersion)) {
        RemoveDirectoryQuietly(installDir);
        RemoveDirectoryQuietly(stagingDir);
        result.error = "Failed to write comic_version.txt";
        return result;
    }

    const bool localExists = std::filesystem::is_directory(comicRoot, treeEc);
    if (localExists) {
        RemoveDirectoryQuietly(previousComicRoot);
        if (!MoveDirectoryWithRetry(comicRoot, previousComicRoot, moveError)) {
            RemoveDirectoryQuietly(installDir);
            RemoveDirectoryQuietly(stagingDir);
            result.error = std::format("Failed to back up existing image/comic/: {}", moveError);
            return result;
        }
    } else {
        treeEc.clear();
        std::filesystem::create_directories(comicRoot.parent_path(), treeEc);
        if (treeEc) {
            RemoveDirectoryQuietly(installDir);
            RemoveDirectoryQuietly(stagingDir);
            result.error = std::format("Failed to create image/ directory: {}", treeEc.message());
            return result;
        }
    }

    if (!MoveDirectoryWithRetry(installDir, comicRoot, moveError)) {
        if (localExists) {
            std::string rollbackError;
            if (!MoveDirectoryWithRetry(previousComicRoot, comicRoot, rollbackError)) {
                result.error = std::format(
                    "Comic commit failed ({}) AND rollback failed ({})",
                    moveError,
                    rollbackError
                );
            } else {
                result.error = std::format(
                    "Comic commit failed ({}); rolled back previous image/comic/.",
                    moveError
                );
            }
        } else {
            result.error = std::format("Comic commit failed: {}", moveError);
        }
        RemoveDirectoryQuietly(installDir);
        RemoveDirectoryQuietly(stagingDir);
        return result;
    }

    RemoveDirectoryQuietly(stagingDir);
    RemoveDirectoryQuietly(previousComicRoot);

    bool matchesConfiguredRoot = false;
    {
        std::scoped_lock lock(stateMutex);
        if (updaterRootDir.empty() || rootDir == updaterRootDir) {
            cachedComicVersion = packageVersion;
            cachedStagedComicVersion.clear();
            matchesConfiguredRoot = true;
        }
    }
    if (matchesConfiguredRoot) {
        isComicUpdatePending.store(false, std::memory_order_release);
    }

    NotifyTextureUpdated();

    result.installed = true;
    result.version = packageVersion;
    return result;
}

void RunChainedTextureCheck(std::stop_token stopToken) {
    bool expected = false;
    if (!isChecking.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        return;
    }
    struct CheckGuard {
        ~CheckGuard() {
            if (!isDownloading.load(std::memory_order_acquire)) {
                ClearProgressState();
            }
            isChecking.store(false, std::memory_order_release);
        }
    } checkGuard;

    RunTextureUpdateCheck(false, stopToken);
}

void StartDataDownloadAndStage(const std::shared_ptr<PendingConfirmRequest>& req) {
    bool expected = false;
    if (!isDownloading.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        Runtime::Toast("loc-update", "另一个更新任务正在进行中，请稍候。", GKM_PLUGIN_TONE_NEUTRAL, 3000);
        return;
    }

    SetProgressState(DownloadKind::Data, DownloadPhase::Downloading, 0.0f);

    const bool spawned = Runtime::SpawnWorker([req](std::stop_token stopToken) {
        bool releasedDownload = false;
        auto finishDownload = [&] {
            if (!releasedDownload) {
                releasedDownload = true;
                isDownloading.store(false, std::memory_order_release);
                ClearProgressState();
            }
        };
        struct DownloadGuard {
            decltype(finishDownload)& fn;
            ~DownloadGuard() { fn(); }
        } guard{finishDownload};

        auto maybeChainTexture = [&] {
            if (req->chainTextureCheck && !stopToken.stop_requested() && !Runtime::IsShuttingDown()) {
                // Release download ownership before prompting so an immediate confirm cannot collide.
                finishDownload();
                RunChainedTextureCheck(stopToken);
            }
        };

        std::filesystem::path rootDir;
        {
            std::scoped_lock lock(stateMutex);
            rootDir = updaterRootDir;
        }
        if (rootDir.empty()) {
            return;
        }

        const auto stagingDir = rootDir / L"update-staging";
        const auto zipPath = stagingDir / L"local-files.zip";

        RemoveDirectoryQuietly(stagingDir);
        std::error_code ec;
        std::filesystem::create_directories(stagingDir, ec);
        if (ec) {
            Runtime::Log(GKM_PLUGIN_LOG_ERROR, "Failed to create staging directory: {}", ec.message());
            Runtime::Toast("loc-update", "创建更新临时目录失败。", GKM_PLUGIN_TONE_WARNING, 4000);
            return;
        }

        Runtime::Toast(
            "loc-update",
            std::format("开始下载汉化数据 v{}...", req->version),
            GKM_PLUGIN_TONE_NEUTRAL,
            3000
        );

        const auto onProgress = MakeDownloadProgressCallback(DownloadKind::Data);
        Http::HttpFileResult dl;
        std::vector<std::string> triedUrls;
        for (size_t i = 0; i < req->candidateZipUrls.size(); ++i) {
            const std::string& url = req->candidateZipUrls[i];
            if (url.empty() || std::find(triedUrls.begin(), triedUrls.end(), url) != triedUrls.end()) {
                continue;
            }
            if (!triedUrls.empty()) {
                if (stopToken.stop_requested()) {
                    break;
                }
                Runtime::Log(
                    GKM_PLUGIN_LOG_WARN,
                    "ZIP download failed ({}); trying fallback URL.",
                    dl.error
                );
            }
            triedUrls.push_back(url);
            dl = Http::DownloadFile(url, zipPath, {}, stopToken, onProgress);
            if (dl.ok) {
                break;
            }
        }
        if (!dl.ok && !stopToken.stop_requested() && !req->usedMirrorApi) {
            Runtime::Log(
                GKM_PLUGIN_LOG_WARN,
                "ZIP download failed ({}); querying upstream mirror API.",
                dl.error
            );
            ReleaseInfo mirrorRelease;
            std::string mirrorVersion;
            std::string mirrorError;
            if (TryFetchMirrorDataRelease(stopToken, mirrorRelease, mirrorVersion, mirrorError)) {
                if (std::find(triedUrls.begin(), triedUrls.end(), mirrorRelease.downloadUrl) == triedUrls.end()) {
                    if (mirrorVersion != req->version) {
                        Runtime::Log(
                            GKM_PLUGIN_LOG_WARN,
                            "Upstream mirror API reported version v{} (expected v{}); proceeding with archive validation.",
                            mirrorVersion,
                            req->version
                        );
                    }
                    dl = Http::DownloadFile(mirrorRelease.downloadUrl, zipPath, {}, stopToken, onProgress);
                } else {
                    dl.error = std::format("Mirror API returned already-failed URL: {}", mirrorRelease.downloadUrl);
                }
            } else {
                dl.error = mirrorError;
            }
        }
        if (!dl.ok) {
            Runtime::Log(GKM_PLUGIN_LOG_ERROR, "Localization ZIP download failed: {}", dl.error);
            RemoveDirectoryQuietly(stagingDir);
            if (!stopToken.stop_requested()) {
                Runtime::Notify("汉化数据更新失败", std::format("下载失败：{}", dl.error));
            }
            maybeChainTexture();
            return;
        }

        SetProgressState(DownloadKind::Data, DownloadPhase::Verifying, -1.0f);
        const StageValidationResult validation = ValidateStagedArchive(zipPath);
        if (!validation.valid) {
            Runtime::Log(GKM_PLUGIN_LOG_ERROR, "Staged ZIP validation failed: {}", validation.error);
            RemoveDirectoryQuietly(stagingDir);
            if (!stopToken.stop_requested()) {
                Runtime::Notify("汉化数据更新失败", std::format("校验失败：{}", validation.error));
            }
            maybeChainTexture();
            return;
        }

        WriteTextFile(stagingDir / L"version.txt", validation.version);

        {
            std::scoped_lock lock(stateMutex);
            cachedStagedVersion = validation.version;
        }
        isUpdatePending.store(true, std::memory_order_release);

        Runtime::Log(
            GKM_PLUGIN_LOG_INFO,
            "Staged localization VFS archive v{} ({} bytes). Restart to apply.",
            validation.version,
            dl.bytesWritten
        );
        Runtime::Notify(
            "汉化数据已就绪",
            std::format("汉化数据 v{} 已下载并校验完成，重启游戏后生效。", validation.version)
        );

        maybeChainTexture();
    });

    if (!spawned) {
        isDownloading.store(false, std::memory_order_release);
        ClearProgressState();
    }
}

void StartTextureDownloadAndInstall(const std::shared_ptr<PendingConfirmRequest>& req) {
    bool expected = false;
    if (!isDownloading.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        Runtime::Toast("loc-texture-update", "另一个更新任务正在进行中，请稍候。", GKM_PLUGIN_TONE_NEUTRAL, 3000);
        return;
    }

    SetProgressState(DownloadKind::Texture, DownloadPhase::Downloading, 0.0f);

    const bool spawned = Runtime::SpawnWorker([req](std::stop_token stopToken) {
        struct DownloadGuard {
            ~DownloadGuard() {
                {
                    std::scoped_lock lock(stateMutex);
                    cachedStagedTextureVersion.clear();
                }
                isTextureUpdatePending.store(false, std::memory_order_release);
                isDownloading.store(false, std::memory_order_release);
                ClearProgressState();
            }
        } guard;

        std::filesystem::path rootDir;
        {
            std::scoped_lock lock(stateMutex);
            rootDir = updaterRootDir;
        }
        if (rootDir.empty()) {
            return;
        }

        const auto stagingDir = rootDir / L"update-staging-texture";
        const auto zipPath = stagingDir / L"texture2d.zip";

        RemoveDirectoryQuietly(stagingDir);
        std::error_code ec;
        std::filesystem::create_directories(stagingDir, ec);
        if (ec) {
            Runtime::Log(GKM_PLUGIN_LOG_ERROR, "Failed to create texture staging directory: {}", ec.message());
            Runtime::Toast("loc-texture-update", "创建贴图包临时目录失败。", GKM_PLUGIN_TONE_WARNING, 4000);
            return;
        }

        Runtime::Toast(
            "loc-texture-update",
            std::format("开始下载贴图包 {}...", req->version),
            GKM_PLUGIN_TONE_NEUTRAL,
            3000
        );

        const auto onProgress = MakeDownloadProgressCallback(DownloadKind::Texture);
        const std::string textureZipUrl = req->candidateZipUrls.empty() ? std::string{} : req->candidateZipUrls.front();
        const Http::HttpFileResult dl = Http::DownloadFile(textureZipUrl, zipPath, {}, stopToken, onProgress);
        if (!dl.ok) {
            Runtime::Log(GKM_PLUGIN_LOG_ERROR, "Texture ZIP download failed: {}", dl.error);
            RemoveDirectoryQuietly(stagingDir);
            if (!stopToken.stop_requested()) {
                Runtime::Notify("贴图包更新失败", std::format("下载失败：{}", dl.error));
            }
            return;
        }

        {
            std::scoped_lock lock(stateMutex);
            cachedStagedTextureVersion = req->version;
        }
        isTextureUpdatePending.store(true, std::memory_order_release);

        const TextureInstallResult installed = InstallTextureArchiveInternal(
            zipPath,
            rootDir,
            req->version,
            true,
            stopToken
        );
        std::filesystem::remove(zipPath, ec);
        if (!installed.installed) {
            Runtime::Log(GKM_PLUGIN_LOG_ERROR, "Texture installation failed: {}", installed.error);
            if (!stopToken.stop_requested()) {
                Runtime::Notify("贴图包更新失败", std::format("安装失败：{}", installed.error));
            }
            return;
        }

        Runtime::Log(
            GKM_PLUGIN_LOG_INFO,
            "Texture pack {} installed and cache cleared.",
            installed.version
        );
        Runtime::Toast(
            "loc-texture-update",
            std::format("贴图包 {} 已更新并刷新缓存。", installed.version),
            GKM_PLUGIN_TONE_SUCCESS,
            4000
        );
        Runtime::Notify(
            "贴图包更新完成",
            std::format("贴图包 {} 已安装并刷新缓存，新加载的贴图将立即生效。", installed.version)
        );
    });

    if (!spawned) {
        isDownloading.store(false, std::memory_order_release);
        ClearProgressState();
    }
}

void StartComicDownloadAndInstall(const std::shared_ptr<PendingConfirmRequest>& req) {
    bool expected = false;
    if (!isDownloading.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        Runtime::Toast("loc-comic-update", "另一个更新任务正在进行中，请稍候。", GKM_PLUGIN_TONE_NEUTRAL, 3000);
        return;
    }

    SetProgressState(DownloadKind::Comic, DownloadPhase::Downloading, 0.0f);

    const bool spawned = Runtime::SpawnWorker([req](std::stop_token stopToken) {
        struct DownloadGuard {
            ~DownloadGuard() {
                {
                    std::scoped_lock lock(stateMutex);
                    cachedStagedComicVersion.clear();
                }
                isComicUpdatePending.store(false, std::memory_order_release);
                isDownloading.store(false, std::memory_order_release);
                ClearProgressState();
            }
        } guard;

        std::filesystem::path rootDir;
        {
            std::scoped_lock lock(stateMutex);
            rootDir = updaterRootDir;
        }
        if (rootDir.empty()) {
            return;
        }

        const auto stagingDir = rootDir / L"update-staging-comic";
        const auto zipPath = stagingDir / L"texture2d-comic.zip";

        RemoveDirectoryQuietly(stagingDir);
        std::error_code ec;
        std::filesystem::create_directories(stagingDir, ec);
        if (ec) {
            Runtime::Log(GKM_PLUGIN_LOG_ERROR, "Failed to create comic staging directory: {}", ec.message());
            Runtime::Toast("loc-comic-update", "创建漫画包临时目录失败。", GKM_PLUGIN_TONE_WARNING, 4000);
            return;
        }

        Runtime::Toast(
            "loc-comic-update",
            std::format("开始下载漫画包 {}...", req->version),
            GKM_PLUGIN_TONE_NEUTRAL,
            3000
        );

        const auto onProgress = MakeDownloadProgressCallback(DownloadKind::Comic);
        const std::string comicZipUrl = req->candidateZipUrls.empty() ? std::string{} : req->candidateZipUrls.front();
        const Http::HttpFileResult dl = Http::DownloadFile(comicZipUrl, zipPath, {}, stopToken, onProgress);
        if (!dl.ok) {
            Runtime::Log(GKM_PLUGIN_LOG_ERROR, "Comic ZIP download failed: {}", dl.error);
            RemoveDirectoryQuietly(stagingDir);
            if (!stopToken.stop_requested()) {
                Runtime::Notify("漫画包更新失败", std::format("下载失败：{}", dl.error));
            }
            return;
        }

        {
            std::scoped_lock lock(stateMutex);
            cachedStagedComicVersion = req->version;
        }
        isComicUpdatePending.store(true, std::memory_order_release);

        const TextureInstallResult installed = InstallComicArchiveInternal(
            zipPath,
            rootDir,
            req->version,
            true,
            stopToken
        );
        std::filesystem::remove(zipPath, ec);
        if (!installed.installed) {
            Runtime::Log(GKM_PLUGIN_LOG_ERROR, "Comic installation failed: {}", installed.error);
            if (!stopToken.stop_requested()) {
                Runtime::Notify("漫画包更新失败", std::format("安装失败：{}", installed.error));
            }
            return;
        }

        Runtime::Log(
            GKM_PLUGIN_LOG_INFO,
            "Comic pack {} installed and cache cleared.",
            installed.version
        );
        Runtime::Toast(
            "loc-comic-update",
            std::format("漫画包 {} 已更新并刷新缓存。", installed.version),
            GKM_PLUGIN_TONE_SUCCESS,
            4000
        );
        Runtime::Notify(
            "漫画包更新完成",
            std::format("漫画包 {} 已安装并刷新缓存，新加载的漫画将立即生效。", installed.version)
        );
    });

    if (!spawned) {
        isDownloading.store(false, std::memory_order_release);
        ClearProgressState();
    }
}

void HandleConfirmCallback(void* userData) {
    auto* rawPtr = static_cast<std::shared_ptr<PendingConfirmRequest>*>(userData);
    if (!rawPtr) {
        return;
    }
    std::unique_ptr<std::shared_ptr<PendingConfirmRequest>> holder(rawPtr);
    std::shared_ptr<PendingConfirmRequest> req = *holder;
    if (!req) {
        return;
    }

    bool expected = false;
    if (!req->handled.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        return;
    }
    {
        std::scoped_lock lock(confirmMutex);
        if (activeConfirm == req) {
            activeConfirm.reset();
        }
    }
    if (Runtime::IsShuttingDown()) {
        return;
    }
    if (req->kind == DownloadKind::Texture) {
        StartTextureDownloadAndInstall(req);
    } else if (req->kind == DownloadKind::Comic) {
        StartComicDownloadAndInstall(req);
    } else if (req->kind == DownloadKind::Data) {
        StartDataDownloadAndStage(req);
    }
}

void HandleDismissCallback(void* userData) {
    auto* rawPtr = static_cast<std::shared_ptr<PendingConfirmRequest>*>(userData);
    if (!rawPtr) {
        return;
    }
    std::unique_ptr<std::shared_ptr<PendingConfirmRequest>> holder(rawPtr);
    std::shared_ptr<PendingConfirmRequest> req = *holder;
    if (!req) {
        return;
    }

    bool expected = false;
    if (!req->handled.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        return;
    }
    {
        std::scoped_lock lock(confirmMutex);
        if (activeConfirm == req) {
            activeConfirm.reset();
        }
    }
    if (req->chainTextureCheck && !Runtime::IsShuttingDown()) {
        CheckForTextureUpdateAsync(false);
    }
}

} // namespace

std::string ReadLocalVersion(const std::filesystem::path& rootDir) {
    std::string version = ReadSmallTextFile(rootDir / L"local-files" / L"version.txt");
    if (version.empty()) {
        version = ReadSmallTextFile(rootDir / L"version.txt");
    }
    if (version.empty()) {
        std::error_code ec;
        const auto archivePath = rootDir / L"local-files.zip";
        if (std::filesystem::is_regular_file(archivePath, ec) && !ec) {
            GakumasLocal::Vfs::OverlayVfs probe;
            if (probe.MountArchiveOnly(archivePath)) {
                version = probe.ReadArchiveVersion();
            }
        }
    }
    return version;
}

std::string ReadStagedVersion(const std::filesystem::path& rootDir) {
    const auto stagingDir = rootDir / L"update-staging";
    std::string version = ReadSmallTextFile(stagingDir / L"version.txt");
    if (!version.empty()) {
        return version;
    }
    std::error_code ec;
    const auto stagedZip = stagingDir / L"local-files.zip";
    if (std::filesystem::is_regular_file(stagedZip, ec) && !ec) {
        GakumasLocal::Vfs::OverlayVfs probe;
        if (probe.MountArchiveOnly(stagedZip)) {
            return probe.ReadArchiveVersion();
        }
    }
    const auto extractedDir = stagingDir / L"extracted";
    if (std::filesystem::is_directory(extractedDir, ec)) {
        return ReadVersionFromDataRoot(FindExtractedRoot(extractedDir));
    }
    return {};
}

std::string ReadLocalTextureVersion(const std::filesystem::path& rootDir) {
    std::string version = ReadSmallTextFile(rootDir / L"texture2d" / L"texture_version.txt");
    if (TextUtil::EqualsIgnoreCaseAscii(version, "Unknown")) {
        return {};
    }
    return version;
}

std::string ReadLocalComicVersion(const std::filesystem::path& rootDir) {
    const auto comicRoot = rootDir / L"texture2d" / L"image" / L"comic";
    std::string version = ReadSmallTextFile(comicRoot / L"comic_version.txt");
    if (TextUtil::EqualsIgnoreCaseAscii(version, "Unknown")) {
        version.clear();
    }
    if (version.empty()) {
        std::error_code ec;
        if (std::filesystem::is_directory(comicRoot / L"1ko", ec) ||
            std::filesystem::is_directory(comicRoot / L"4ko", ec)) {
            return "legacy";
        }
    }
    return version;
}

ReleaseInfo ParseReleaseJson(std::string_view jsonText, std::string_view preferredAssetName) {
    ReleaseInfo info;
    if (jsonText.starts_with("\xEF\xBB\xBF")) {
        jsonText.remove_prefix(3);
    }

    const nlohmann::json data = nlohmann::json::parse(jsonText.begin(), jsonText.end(), nullptr, false);
    if (data.is_discarded() || !data.is_object()) {
        info.error = "Release API response is not a valid JSON object";
        return info;
    }

    const auto tagIt = data.find("tag_name");
    if (tagIt == data.end() || !tagIt->is_string()) {
        info.error = "Release API response missing string tag_name";
        return info;
    }
    const std::string rawTag = tagIt->get<std::string>();
    const std::string_view trimmedTag = TextUtil::TrimAscii(rawTag);
    if (trimmedTag.empty()) {
        info.error = "Release API response has empty tag_name";
        return info;
    }

    std::string body;
    if (const auto bodyIt = data.find("body"); bodyIt != data.end() && bodyIt->is_string()) {
        body = std::string(TextUtil::TrimAscii(bodyIt->get<std::string>()));
    }

    const auto assetsIt = data.find("assets");
    if (assetsIt == data.end() || !assetsIt->is_array()) {
        info.error = "Release API response missing assets array";
        return info;
    }

    const std::string lowerPreferred = TextUtil::AsciiToLower(preferredAssetName);
    std::string chosenName;
    std::string chosenUrl;
    for (const auto& asset : *assetsIt) {
        if (!asset.is_object()) {
            continue;
        }
        const auto nameIt = asset.find("name");
        const auto urlIt = asset.find("browser_download_url");
        if (nameIt == asset.end() || urlIt == asset.end() || !nameIt->is_string() || !urlIt->is_string()) {
            continue;
        }

        const std::string name = nameIt->get<std::string>();
        const std::string url = std::string(TextUtil::TrimAscii(urlIt->get<std::string>()));
        if (!IsHttpUrl(url)) {
            continue;
        }

        const std::string lowerName = TextUtil::AsciiToLower(name);
        if (!lowerName.ends_with(".zip")) {
            continue;
        }

        if (chosenUrl.empty()) {
            chosenName = name;
            chosenUrl = url;
        }
        if (!lowerPreferred.empty() && lowerName == lowerPreferred) {
            chosenName = name;
            chosenUrl = url;
            break;
        }
    }

    if (chosenUrl.empty()) {
        info.error = "No .zip asset found in release";
        return info;
    }

    info.valid = true;
    info.tagName.assign(trimmedTag);
    info.body = std::move(body);
    info.assetName = std::move(chosenName);
    info.downloadUrl = std::move(chosenUrl);
    return info;
}

TextureReleaseInfo ParseTextureReleaseJson(std::string_view jsonText) {
    return ParseReleaseJson(jsonText, kPreferredTextureZipName);
}

TextureReleaseInfo ParseComicReleaseJson(std::string_view jsonText) {
    return ParseReleaseJson(jsonText, kPreferredComicZipName);
}

std::filesystem::path FindTextureSourceDir(const std::filesystem::path& extractedDir) {
    std::error_code ec;
    if (!std::filesystem::is_directory(extractedDir, ec)) {
        return {};
    }

    std::filesystem::path fallback;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(
             extractedDir,
             std::filesystem::directory_options::skip_permission_denied,
             ec
         )) {
        if (ec) {
            break;
        }
        std::error_code fileEc;
        if (!entry.is_regular_file(fileEc) || fileEc) {
            continue;
        }
        const std::string filename = TextUtil::WideToUtf8(entry.path().filename().wstring());
        if (!TextUtil::EqualsIgnoreCaseAscii(filename, "texture_version.txt")) {
            continue;
        }

        const std::filesystem::path parent = entry.path().parent_path();
        const std::string parentName = TextUtil::WideToUtf8(parent.filename().wstring());
        if (TextUtil::EqualsIgnoreCaseAscii(parentName, "texture2d")) {
            return parent;
        }
        if (fallback.empty()) {
            fallback = parent;
        }
    }
    return fallback;
}

StageValidationResult ValidateStagedArchive(const std::filesystem::path& zipPath) {
    StageValidationResult result;
    const GakumasLocal::Vfs::ArchiveValidation check =
        GakumasLocal::Vfs::OverlayVfs::ValidateTranslationArchive(zipPath);
    if (!check.valid) {
        result.error = check.error;
        return result;
    }
    const auto parsedVersion = DottedVersion::Parse(check.version);
    if (!parsedVersion) {
        result.error = "Invalid version.txt in staged ZIP archive";
        return result;
    }
    result.valid = true;
    result.version = parsedVersion->Normalize();
    result.dataRoot = zipPath;
    return result;
}

StageValidationResult ValidateExtractedStage(const std::filesystem::path& extractedDir) {
    StageValidationResult result;
    std::error_code ec;
    if (!std::filesystem::is_directory(extractedDir, ec)) {
        result.error = "Extracted staging directory does not exist";
        return result;
    }

    const std::filesystem::path dataRoot = FindExtractedRoot(extractedDir);
    const std::string rawVersion = ReadVersionFromDataRoot(dataRoot);
    const auto parsedVersion = DottedVersion::Parse(rawVersion);
    if (!parsedVersion) {
        result.error = "Missing or invalid version.txt in staged data";
        return result;
    }
    if (!HasRequiredPayload(dataRoot, result.error)) {
        return result;
    }

    result.valid = true;
    result.version = parsedVersion->Normalize();
    result.dataRoot = dataRoot;
    return result;
}

ApplyResult ApplyPendingUpdate(const std::filesystem::path& rootDir) {
    ApplyResult result;
    std::error_code ec;

    const auto stagingDir = rootDir / L"update-staging";
    const auto stagedZip = stagingDir / L"local-files.zip";
    const auto localFilesDir = rootDir / L"local-files";
    const auto archiveDest = rootDir / L"local-files.zip";

    // Fast path: single-file Overlay VFS ZIP archive swap (zero bulk extraction).
    if (std::filesystem::is_regular_file(stagedZip, ec) && !ec) {
        const StageValidationResult validation = ValidateStagedArchive(stagedZip);
        if (!validation.valid) {
            result.error = true;
            result.message = std::format("Invalid staged archive discarded: {}", validation.error);
            RemoveDirectoryQuietly(stagingDir);
            return result;
        }

        const bool hasLocalData =
            (std::filesystem::is_regular_file(archiveDest, ec) && !ec) ||
            (std::filesystem::is_regular_file(localFilesDir / L"localization.json", ec) && !ec);
        const std::string localVersion = ReadLocalVersion(rootDir);

        if (hasLocalData && !localVersion.empty() && !IsVersionNewer(validation.version, localVersion)) {
            result.message = std::format(
                "Staged v{} is not newer than local v{}; cleaning staging.",
                validation.version,
                localVersion
            );
            RemoveDirectoryQuietly(stagingDir);
            return result;
        }

        std::filesystem::create_directories(rootDir, ec);
        std::string moveError;
        if (!MoveFileExW(
                stagedZip.c_str(),
                archiveDest.c_str(),
                MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH
            )) {
            const DWORD err = GetLastError();
            result.error = true;
            result.message = std::format("Failed to commit local-files.zip (Win32 {})", err);
            return result;
        }

        // Extract only native Unity font AssetBundle (gakumasassets) to local-files/ for LoadFromFileAsync.
        std::filesystem::create_directories(localFilesDir, ec);
        {
            GakumasLocal::Vfs::OverlayVfs committedVfs;
            if (committedVfs.MountArchiveOnly(archiveDest) && committedVfs.Exists("gakumasassets")) {
                (void)committedVfs.ExtractToDisk("gakumasassets", localFilesDir / L"gakumasassets", true);
            }
        }

        // Remove legacy unpacked bulk files from local-files/ so stale loose files cannot shadow local-files.zip.
        // User overrides live in <rootDir>/overrides/ and are never touched by the updater.
        for (const wchar_t* legacyDir : {L"masterTrans", L"genericTrans", L"resource"}) {
            RemoveDirectoryQuietly(localFilesDir / legacyDir);
        }
        for (const wchar_t* legacyFile : {
                 L"localization.json",
                 L"generic.json",
                 L"generic.split.json",
                 L"descriptionOrder.json",
                 L"gkamsZHFontMIX.otf",
             }) {
            std::filesystem::remove(localFilesDir / legacyFile, ec);
        }

        WriteTextFile(localFilesDir / L"version.txt", validation.version);
        WriteTextFile(rootDir / L"version.txt", validation.version);
        RemoveDirectoryQuietly(stagingDir);
        RemoveDirectoryQuietly(rootDir / L"previous");

        result.applied = true;
        result.appliedVersion = validation.version;
        result.message = std::format("Applied staged localization VFS archive v{}", validation.version);
        return result;
    }

    // Legacy path: unpacked update-staging/extracted/ directory swap.
    const auto extractedDir = stagingDir / L"extracted";
    if (!std::filesystem::is_directory(extractedDir, ec)) {
        return result;
    }

    const StageValidationResult validation = ValidateExtractedStage(extractedDir);
    if (!validation.valid) {
        result.error = true;
        result.message = std::format("Invalid staged update discarded: {}", validation.error);
        RemoveDirectoryQuietly(stagingDir);
        return result;
    }

    const bool localExists = std::filesystem::is_directory(localFilesDir, ec);
    const std::string localVersion = ReadLocalVersion(rootDir);

    if (localExists && !localVersion.empty() && !IsVersionNewer(validation.version, localVersion)) {
        result.message = std::format(
            "Staged v{} is not newer than local v{}; cleaning staging.",
            validation.version,
            localVersion
        );
        RemoveDirectoryQuietly(stagingDir);
        return result;
    }

    const auto previousDir = rootDir / L"previous";
    const auto previousLocalFiles = previousDir / L"local-files";
    const auto stagedLocalFiles = validation.dataRoot / L"local-files";

    std::string moveError;
    if (localExists) {
        RemoveDirectoryQuietly(previousDir);
        std::filesystem::create_directories(previousDir, ec);
        if (ec) {
            result.error = true;
            result.message = std::format("Failed to create backup directory: {}", ec.message());
            return result;
        }
        if (!MoveDirectoryWithRetry(localFilesDir, previousLocalFiles, moveError)) {
            result.error = true;
            result.message = std::format("Failed to back up existing local-files/: {}", moveError);
            return result;
        }
    }

    if (!MoveDirectoryWithRetry(stagedLocalFiles, localFilesDir, moveError)) {
        if (localExists) {
            std::string rollbackError;
            if (!MoveDirectoryWithRetry(previousLocalFiles, localFilesDir, rollbackError)) {
                result.message = std::format(
                    "Commit failed ({}) AND rollback failed ({})",
                    moveError,
                    rollbackError
                );
            } else {
                result.message = std::format("Commit failed ({}); rolled back previous local-files/.", moveError);
            }
        } else {
            result.message = std::format("Commit failed: {}", moveError);
        }
        result.error = true;
        return result;
    }

    WriteTextFile(localFilesDir / L"version.txt", validation.version);
    WriteTextFile(rootDir / L"version.txt", validation.version);
    RemoveDirectoryQuietly(stagingDir);
    RemoveDirectoryQuietly(previousDir);

    result.applied = true;
    result.appliedVersion = validation.version;
    result.message = std::format("Applied staged localization data v{}", validation.version);
    return result;
}

TextureInstallResult InstallTextureArchiveFromFile(
    const std::filesystem::path& zipPath,
    const std::filesystem::path& rootDir,
    std::string_view expectedVersion,
    std::stop_token stopToken
) {
    return InstallTextureArchiveInternal(zipPath, rootDir, expectedVersion, false, stopToken);
}

TextureInstallResult InstallComicArchiveFromFile(
    const std::filesystem::path& zipPath,
    const std::filesystem::path& rootDir,
    std::string_view expectedVersion,
    std::stop_token stopToken
) {
    return InstallComicArchiveInternal(zipPath, rootDir, expectedVersion, false, stopToken);
}

void Initialize(
    const std::filesystem::path& rootDir,
    std::string_view fallbackBaseUrl,
    std::string_view textureApiUrl
) {
    const std::string_view trimmedTexUrl = TextUtil::TrimAscii(textureApiUrl);
    {
        std::scoped_lock lock(stateMutex);
        updaterRootDir = rootDir;
        fallbackBaseUrlStr.assign(TextUtil::TrimAscii(fallbackBaseUrl));
        textureApiUrlStr = trimmedTexUrl.empty() ? std::string{kDefaultTextureApiUrl} : std::string{trimmedTexUrl};
        cachedDataVersion = ReadLocalVersion(rootDir);
        cachedStagedVersion = ReadStagedVersion(rootDir);
        cachedTextureVersion = ReadLocalTextureVersion(rootDir);
        cachedComicVersion = ReadLocalComicVersion(rootDir);
        cachedStagedTextureVersion.clear();
        cachedStagedComicVersion.clear();
    }
    isUpdatePending.store(!cachedStagedVersion.empty(), std::memory_order_release);
    isTextureUpdatePending.store(false, std::memory_order_release);
    isComicUpdatePending.store(false, std::memory_order_release);
    ClearProgressState();
}

void UpdateFallbackUrl(std::string_view fallbackBaseUrl) {
    std::scoped_lock lock(stateMutex);
    fallbackBaseUrlStr.assign(TextUtil::TrimAscii(fallbackBaseUrl));
}

void UpdateTextureApiUrl(std::string_view textureApiUrl) {
    const std::string_view trimmed = TextUtil::TrimAscii(textureApiUrl);
    std::scoped_lock lock(stateMutex);
    textureApiUrlStr = trimmed.empty() ? std::string{kDefaultTextureApiUrl} : std::string{trimmed};
}

void SetTextureUpdatedCallback(std::function<void()> callback) {
    std::scoped_lock lock(stateMutex);
    textureUpdatedCallback = std::move(callback);
}

void Shutdown() {
    {
        std::scoped_lock lock(confirmMutex);
        activeConfirm.reset();
    }
    {
        std::scoped_lock lock(stateMutex);
        textureUpdatedCallback = nullptr;
        cachedStagedTextureVersion.clear();
        cachedStagedComicVersion.clear();
    }
    isChecking.store(false, std::memory_order_release);
    isDownloading.store(false, std::memory_order_release);
    isTextureUpdatePending.store(false, std::memory_order_release);
    isComicUpdatePending.store(false, std::memory_order_release);
    ClearProgressState();
}

bool CheckForUpdateAsync(bool manual) {
    if (isDownloading.load(std::memory_order_acquire)) {
        if (manual) {
            Runtime::Toast("loc-update", "更新任务正在进行中，请稍候。", GKM_PLUGIN_TONE_NEUTRAL, 3000);
        }
        return false;
    }
    if (HasActiveConfirmDialog()) {
        if (manual) {
            Runtime::Toast("loc-update", "请先处理当前的更新确认窗口。", GKM_PLUGIN_TONE_NEUTRAL, 3000);
        }
        return false;
    }

    bool expected = false;
    if (!isChecking.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        if (manual) {
            Runtime::Toast("loc-update", "正在检查更新，请稍候...", GKM_PLUGIN_TONE_NEUTRAL, 2500);
        }
        return false;
    }

    SetProgressState(DownloadKind::Data, DownloadPhase::Checking, -1.0f);
    const bool spawned = Runtime::SpawnWorker([manual](std::stop_token stopToken) {
        struct CheckGuard {
            ~CheckGuard() {
                if (!isDownloading.load(std::memory_order_acquire)) {
                    ClearProgressState();
                }
                isChecking.store(false, std::memory_order_release);
            }
        } guard;

        RunDataUpdateCheck(manual, false, stopToken);
    });

    if (!spawned) {
        ClearProgressState();
        isChecking.store(false, std::memory_order_release);
        return false;
    }
    return true;
}

bool CheckForTextureUpdateAsync(bool manual) {
    if (isDownloading.load(std::memory_order_acquire)) {
        if (manual) {
            Runtime::Toast("loc-texture-update", "更新任务正在进行中，请稍候。", GKM_PLUGIN_TONE_NEUTRAL, 3000);
        }
        return false;
    }
    if (HasActiveConfirmDialog()) {
        if (manual) {
            Runtime::Toast("loc-texture-update", "请先处理当前的更新确认窗口。", GKM_PLUGIN_TONE_NEUTRAL, 3000);
        }
        return false;
    }

    bool expected = false;
    if (!isChecking.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        if (manual) {
            Runtime::Toast("loc-texture-update", "正在检查更新，请稍候...", GKM_PLUGIN_TONE_NEUTRAL, 2500);
        }
        return false;
    }

    SetProgressState(DownloadKind::Texture, DownloadPhase::Checking, -1.0f);
    const bool spawned = Runtime::SpawnWorker([manual](std::stop_token stopToken) {
        struct CheckGuard {
            ~CheckGuard() {
                if (!isDownloading.load(std::memory_order_acquire)) {
                    ClearProgressState();
                }
                isChecking.store(false, std::memory_order_release);
            }
        } guard;

        RunTextureUpdateCheck(manual, stopToken);
    });

    if (!spawned) {
        ClearProgressState();
        isChecking.store(false, std::memory_order_release);
        return false;
    }
    return true;
}

bool CheckForComicUpdateAsync(bool manual) {
    if (isDownloading.load(std::memory_order_acquire)) {
        if (manual) {
            Runtime::Toast("loc-comic-update", "更新任务正在进行中，请稍候。", GKM_PLUGIN_TONE_NEUTRAL, 3000);
        }
        return false;
    }
    if (HasActiveConfirmDialog()) {
        if (manual) {
            Runtime::Toast("loc-comic-update", "请先处理当前的更新确认窗口。", GKM_PLUGIN_TONE_NEUTRAL, 3000);
        }
        return false;
    }

    bool expected = false;
    if (!isChecking.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        if (manual) {
            Runtime::Toast("loc-comic-update", "正在检查更新，请稍候...", GKM_PLUGIN_TONE_NEUTRAL, 2500);
        }
        return false;
    }

    SetProgressState(DownloadKind::Comic, DownloadPhase::Checking, -1.0f);
    const bool spawned = Runtime::SpawnWorker([manual](std::stop_token stopToken) {
        struct CheckGuard {
            ~CheckGuard() {
                if (!isDownloading.load(std::memory_order_acquire)) {
                    ClearProgressState();
                }
                isChecking.store(false, std::memory_order_release);
            }
        } guard;

        RunPackUpdateCheck(manual, true, stopToken);
    });

    if (!spawned) {
        ClearProgressState();
        isChecking.store(false, std::memory_order_release);
        return false;
    }
    return true;
}

void CheckForUpdatesOnStartupAsync() {
    if (isDownloading.load(std::memory_order_acquire) || HasActiveConfirmDialog()) {
        return;
    }

    bool expected = false;
    if (!isChecking.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        return;
    }

    SetProgressState(DownloadKind::Data, DownloadPhase::Checking, -1.0f);
    const bool spawned = Runtime::SpawnWorker([](std::stop_token stopToken) {
        struct CheckGuard {
            ~CheckGuard() {
                if (!isDownloading.load(std::memory_order_acquire)) {
                    ClearProgressState();
                }
                isChecking.store(false, std::memory_order_release);
            }
        } guard;

        RunDataUpdateCheck(false, true, stopToken);
    });

    if (!spawned) {
        ClearProgressState();
        isChecking.store(false, std::memory_order_release);
    }
}

void RefreshVersions() {
    std::scoped_lock lock(stateMutex);
    if (updaterRootDir.empty()) {
        return;
    }
    cachedDataVersion = ReadLocalVersion(updaterRootDir);
    cachedStagedVersion = ReadStagedVersion(updaterRootDir);
    cachedTextureVersion = ReadLocalTextureVersion(updaterRootDir);
    cachedComicVersion = ReadLocalComicVersion(updaterRootDir);
    isUpdatePending.store(!cachedStagedVersion.empty(), std::memory_order_release);
}

UpdateStatusSnapshot GetStatusSnapshot() {
    std::scoped_lock lock(stateMutex);
    return UpdateStatusSnapshot{
        .dataVersion = cachedDataVersion,
        .stagedVersion = cachedStagedVersion,
        .textureVersion = cachedTextureVersion,
        .stagedTextureVersion = cachedStagedTextureVersion,
        .comicVersion = cachedComicVersion,
        .stagedComicVersion = cachedStagedComicVersion,
        .updatePending = isUpdatePending.load(std::memory_order_acquire),
        .textureUpdatePending = isTextureUpdatePending.load(std::memory_order_acquire),
        .comicUpdatePending = isComicUpdatePending.load(std::memory_order_acquire),
        .updateDownloading = isDownloading.load(std::memory_order_acquire),
        .activeDownloadKind = static_cast<DownloadKind>(activeKind.load(std::memory_order_acquire)),
        .activeDownloadPhase = static_cast<DownloadPhase>(activePhase.load(std::memory_order_acquire)),
        .downloadProgress = currentProgress.load(std::memory_order_acquire),
    };
}

const char* GetDataVersionCStr() noexcept {
    thread_local std::string snapshot;
    {
        std::scoped_lock lock(stateMutex);
        snapshot = cachedDataVersion;
    }
    return snapshot.c_str();
}

const char* GetTextureVersionCStr() noexcept {
    thread_local std::string snapshot;
    {
        std::scoped_lock lock(stateMutex);
        snapshot = cachedTextureVersion;
    }
    return snapshot.c_str();
}

} // namespace GkmLocalization::Data::Updater
