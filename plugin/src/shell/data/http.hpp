#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <stop_token>
#include <string>
#include <string_view>

namespace GkmLocalization::Data::Http {

struct HttpOptions {
    uint32_t resolveTimeoutMs = 10000;
    uint32_t connectTimeoutMs = 10000;
    uint32_t sendTimeoutMs = 30000;
    uint32_t receiveTimeoutMs = 30000;
    uint32_t maxRedirects = 5;
    uint64_t maxBytes = 256ull * 1024ull * 1024ull;
    std::string_view userAgent = "gkms-localization/2.0";
};

struct HttpTextResult {
    bool ok = false;
    uint32_t statusCode = 0;
    std::string body;
    std::string error;
};

struct HttpFileResult {
    bool ok = false;
    uint32_t statusCode = 0;
    uint64_t bytesWritten = 0;
    uint64_t contentLength = 0;
    bool hasContentLength = false;
    std::string error;
};

using ProgressCallback = std::function<void(uint64_t downloaded, uint64_t total)>;

[[nodiscard]] HttpTextResult FetchText(
    std::string_view url,
    const HttpOptions& options = {},
    std::stop_token stopToken = {}
);

[[nodiscard]] HttpFileResult DownloadFile(
    std::string_view url,
    const std::filesystem::path& outputPath,
    const HttpOptions& options = {},
    std::stop_token stopToken = {},
    const ProgressCallback& onProgress = {}
);

} // namespace GkmLocalization::Data::Http
