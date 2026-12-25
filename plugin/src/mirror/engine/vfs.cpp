/**
 * @file vfs.cpp
 * @brief 3-layer read-only Overlay VFS (overrides/ -> local-files/ -> local-files.zip) powered by miniz.
 *
 * Key Mechanisms:
 * - Unicode-Safe Random Access: Opens ZIP via _wfopen + mz_zip_reader_init_cfile so non-ASCII
 *   Windows install paths always work, indexing the Central Directory once into an O(1) hash map.
 * - Automatic Prefix Normalization: Supports GitHub wrapper folders (e.g. GakumasTranslationData/local-files/),
 *   direct local-files/, or flat archive layouts transparently.
 * - Zip Slip Defense: Rejects absolute paths, drive prefixes, and '..' segments during both mount and lookup.
 */

#include "vfs.hpp"

#include "engine_log.hpp"
#include "string_hash.hpp"
#include "string_parser.hpp"

#include <miniz.h>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <unordered_set>

namespace GakumasLocal::Vfs {
namespace {

constexpr uint64_t kMaxSingleEntryBytes = 256ull * 1024ull * 1024ull;

std::string ToLowerAscii(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        out.push_back(static_cast<char>(std::tolower(c)));
    }
    return out;
}

std::string TrimWhitespace(std::string_view s) {
    size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) ++start;
    size_t end = s.size();
    while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) --end;
    return std::string(s.substr(start, end - start));
}

bool ValidateRawZipPath(std::string_view raw) {
    if (raw.empty()) return false;
    if (raw.front() == '/' || raw.front() == '\\') return false;
    if (raw.find(':') != std::string_view::npos) return false;
    size_t pos = 0;
    while (pos <= raw.size()) {
        size_t sep = raw.find_first_of("/\\", pos);
        const std::string_view part = (sep == std::string_view::npos)
            ? raw.substr(pos)
            : raw.substr(pos, sep - pos);
        if (part == "..") return false;
        if (sep == std::string_view::npos) break;
        pos = sep + 1;
    }
    return true;
}

std::string NormalizeZipEntryRaw(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    for (char c : raw) {
        const char norm = (c == '\\') ? '/' : c;
        if (norm == '/' && !out.empty() && out.back() == '/') continue;
        out.push_back(norm);
    }
    while (out.starts_with("./")) {
        out.erase(0, 2);
    }
    return out;
}

std::filesystem::path Utf8RelToPath(std::string_view relUtf8) {
    return std::filesystem::path(Misc::ToUTF16(relUtf8));
}

} // namespace

struct OverlayVfs::ZipState {
    struct Entry {
        uint32_t index = 0;
        std::string relPath; // Original casing relative to local-files/
        uint64_t uncompressedSize = 0;
    };

    FILE* file = nullptr;
    mz_zip_archive archive{};
    bool initialized = false;
    // Lowercase normalized path relative to local-files/ -> Entry
    GakumasLocal::TextMap<Entry> entries;
    // Optional root-level version.txt index (outside local-files/ prefix if present)
    uint32_t rootVersionIndex = UINT32_MAX;
    uint64_t rootVersionSize = 0;

    ~ZipState() {
        if (initialized) {
            mz_zip_reader_end(&archive);
            initialized = false;
        }
        if (file) {
            (void)std::fclose(file);
            file = nullptr;
        }
    }
};

OverlayVfs::OverlayVfs() = default;
OverlayVfs::~OverlayVfs() = default;

std::string OverlayVfs::NormalizeSafeRelPath(std::string_view raw) {
    if (raw.empty()) return {};
    if (raw.front() == '/' || raw.front() == '\\') return {};
    if (raw.find(':') != std::string_view::npos) return {};

    std::string out;
    out.reserve(raw.size());
    size_t pos = 0;
    while (pos <= raw.size()) {
        size_t sep = raw.find_first_of("/\\", pos);
        const std::string_view part = (sep == std::string_view::npos)
            ? raw.substr(pos)
            : raw.substr(pos, sep - pos);
        if (part == "..") return {};
        if (!part.empty() && part != ".") {
            if (!out.empty()) out.push_back('/');
            out.append(part);
        }
        if (sep == std::string_view::npos) break;
        pos = sep + 1;
    }
    return out;
}

