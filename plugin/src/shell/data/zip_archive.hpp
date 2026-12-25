#pragma once

#include <cstdint>
#include <filesystem>
#include <stop_token>
#include <string>

namespace GkmLocalization::Data::ZipArchive {

struct ExtractOptions {
    uint64_t maxTotalBytes = 1024ull * 1024ull * 1024ull;
    uint64_t maxEntryBytes = 256ull * 1024ull * 1024ull;
    uint32_t maxEntries = 50000;
};

struct ExtractResult {
    bool ok = false;
    uint32_t filesExtracted = 0;
    uint64_t bytesExtracted = 0;
    std::string error;
};

// Validates a ZIP entry path against traversal, absolute paths, drive letters, and reserved device names.
[[nodiscard]] bool ValidateRelativeEntryPath(
    std::string_view rawPath,
    std::filesystem::path& outRelativePath,
    bool& outIsDirectory,
    std::string& outError
);

// Streams entries from zipPath directly to disk under destDir using a fixed callback buffer.
[[nodiscard]] ExtractResult ExtractToDirectory(
    const std::filesystem::path& zipPath,
    const std::filesystem::path& destDir,
    const ExtractOptions& options = {},
    std::stop_token stopToken = {}
);

} // namespace GkmLocalization::Data::ZipArchive
