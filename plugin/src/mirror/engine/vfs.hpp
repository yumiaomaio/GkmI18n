#pragma once

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace GakumasLocal::Vfs {

struct ArchiveValidation {
    bool valid = false;
    std::string version;
    std::string error;
    size_t entryCount = 0;
    size_t masterTableCount = 0;
};

// Thread-safe 3-layer read-only Overlay VFS:
//   Layer 0 (highest): <rootDir>/overrides/     (user/translator hot-overrides, untouched by updater)
//   Layer 1 (middle):  <localFilesDir>/         (loose files, full backwards compatibility & tests)
//   Layer 2 (base):    <rootDir>/local-files.zip (single compressed archive with O(1) Central Directory index)
class OverlayVfs {
public:
    OverlayVfs();
    ~OverlayVfs();

    OverlayVfs(const OverlayVfs&) = delete;
    OverlayVfs& operator=(const OverlayVfs&) = delete;

    // Mounts loose directories and optional local-files.zip (auto-detecting internal prefix).
    bool Mount(
        const std::filesystem::path& rootDir,
        const std::filesystem::path& localFilesDir
    );

    // Mounts a specific ZIP archive directly (used for staging validation and standalone inspection).
    bool MountArchiveOnly(const std::filesystem::path& zipPath);

    void Unmount() noexcept;

    [[nodiscard]] bool HasZipArchive() const noexcept;
    [[nodiscard]] size_t ZipEntryCount() const noexcept;
    [[nodiscard]] const std::filesystem::path& LocalFilesDir() const noexcept;
    [[nodiscard]] const std::filesystem::path& OverrideDir() const noexcept;
    [[nodiscard]] const std::filesystem::path& ArchivePath() const noexcept;

    // Normalized relative path lookup (case-insensitive for ZIP entries; forward slashes; rejects '..').
    [[nodiscard]] bool Exists(std::string_view relPath) const;

    // Reads a file from the highest-priority layer containing it.
    [[nodiscard]] bool ReadFile(std::string_view relPath, std::string& outBytes) const;

    // Lists normalized relative paths under dirRelPath (e.g. "genericTrans", "masterTrans", "resource"),
    // merged and deduplicated across all mounted layers in deterministic sorted order.
    [[nodiscard]] std::vector<std::string> ListFiles(
        std::string_view dirRelPath,
        bool recursive
    ) const;

    // Finds the first file with matching filename (case-insensitive) across mounted layers.
    [[nodiscard]] std::string FindFileByName(
        std::string_view filename,
        int maxDepth = 5
    ) const;

    // Extracts a single file from the VFS to disk (e.g. gakumasassets for Unity AssetBundle.LoadFromFileAsync).
    [[nodiscard]] bool ExtractToDisk(
        std::string_view relPath,
        const std::filesystem::path& destPath,
        bool overwrite = false
    ) const;

    // Reads version.txt from the archive (checks both <prefix>version.txt and <prefix>local-files/version.txt).
    [[nodiscard]] std::string ReadArchiveVersion() const;

    // Pure helper: validates a staged translation ZIP in-memory (Zip Slip, version.txt, localization.json, masterTrans/).
    [[nodiscard]] static ArchiveValidation ValidateTranslationArchive(
        const std::filesystem::path& zipPath
    );

    // Normalizes a relative path to forward slashes; returns empty string if unsafe (absolute, drive, or '..').
    [[nodiscard]] static std::string NormalizeSafeRelPath(std::string_view raw);

private:
    struct ZipState;

    [[nodiscard]] bool ReadFromLooseDir(
        const std::filesystem::path& baseDir,
        std::string_view relPath,
        std::string& outBytes
    ) const;

    [[nodiscard]] bool ExistsInLooseDir(
        const std::filesystem::path& baseDir,
        std::string_view relPath
    ) const;

    [[nodiscard]] bool ReadFromZipLocked(
        const ZipState& zs,
        uint32_t fileIndex,
        uint64_t uncompressedSize,
        std::string& outBytes
    ) const;

    mutable std::mutex zipMutex_;
    std::filesystem::path rootDir_;
    std::filesystem::path overrideDir_;
    std::filesystem::path localFilesDir_;
    std::filesystem::path archivePath_;
    std::unique_ptr<ZipState> zip_;
};

} // namespace GakumasLocal::Vfs