bool OverlayVfs::Mount(
    const std::filesystem::path& rootDir,
    const std::filesystem::path& localFilesDir
) {
    Unmount();

    rootDir_ = rootDir;
    localFilesDir_ = localFilesDir;
    if (!rootDir.empty()) {
        overrideDir_ = rootDir / L"overrides";
    }

    std::error_code ec;
    std::filesystem::path candidateZip;
    if (!rootDir.empty() && std::filesystem::is_regular_file(rootDir / L"local-files.zip", ec) && !ec) {
        candidateZip = rootDir / L"local-files.zip";
    } else if (!localFilesDir.empty() && std::filesystem::is_regular_file(localFilesDir / L"local-files.zip", ec) && !ec) {
        candidateZip = localFilesDir / L"local-files.zip";
    }

    if (!candidateZip.empty()) {
        if (!MountArchiveOnly(candidateZip)) {
            EngineLog::WarnFmt("OverlayVfs: failed to mount archive '{}'; falling back to loose files.",
                Misc::ToUTF8(candidateZip.wstring()));
        } else {
            // Re-attach loose layers alongside mounted archive.
            rootDir_ = rootDir;
            localFilesDir_ = localFilesDir;
            if (!rootDir.empty()) {
                overrideDir_ = rootDir / L"overrides";
            }
        }
    }

    return true;
}

bool OverlayVfs::MountArchiveOnly(const std::filesystem::path& zipPath) {
    Unmount();

    std::error_code ec;
    if (!std::filesystem::is_regular_file(zipPath, ec) || ec) {
        return false;
    }
    const uint64_t fileSize = std::filesystem::file_size(zipPath, ec);
    if (ec || fileSize == 0) {
        return false;
    }

    auto zs = std::make_unique<ZipState>();
#if defined(_WIN32)
    if (_wfopen_s(&zs->file, zipPath.c_str(), L"rb") != 0) {
        zs->file = nullptr;
    }
#else
    zs->file = std::fopen(zipPath.c_str(), "rb");
#endif
    if (!zs->file) {
        return false;
    }

    if (!mz_zip_reader_init_cfile(&zs->archive, zs->file, fileSize, 0)) {
        return false;
    }
    zs->initialized = true;

    const mz_uint numFiles = mz_zip_reader_get_num_files(&zs->archive);

    // Pass 1: validate paths (Zip Slip) and detect the archive root prefix containing localization.json.
    struct RawEntry {
        uint32_t index;
        std::string normPath;
        std::string lowerPath;
        uint64_t uncompressedSize;
    };
    std::vector<RawEntry> rawEntries;
    rawEntries.reserve(numFiles);

    std::string detectedPrefix;
    bool foundLocalFilesPrefix = false;
    std::string fallbackPrefix;
    bool foundFallbackPrefix = false;

    for (mz_uint i = 0; i < numFiles; ++i) {
        if (mz_zip_reader_is_file_a_directory(&zs->archive, i)) {
            continue;
        }
        mz_zip_archive_file_stat st{};
        if (!mz_zip_reader_file_stat(&zs->archive, i, &st)) {
            return false;
        }
        const std::string_view rawName(st.m_filename);
        if (!ValidateRawZipPath(rawName)) {
            EngineLog::ErrorFmt("OverlayVfs: rejected unsafe ZIP entry '{}'", rawName);
            return false;
        }
        std::string norm = NormalizeZipEntryRaw(rawName);
        if (norm.empty() || norm.back() == '/') continue;
        std::string lower = ToLowerAscii(norm);

        if (!foundLocalFilesPrefix) {
            constexpr std::string_view kMarker = "local-files/localization.json";
            if (lower == kMarker) {
                detectedPrefix = "local-files/";
                foundLocalFilesPrefix = true;
            } else if (lower.ends_with("/local-files/localization.json")) {
                const size_t suffixLen = std::string_view("localization.json").size();
                detectedPrefix = lower.substr(0, lower.size() - suffixLen);
                foundLocalFilesPrefix = true;
            }
        }
        if (!foundFallbackPrefix) {
            if (lower == "localization.json") {
                fallbackPrefix.clear();
                foundFallbackPrefix = true;
            } else if (lower.ends_with("/localization.json")) {
                const size_t suffixLen = std::string_view("localization.json").size();
                fallbackPrefix = lower.substr(0, lower.size() - suffixLen);
                foundFallbackPrefix = true;
            }
        }

        rawEntries.push_back(RawEntry{
            .index = static_cast<uint32_t>(i),
            .normPath = std::move(norm),
            .lowerPath = std::move(lower),
            .uncompressedSize = st.m_uncomp_size,
        });
    }

    const std::string activePrefix = foundLocalFilesPrefix
        ? detectedPrefix
        : (foundFallbackPrefix ? fallbackPrefix : std::string{});

    // Determine optional parent prefix (e.g. "gakumastranslationdata/" when activePrefix is "gakumastranslationdata/local-files/")
    // so root-level version.txt alongside local-files/ can also be read.
    std::string versionParentPrefix;
    if (activePrefix.ends_with("local-files/")) {
        versionParentPrefix = activePrefix.substr(0, activePrefix.size() - std::string_view("local-files/").size());
    }
    const std::string rootVersionKey = versionParentPrefix + "version.txt";

    // Pass 2: populate O(1) normalized lookup map.
    zs->entries.reserve(rawEntries.size());
    for (auto& re : rawEntries) {
        if (re.lowerPath == rootVersionKey) {
            zs->rootVersionIndex = re.index;
            zs->rootVersionSize = re.uncompressedSize;
        }
        if (!activePrefix.empty() && !re.lowerPath.starts_with(activePrefix)) {
            continue;
        }
        const std::string relOrig = re.normPath.substr(activePrefix.size());
        const std::string relLower = re.lowerPath.substr(activePrefix.size());
        if (relLower.empty()) continue;

        zs->entries.emplace(relLower, ZipState::Entry{
            .index = re.index,
            .relPath = relOrig,
            .uncompressedSize = re.uncompressedSize,
        });
    }

    std::scoped_lock lock(zipMutex_);
    archivePath_ = zipPath;
    zip_ = std::move(zs);
    return true;
}

