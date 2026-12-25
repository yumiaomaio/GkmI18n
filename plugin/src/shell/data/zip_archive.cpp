/**
 * @file zip_archive.cpp
 * @brief Streaming ZIP extractor built on miniz with strict Windows path validation.
 *
 * Key Mechanisms:
 * - Streaming Extraction: Uses mz_zip_reader_extract_to_callback to avoid per-entry heap spikes.
 * - Path Containment: Rejects traversal, absolute/UNC paths, drive letters, and DOS device names.
 * - Overflow-Safe Quota: Checks entrySize > maxTotal - totalWritten before extracting.
 */

#include "shell/data/zip_archive.hpp"

#include "shell/host/text_util.hpp"

#include <miniz.h>

#include <windows.h>

#include <array>
#include <format>
#include <fstream>
#include <vector>

namespace GkmLocalization::Data::ZipArchive {
namespace {

bool IsWindowsReservedName(std::string_view component) {
    // Strip trailing dots/spaces because Win32 normalizes them away when resolving device names.
    while (!component.empty() && (component.back() == '.' || component.back() == ' ')) {
        component.remove_suffix(1);
    }
    if (component.empty()) {
        return false;
    }

    const size_t dot = component.find('.');
    const std::string_view stem = (dot == std::string_view::npos) ? component : component.substr(0, dot);

    static constexpr std::array<std::string_view, 22> kReservedNames{
        "CON", "PRN", "AUX", "NUL",
        "COM1", "COM2", "COM3", "COM4", "COM5", "COM6", "COM7", "COM8", "COM9",
        "LPT1", "LPT2", "LPT3", "LPT4", "LPT5", "LPT6", "LPT7", "LPT8", "LPT9",
    };
    for (const std::string_view reserved : kReservedNames) {
        if (TextUtil::EqualsIgnoreCaseAscii(stem, reserved)) {
            return true;
        }
    }
    return false;
}

bool HasInvalidWindowsChar(std::string_view segment) {
    for (const char ch : segment) {
        const unsigned char u = static_cast<unsigned char>(ch);
        if (u < 0x20 || ch == '<' || ch == '>' || ch == ':' || ch == '"' || ch == '|' || ch == '?' || ch == '*') {
            return true;
        }
    }
    return false;
}

struct StreamContext {
    std::ofstream* stream = nullptr;
    uint64_t written = 0;
    uint64_t entryLimit = 0;
    uint64_t remainingTotal = 0;
    std::stop_token stopToken;
    std::string error;
};

size_t WriteCallback(void* opaque, mz_uint64 fileOffset, const void* buffer, size_t size) {
    auto* ctx = static_cast<StreamContext*>(opaque);
    (void)fileOffset;
    if (ctx->stopToken.stop_requested()) {
        ctx->error = "Extraction cancelled";
        return 0;
    }
    if (size == 0) {
        return 0;
    }
    if (size > ctx->entryLimit - ctx->written) {
        ctx->error = "ZIP entry exceeded per-entry size limit during extraction";
        return 0;
    }
    if (size > ctx->remainingTotal - ctx->written) {
        ctx->error = "ZIP archive exceeded total extracted size limit";
        return 0;
    }
    ctx->stream->write(static_cast<const char*>(buffer), static_cast<std::streamsize>(size));
    if (!(*ctx->stream)) {
        ctx->error = "Failed to write extracted file data to disk";
        return 0;
    }
    ctx->written += size;
    return size;
}

bool OpenArchiveFromPath(mz_zip_archive& zip, const std::filesystem::path& zipPath, std::string& error) {
    mz_zip_zero_struct(&zip);
    const std::string utf8Path = TextUtil::WideToUtf8(zipPath.wstring());
    if (utf8Path.empty()) {
        error = "ZIP path is empty";
        return false;
    }
    if (!mz_zip_reader_init_file(&zip, utf8Path.c_str(), 0)) {
        error = std::format(
            "Failed to open ZIP archive: {}",
            mz_zip_get_error_string(mz_zip_get_last_error(&zip))
        );
        return false;
    }
    return true;
}

bool IsPathContained(const std::filesystem::path& root, const std::filesystem::path& candidate) {
    auto rootIt = root.begin();
    auto candIt = candidate.begin();
    for (; rootIt != root.end(); ++rootIt, ++candIt) {
        if (candIt == candidate.end()) {
            return false;
        }
        if (!TextUtil::EqualsIgnoreCaseAscii(
                TextUtil::WideToUtf8(rootIt->wstring()),
                TextUtil::WideToUtf8(candIt->wstring())
            )) {
            return false;
        }
    }
    return true;
}

} // namespace

bool ValidateRelativeEntryPath(
    std::string_view rawPath,
    std::filesystem::path& outRelativePath,
    bool& outIsDirectory,
    std::string& outError
) {
    outRelativePath.clear();
    outIsDirectory = false;
    outError.clear();

    if (rawPath.empty()) {
        outError = "ZIP entry path is empty";
        return false;
    }
    if (rawPath.find('\0') != std::string_view::npos) {
        outError = "ZIP entry path contains NUL byte";
        return false;
    }

    std::string normalized(rawPath);
    for (char& ch : normalized) {
        if (ch == '\\') {
            ch = '/';
        }
    }

    if (normalized.front() == '/') {
        outError = std::format("ZIP entry uses absolute path: {}", rawPath);
        return false;
    }
    if (normalized.size() >= 2 && normalized[1] == ':') {
        outError = std::format("ZIP entry uses drive-letter path: {}", rawPath);
        return false;
    }

    outIsDirectory = normalized.back() == '/';

    std::filesystem::path rel;
    size_t pos = 0;
    while (pos < normalized.size()) {
        const size_t slash = normalized.find('/', pos);
        const std::string_view segment = (slash == std::string_view::npos)
            ? std::string_view(normalized).substr(pos)
            : std::string_view(normalized).substr(pos, slash - pos);
        pos = (slash == std::string_view::npos) ? normalized.size() : slash + 1;

        if (segment.empty() || segment == ".") {
            continue;
        }
        if (segment == "..") {
            outError = std::format("ZIP entry contains path traversal: {}", rawPath);
            return false;
        }
        if (HasInvalidWindowsChar(segment)) {
            outError = std::format("ZIP entry contains invalid Windows path character: {}", rawPath);
            return false;
        }
        if (segment.back() == '.' || segment.back() == ' ') {
            outError = std::format("ZIP entry has trailing dot or space: {}", rawPath);
            return false;
        }
        if (IsWindowsReservedName(segment)) {
            outError = std::format("ZIP entry uses reserved Windows device name: {}", rawPath);
            return false;
        }
        rel /= std::filesystem::path(TextUtil::Utf8ToWide(segment));
    }

    if (rel.empty() && !outIsDirectory) {
        outError = std::format("ZIP entry resolves to empty path: {}", rawPath);
        return false;
    }

    outRelativePath = std::move(rel);
    return true;
}

ExtractResult ExtractToDirectory(
    const std::filesystem::path& zipPath,
    const std::filesystem::path& destDir,
    const ExtractOptions& options,
    std::stop_token stopToken
) {
    ExtractResult result;
    std::error_code ec;

    std::filesystem::create_directories(destDir, ec);
    if (ec) {
        result.error = std::format("Failed to create extraction directory: {}", ec.message());
        return result;
    }

    const std::filesystem::path canonicalDest = std::filesystem::weakly_canonical(destDir, ec);
    if (ec) {
        result.error = std::format("Failed to resolve extraction directory: {}", ec.message());
        return result;
    }

    mz_zip_archive zip{};
    if (!OpenArchiveFromPath(zip, zipPath, result.error)) {
        return result;
    }

    struct ZipCloser {
        mz_zip_archive* archive = nullptr;
        ~ZipCloser() {
            if (archive) {
                mz_zip_reader_end(archive);
            }
        }
    } closer{&zip};

    const mz_uint entryCount = mz_zip_reader_get_num_files(&zip);
    if (entryCount > options.maxEntries) {
        result.error = std::format("ZIP archive entry count ({}) exceeds limit ({})", entryCount, options.maxEntries);
        return result;
    }

    std::vector<char> nameBuffer(4096);
    for (mz_uint i = 0; i < entryCount; ++i) {
        if (stopToken.stop_requested()) {
            result.error = "Extraction cancelled";
            return result;
        }

        mz_zip_archive_file_stat stat{};
        if (!mz_zip_reader_file_stat(&zip, i, &stat)) {
            result.error = std::format("Failed to read ZIP entry stat at index {}", i);
            return result;
        }

        const mz_uint nameLen = mz_zip_reader_get_filename(&zip, i, nullptr, 0);
        if (nameLen == 0) {
            result.error = std::format("ZIP entry at index {} has empty filename", i);
            return result;
        }
        if (nameLen > nameBuffer.size()) {
            nameBuffer.resize(nameLen);
        }
        mz_zip_reader_get_filename(&zip, i, nameBuffer.data(), nameLen);
        const std::string_view rawName(nameBuffer.data(), nameLen > 0 ? nameLen - 1 : 0);

        std::filesystem::path relPath;
        bool isDirectory = false;
        if (!ValidateRelativeEntryPath(rawName, relPath, isDirectory, result.error)) {
            return result;
        }

        if (mz_zip_reader_is_file_a_directory(&zip, i)) {
            isDirectory = true;
        }

        if (relPath.empty()) {
            continue;
        }

        const std::filesystem::path targetPath = (canonicalDest / relPath).lexically_normal();
        if (!IsPathContained(canonicalDest, targetPath)) {
            result.error = std::format("ZIP entry escapes extraction root: {}", rawName);
            return result;
        }

        if (isDirectory) {
            std::filesystem::create_directories(targetPath, ec);
            if (ec) {
                result.error = std::format("Failed to create directory '{}': {}", rawName, ec.message());
                return result;
            }
            continue;
        }

        const uint64_t declaredSize = static_cast<uint64_t>(stat.m_uncomp_size);
        if (declaredSize > options.maxEntryBytes) {
            result.error = std::format(
                "ZIP entry '{}' ({} bytes) exceeds per-entry limit ({})",
                rawName,
                declaredSize,
                options.maxEntryBytes
            );
            return result;
        }
        if (declaredSize > options.maxTotalBytes - result.bytesExtracted) {
            result.error = std::format(
                "ZIP archive exceeds total extraction limit ({} bytes) at '{}'",
                options.maxTotalBytes,
                rawName
            );
            return result;
        }

        if (const auto parent = targetPath.parent_path(); !parent.empty()) {
            std::filesystem::create_directories(parent, ec);
            if (ec) {
                result.error = std::format("Failed to create parent directory for '{}': {}", rawName, ec.message());
                return result;
            }
        }

        std::ofstream out(targetPath, std::ios::binary | std::ios::trunc);
        if (!out.is_open()) {
            result.error = std::format("Failed to create extracted file '{}'", rawName);
            return result;
        }

        StreamContext ctx{
            .stream = &out,
            .written = 0,
            .entryLimit = options.maxEntryBytes,
            .remainingTotal = options.maxTotalBytes - result.bytesExtracted,
            .stopToken = stopToken,
            .error = {},
        };
        const mz_bool ok = mz_zip_reader_extract_to_callback(&zip, i, &WriteCallback, &ctx, 0);
        out.flush();
        const bool flushOk = static_cast<bool>(out);
        out.close();

        if (!ok || !flushOk || !ctx.error.empty()) {
            std::filesystem::remove(targetPath, ec);
            if (!ctx.error.empty()) {
                result.error = ctx.error;
            } else if (!flushOk) {
                result.error = std::format("Failed to flush extracted file '{}'", rawName);
            } else {
                result.error = std::format(
                    "Failed to extract '{}': {}",
                    rawName,
                    mz_zip_get_error_string(mz_zip_get_last_error(&zip))
                );
            }
            return result;
        }

        result.bytesExtracted += ctx.written;
        ++result.filesExtracted;
    }

    result.ok = true;
    return result;
}

} // namespace GkmLocalization::Data::ZipArchive
