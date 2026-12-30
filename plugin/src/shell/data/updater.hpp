#pragma once

#include <gkm_plugin/abi.h>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <stop_token>
#include <string>
#include <string_view>

namespace GkmLocalization::Data::Updater {

enum class DownloadKind : int32_t {
    None = 0,
    Data = 1,
    Texture = 2,
    Comic = 3,
};

enum class DownloadPhase : int32_t {
    Idle = 0,
    Checking = 1,
    Downloading = 2,
    Extracting = 3,
    Verifying = 4,
};

struct UpdaterConfig {
    std::string mainVersionUrl =
        "https://raw.githubusercontent.com/chinosk6/GakumasTranslationData/main/version.txt";
    std::string mainZipUrl =
        "https://github.com/chinosk6/GakumasTranslationData/releases/latest/download/GakumasTranslationData.zip";
    std::string fallbackBaseUrl;
    std::string upstreamMirrorApiUrl =
        "https://uma.chinosk6.cn/api/gkms_trans_data";
    std::string textureApiUrl = "https://texture.gakumas.cn/api/gkms_texture_base";
};

struct ApplyResult {
    bool applied = false;
    bool error = false;
    std::string appliedVersion;
    std::string message;
};

struct StageValidationResult {
    bool valid = false;
    std::string version;
    std::filesystem::path dataRoot;
    std::string error;
};

struct ReleaseInfo {
    bool valid = false;
    std::string tagName;
    std::string body;
    std::string downloadUrl;
    std::string assetName;
    std::string error;
};

using TextureReleaseInfo = ReleaseInfo;

struct TextureInstallResult {
    bool installed = false;
    std::string version;
    std::string error;
};

struct UpdateStatusSnapshot {
    std::string dataVersion;
    std::string stagedVersion;
    std::string textureVersion;
    std::string stagedTextureVersion;
    std::string comicVersion;
    std::string stagedComicVersion;
    bool updatePending = false;
    bool textureUpdatePending = false;
    bool comicUpdatePending = false;
    bool updateDownloading = false;
    DownloadKind activeDownloadKind = DownloadKind::None;
    DownloadPhase activeDownloadPhase = DownloadPhase::Idle;
    float downloadProgress = -1.0f;
};

// Reads local version.txt under rootDir/local-files/version.txt (or rootDir/version.txt).
[[nodiscard]] std::string ReadLocalVersion(const std::filesystem::path& rootDir);

// Reads staged version.txt from rootDir/update-staging.
[[nodiscard]] std::string ReadStagedVersion(const std::filesystem::path& rootDir);

// Reads local texture version from rootDir/texture2d/texture_version.txt.
[[nodiscard]] std::string ReadLocalTextureVersion(const std::filesystem::path& rootDir);

// Reads local comic pack version from rootDir/texture2d/image/comic/comic_version.txt.
[[nodiscard]] std::string ReadLocalComicVersion(const std::filesystem::path& rootDir);

// Parses a GitHub-style release JSON payload (including mirror APIs).
// Prefers an asset matching preferredAssetName (case-insensitive) when provided,
// falling back to the first .zip asset.
[[nodiscard]] ReleaseInfo ParseReleaseJson(
    std::string_view jsonText,
    std::string_view preferredAssetName = {}
);

// Parses a GitHub-style texture release JSON payload.
// Prefers an asset named texture2d.zip (case-insensitive), falling back to the first .zip asset.
[[nodiscard]] TextureReleaseInfo ParseTextureReleaseJson(std::string_view jsonText);

// Parses a GitHub-style comic pack release JSON payload (texture2d-comic.zip).
[[nodiscard]] TextureReleaseInfo ParseComicReleaseJson(std::string_view jsonText);

// Recursively locates the directory containing texture_version.txt, preferring one named texture2d.
[[nodiscard]] std::filesystem::path FindTextureSourceDir(const std::filesystem::path& extractedDir);

// Validates a staged translation ZIP archive purely in-memory via OverlayVfs
// (Zip Slip check, version.txt, local-files/localization.json, and local-files/masterTrans/*.json).
[[nodiscard]] StageValidationResult ValidateStagedArchive(const std::filesystem::path& zipPath);

// Locates the extracted data root (supports direct layout and GitHub single top-level wrapper folder)
// and validates version.txt, local-files/localization.json, and local-files/masterTrans/.
[[nodiscard]] StageValidationResult ValidateExtractedStage(const std::filesystem::path& extractedDir);

// Applies a staged update (either update-staging/local-files.zip VFS archive or legacy extracted/)
// if staged version > local version (or local data is missing), and cleans up staging and previous/ backups.
[[nodiscard]] ApplyResult ApplyPendingUpdate(const std::filesystem::path& rootDir);

// Extracts, verifies, and atomically installs a texture pack ZIP into rootDir/texture2d/.
// Backs up the existing directory to rootDir/previous-texture2d/ and rolls back on swap failure.
// Invokes the registered texture-updated callback after a successful commit.
[[nodiscard]] TextureInstallResult InstallTextureArchiveFromFile(
    const std::filesystem::path& zipPath,
    const std::filesystem::path& rootDir,
    std::string_view expectedVersion = {},
    std::stop_token stopToken = {}
);

// Extracts, verifies, and atomically installs a comic pack ZIP into rootDir/texture2d/image/comic/.
[[nodiscard]] TextureInstallResult InstallComicArchiveFromFile(
    const std::filesystem::path& zipPath,
    const std::filesystem::path& rootDir,
    std::string_view expectedVersion = {},
    std::stop_token stopToken = {}
);

// Initializes updater state with plugin root directory, optional fallback base URL, and texture API URL.
void Initialize(
    const std::filesystem::path& rootDir,
    std::string_view fallbackBaseUrl = {},
    std::string_view textureApiUrl = {}
);
void UpdateFallbackUrl(std::string_view fallbackBaseUrl);
void UpdateTextureApiUrl(std::string_view textureApiUrl);
void SetTextureUpdatedCallback(std::function<void()> callback);
void Shutdown();

// Queries remote translation version.txt and prompts user via host confirm dialog when newer.
// Returns true when a check worker was started, or false if already busy / awaiting confirm.
bool CheckForUpdateAsync(bool manual);

// Queries remote texture API JSON and prompts user via host confirm dialog when missing or outdated.
// Returns true when a check worker was started, or false if already busy / awaiting confirm.
bool CheckForTextureUpdateAsync(bool manual);

// Queries the comic pack API and prompts the user when missing or outdated.
bool CheckForComicUpdateAsync(bool manual);

// Checks translation data first, then chains into texture pack check without colliding confirm dialogs.
void CheckForUpdatesOnStartupAsync();

// Refreshes cached local/staged version strings (e.g., after reload).
void RefreshVersions();

[[nodiscard]] UpdateStatusSnapshot GetStatusSnapshot();
[[nodiscard]] const char* GetDataVersionCStr() noexcept;
[[nodiscard]] const char* GetTextureVersionCStr() noexcept;

} // namespace GkmLocalization::Data::Updater