void OverlayVfs::Unmount() noexcept {
    std::scoped_lock lock(zipMutex_);
    zip_.reset();
    archivePath_.clear();
    rootDir_.clear();
    overrideDir_.clear();
    localFilesDir_.clear();
}

bool OverlayVfs::HasZipArchive() const noexcept {
    std::scoped_lock lock(zipMutex_);
    return zip_ != nullptr && zip_->initialized;
}

size_t OverlayVfs::ZipEntryCount() const noexcept {
    std::scoped_lock lock(zipMutex_);
    return zip_ ? zip_->entries.size() : 0;
}

const std::filesystem::path& OverlayVfs::LocalFilesDir() const noexcept {
    return localFilesDir_;
}

const std::filesystem::path& OverlayVfs::OverrideDir() const noexcept {
    return overrideDir_;
}

const std::filesystem::path& OverlayVfs::ArchivePath() const noexcept {
    return archivePath_;
}

bool OverlayVfs::ExistsInLooseDir(
    const std::filesystem::path& baseDir,
    std::string_view relPath
) const {
    if (baseDir.empty() || relPath.empty()) return false;
    std::error_code ec;
    return std::filesystem::is_regular_file(baseDir / Utf8RelToPath(relPath), ec) && !ec;
}

bool OverlayVfs::ReadFromLooseDir(
    const std::filesystem::path& baseDir,
    std::string_view relPath,
    std::string& outBytes
) const {
    if (baseDir.empty() || relPath.empty()) return false;
    const std::filesystem::path fullPath = baseDir / Utf8RelToPath(relPath);
    std::error_code ec;
    if (!std::filesystem::is_regular_file(fullPath, ec) || ec) {
        return false;
    }
    std::ifstream file(fullPath, std::ios::binary | std::ios::ate);
    if (!file.is_open()) {
        return false;
    }
    const std::streamoff sz = file.tellg();
    if (sz < 0) return false;
    file.seekg(0, std::ios::beg);
    outBytes.resize(static_cast<size_t>(sz));
    if (sz > 0) {
        file.read(outBytes.data(), sz);
        if (!file) {
            outBytes.clear();
            return false;
        }
    }
    return true;
}

bool OverlayVfs::ReadFromZipLocked(
    const ZipState& zs,
    uint32_t fileIndex,
    uint64_t uncompressedSize,
    std::string& outBytes
) const {
    if (!zs.initialized || uncompressedSize > kMaxSingleEntryBytes) {
        return false;
    }
    outBytes.resize(static_cast<size_t>(uncompressedSize));
    if (uncompressedSize == 0) {
        return true;
    }
    auto& mutableArchive = const_cast<mz_zip_archive&>(zs.archive);
    if (!mz_zip_reader_extract_to_mem(&mutableArchive, fileIndex, outBytes.data(), outBytes.size(), 0)) {
        outBytes.clear();
        return false;
    }
    return true;
}

bool OverlayVfs::Exists(std::string_view relPath) const {
    const std::string norm = NormalizeSafeRelPath(relPath);
    if (norm.empty()) return false;

    if (ExistsInLooseDir(overrideDir_, norm)) return true;
    if (ExistsInLooseDir(localFilesDir_, norm)) return true;

    const std::string lower = ToLowerAscii(norm);
    std::scoped_lock lock(zipMutex_);
    return zip_ && zip_->entries.contains(lower);
}

bool OverlayVfs::ReadFile(std::string_view relPath, std::string& outBytes) const {
    const std::string norm = NormalizeSafeRelPath(relPath);
    if (norm.empty()) return false;

    if (ReadFromLooseDir(overrideDir_, norm, outBytes)) return true;
    if (ReadFromLooseDir(localFilesDir_, norm, outBytes)) return true;

    const std::string lower = ToLowerAscii(norm);
    std::scoped_lock lock(zipMutex_);
    if (!zip_) return false;
    const auto it = zip_->entries.find(lower);
    if (it == zip_->entries.end()) return false;
    return ReadFromZipLocked(*zip_, it->second.index, it->second.uncompressedSize, outBytes);
}

std::vector<std::string> OverlayVfs::ListFiles(
    std::string_view dirRelPath,
    bool recursive
) const {
    const std::string normDir = dirRelPath.empty() ? std::string{} : NormalizeSafeRelPath(dirRelPath);
    if (!dirRelPath.empty() && normDir.empty()) {
        return {};
    }
    const std::string lowerPrefix = normDir.empty() ? std::string{} : (ToLowerAscii(normDir) + "/");

    // Key = lowercase normalized relPath (for cross-layer dedup), Value = canonical relPath
    std::unordered_map<std::string, std::string> merged;

    auto scanLoose = [&](const std::filesystem::path& baseDir) {
        if (baseDir.empty()) return;
        const std::filesystem::path targetDir = normDir.empty() ? baseDir : (baseDir / Utf8RelToPath(normDir));
        std::error_code ec;
        if (!std::filesystem::is_directory(targetDir, ec) || ec) return;

        auto acceptPath = [&](const std::filesystem::path& fullPath) {
            std::error_code relEc;
            const std::filesystem::path rel = std::filesystem::relative(fullPath, baseDir, relEc);
            if (relEc) return;
            const std::string norm = NormalizeSafeRelPath(Misc::ToUTF8(rel.wstring()));
            if (norm.empty()) return;
            const std::string lower = ToLowerAscii(norm);
            merged.try_emplace(lower, norm);
        };

        if (recursive) {
            for (const auto& entry : std::filesystem::recursive_directory_iterator(
                     targetDir, std::filesystem::directory_options::skip_permission_denied, ec)) {
                if (ec) break;
                std::error_code fileEc;
                if (entry.is_regular_file(fileEc) && !fileEc) {
                    acceptPath(entry.path());
                }
            }
        } else {
            for (const auto& entry : std::filesystem::directory_iterator(targetDir, ec)) {
                if (ec) break;
                std::error_code fileEc;
                if (entry.is_regular_file(fileEc) && !fileEc) {
                    acceptPath(entry.path());
                }
            }
        }
    };

    // Scan in priority order so higher-priority casing wins on collision.
    scanLoose(overrideDir_);
    scanLoose(localFilesDir_);

    {
        std::scoped_lock lock(zipMutex_);
        if (zip_) {
            for (const auto& [lowerKey, entry] : zip_->entries) {
                if (!lowerPrefix.empty() && !lowerKey.starts_with(lowerPrefix)) {
                    continue;
                }
                if (!recursive) {
                    const std::string_view tail = std::string_view(lowerKey).substr(lowerPrefix.size());
                    if (tail.find('/') != std::string_view::npos) {
                        continue;
                    }
                }
                merged.try_emplace(lowerKey, entry.relPath);
            }
        }
    }

    std::vector<std::string> out;
    out.reserve(merged.size());
    for (auto& [_, path] : merged) {
        out.push_back(std::move(path));
    }
    std::sort(out.begin(), out.end());
    return out;
}

std::string OverlayVfs::FindFileByName(std::string_view filename, int maxDepth) const {
    const std::string targetLower = ToLowerAscii(filename);
    if (targetLower.empty()) return {};

    const auto allFiles = ListFiles("", true);
    for (const auto& rel : allFiles) {
        int depth = 0;
        for (char c : rel) {
            if (c == '/') ++depth;
        }
        if (depth > maxDepth) continue;
        const size_t slash = rel.rfind('/');
        const std::string_view base = (slash == std::string::npos)
            ? std::string_view(rel)
            : std::string_view(rel).substr(slash + 1);
        if (ToLowerAscii(base) == targetLower) {
            return rel;
        }
    }
    return {};
}

bool OverlayVfs::ExtractToDisk(
    std::string_view relPath,
    const std::filesystem::path& destPath,
    bool overwrite
) const {
    std::error_code ec;
    if (!overwrite && std::filesystem::is_regular_file(destPath, ec) && !ec) {
        return true;
    }

    std::string bytes;
    if (!ReadFile(relPath, bytes)) {
        return false;
    }

    if (destPath.has_parent_path()) {
        std::filesystem::create_directories(destPath.parent_path(), ec);
        if (ec) return false;
    }

    const std::filesystem::path tmpPath = destPath.wstring() + L".tmp";
    {
        std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc);
        if (!out.is_open()) return false;
        if (!bytes.empty()) {
            out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        }
        out.flush();
        if (!out.good()) {
            out.close();
            std::filesystem::remove(tmpPath, ec);
            return false;
        }
    }

    std::filesystem::remove(destPath, ec);
    ec.clear();
    std::filesystem::rename(tmpPath, destPath, ec);
    if (ec) {
        std::filesystem::remove(tmpPath, ec);
        return false;
    }
    return true;
}

std::string OverlayVfs::ReadArchiveVersion() const {
    std::scoped_lock lock(zipMutex_);
    if (!zip_ || !zip_->initialized) return {};

    std::string raw;
    if (zip_->rootVersionIndex != UINT32_MAX &&
        ReadFromZipLocked(*zip_, zip_->rootVersionIndex, zip_->rootVersionSize, raw)) {
        const std::string trimmed = TrimWhitespace(raw);
        if (!trimmed.empty()) return trimmed;
    }
    if (const auto it = zip_->entries.find("version.txt"); it != zip_->entries.end()) {
        if (ReadFromZipLocked(*zip_, it->second.index, it->second.uncompressedSize, raw)) {
            return TrimWhitespace(raw);
        }
    }
    return {};
}

ArchiveValidation OverlayVfs::ValidateTranslationArchive(const std::filesystem::path& zipPath) {
    ArchiveValidation result{};
    OverlayVfs probe;
    if (!probe.MountArchiveOnly(zipPath)) {
        result.error = "Invalid or unsafe translation ZIP archive";
        return result;
    }

    result.entryCount = probe.ZipEntryCount();
    result.version = probe.ReadArchiveVersion();
    if (result.version.empty()) {
        result.error = "Missing version.txt in translation ZIP archive";
        return result;
    }
    if (!probe.Exists("localization.json")) {
        result.error = "Missing local-files/localization.json in translation ZIP archive";
        return result;
    }

    const auto masterFiles = probe.ListFiles("masterTrans", false);
    for (const auto& f : masterFiles) {
        if (ToLowerAscii(f).ends_with(".json")) {
            ++result.masterTableCount;
        }
    }
    if (result.masterTableCount == 0) {
        result.error = "Missing local-files/masterTrans/*.json in translation ZIP archive";
        return result;
    }

    result.valid = true;
    return result;
}

} // namespace GakumasLocal::Vfs
