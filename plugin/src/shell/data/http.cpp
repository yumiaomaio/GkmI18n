/**
 * @file http.cpp
 * @brief WinHTTP GET client with redirect support, cancellation, and Content-Length verification.
 *
 * Key Mechanisms:
 * - Strict Completeness Check: Verifies downloaded byte count matches Content-Length when provided.
 * - Cancellation: Checks stop_token between chunks and aborts cleanly, removing partial files.
 */

#include "shell/data/http.hpp"

#include "shell/host/text_util.hpp"

#include <windows.h>
#include <winhttp.h>

#include <array>
#include <charconv>
#include <format>
#include <fstream>
#include <mutex>
#include <utility>
#include <vector>

namespace GkmLocalization::Data::Http {
namespace {

constexpr uint64_t kDefaultTextMaxBytes = 4ull * 1024ull * 1024ull;
constexpr size_t kChunkSize = 64uz * 1024uz;

// Thread-safe handle bundle allowing std::stop_callback to abort blocking WinHTTP calls
// immediately on shutdown without double-closing handles.
class CancelableWinHttpHandles {
public:
    CancelableWinHttpHandles() = default;
    ~CancelableWinHttpHandles() { CloseAll(); }

    CancelableWinHttpHandles(const CancelableWinHttpHandles&) = delete;
    CancelableWinHttpHandles& operator=(const CancelableWinHttpHandles&) = delete;

    bool SetSession(HINTERNET handle) noexcept { return Assign(session_, handle); }
    bool SetConnect(HINTERNET handle) noexcept { return Assign(connect_, handle); }
    bool SetRequest(HINTERNET handle) noexcept { return Assign(request_, handle); }

    [[nodiscard]] HINTERNET GetSession() noexcept {
        std::scoped_lock lock(mutex_);
        return session_;
    }

    [[nodiscard]] HINTERNET GetConnect() noexcept {
        std::scoped_lock lock(mutex_);
        return connect_;
    }

    [[nodiscard]] HINTERNET GetRequest() noexcept {
        std::scoped_lock lock(mutex_);
        return request_;
    }

    void Cancel() noexcept {
        HINTERNET req = nullptr;
        {
            std::scoped_lock lock(mutex_);
            cancelled_ = true;
            req = std::exchange(request_, nullptr);
        }
        // Only abort the leaf request handle concurrently; parent session/connect handles
        // are closed on the owning worker thread in CloseAll() after stopCallback finishes.
        if (req) {
            WinHttpCloseHandle(req);
        }
    }

private:
    void CloseAll() noexcept {
        HINTERNET req = nullptr;
        HINTERNET conn = nullptr;
        HINTERNET sess = nullptr;
        {
            std::scoped_lock lock(mutex_);
            cancelled_ = true;
            req = std::exchange(request_, nullptr);
            conn = std::exchange(connect_, nullptr);
            sess = std::exchange(session_, nullptr);
        }
        if (req) {
            WinHttpCloseHandle(req);
        }
        if (conn) {
            WinHttpCloseHandle(conn);
        }
        if (sess) {
            WinHttpCloseHandle(sess);
        }
    }

    bool Assign(HINTERNET& slot, HINTERNET handle) noexcept {
        if (!handle) {
            return false;
        }
        bool closeImmediately = false;
        {
            std::scoped_lock lock(mutex_);
            if (cancelled_) {
                closeImmediately = true;
            } else {
                slot = handle;
            }
        }
        if (closeImmediately) {
            WinHttpCloseHandle(handle);
            return false;
        }
        return true;
    }

    std::mutex mutex_;
    bool cancelled_ = false;
    HINTERNET session_ = nullptr;
    HINTERNET connect_ = nullptr;
    HINTERNET request_ = nullptr;
};

struct ParsedUrl {
    std::wstring host;
    std::wstring path;
    INTERNET_PORT port = 0;
    bool secure = false;
};

std::string FormatWin32Error(std::string_view context, DWORD error) {
    return std::format("{} (WinHTTP/Win32 error {})", context, error);
}

bool CrackUrl(std::string_view url, ParsedUrl& out, std::string& error) {
    const std::wstring wideUrl = TextUtil::Utf8ToWide(url);
    if (wideUrl.empty()) {
        error = "URL is empty or invalid UTF-8";
        return false;
    }

    URL_COMPONENTS comps{};
    comps.dwStructSize = sizeof(comps);
    comps.dwSchemeLength = static_cast<DWORD>(-1);
    comps.dwHostNameLength = static_cast<DWORD>(-1);
    comps.dwUrlPathLength = static_cast<DWORD>(-1);
    comps.dwExtraInfoLength = static_cast<DWORD>(-1);

    if (!WinHttpCrackUrl(wideUrl.c_str(), static_cast<DWORD>(wideUrl.size()), 0, &comps)) {
        error = FormatWin32Error("Failed to parse URL", GetLastError());
        return false;
    }
    if (comps.nScheme != INTERNET_SCHEME_HTTP && comps.nScheme != INTERNET_SCHEME_HTTPS) {
        error = "Unsupported URL scheme (only HTTP/HTTPS allowed)";
        return false;
    }

    out.host.assign(comps.lpszHostName, comps.dwHostNameLength);
    out.path.assign(comps.lpszUrlPath, comps.dwUrlPathLength);
    if (comps.dwExtraInfoLength > 0) {
        out.path.append(comps.lpszExtraInfo, comps.dwExtraInfoLength);
    }
    if (out.path.empty()) {
        out.path = L"/";
    }
    out.port = comps.nPort;
    out.secure = (comps.nScheme == INTERNET_SCHEME_HTTPS);
    return true;
}

bool QueryContentLength(HINTERNET request, uint64_t& outLength, bool& hasLength) {
    outLength = 0;
    hasLength = false;

    std::array<wchar_t, 64> buffer{};
    DWORD bufferBytes = static_cast<DWORD>(buffer.size() * sizeof(wchar_t));
    if (!WinHttpQueryHeaders(
            request,
            WINHTTP_QUERY_CONTENT_LENGTH,
            WINHTTP_HEADER_NAME_BY_INDEX,
            buffer.data(),
            &bufferBytes,
            WINHTTP_NO_HEADER_INDEX
        )) {
        return false;
    }

    const std::string ascii = TextUtil::WideToUtf8(buffer.data());
    const std::string_view trimmed = TextUtil::TrimAscii(ascii);
    if (trimmed.empty()) {
        return false;
    }
    uint64_t parsed = 0;
    const auto [ptr, ec] = std::from_chars(trimmed.data(), trimmed.data() + trimmed.size(), parsed);
    if (ec != std::errc{} || ptr != trimmed.data() + trimmed.size()) {
        return false;
    }
    outLength = parsed;
    hasLength = true;
    return true;
}

std::string QueryStatusCode(HINTERNET request, uint32_t& outCode) {
    DWORD code = 0;
    DWORD codeSize = sizeof(code);
    if (!WinHttpQueryHeaders(
            request,
            WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
            WINHTTP_HEADER_NAME_BY_INDEX,
            &code,
            &codeSize,
            WINHTTP_NO_HEADER_INDEX
        )) {
        outCode = 0;
        return FormatWin32Error("Failed to query HTTP status code", GetLastError());
    }
    outCode = code;
    return {};
}

bool OpenAndSendRequest(
    const HttpOptions& options,
    std::string_view url,
    std::stop_token stopToken,
    CancelableWinHttpHandles& handles,
    uint32_t& statusCodeOut,
    uint64_t& contentLengthOut,
    bool& hasContentLengthOut,
    std::string& errorOut
) {
    if (stopToken.stop_requested()) {
        errorOut = "Request cancelled";
        return false;
    }

    ParsedUrl parsed;
    if (!CrackUrl(url, parsed, errorOut)) {
        return false;
    }

    const std::wstring agent = TextUtil::Utf8ToWide(options.userAgent);
    HINTERNET rawSession = WinHttpOpen(
        agent.empty() ? L"gkms-localization/2.0" : agent.c_str(),
        WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME,
        WINHTTP_NO_PROXY_BYPASS,
        0
    );
    if (!rawSession) {
        errorOut = FormatWin32Error("WinHttpOpen failed", GetLastError());
        return false;
    }
    if (!handles.SetSession(rawSession)) {
        errorOut = "Request cancelled";
        return false;
    }

    HINTERNET sess = handles.GetSession();
    if (!sess) {
        errorOut = "Request cancelled";
        return false;
    }

    WinHttpSetTimeouts(
        sess,
        static_cast<int>(options.resolveTimeoutMs),
        static_cast<int>(options.connectTimeoutMs),
        static_cast<int>(options.sendTimeoutMs),
        static_cast<int>(options.receiveTimeoutMs)
    );

    // Block HTTPS -> HTTP downgrade redirects while keeping HTTPS -> HTTPS redirects allowed.
    DWORD redirectPolicy = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
    WinHttpSetOption(
        sess,
        WINHTTP_OPTION_REDIRECT_POLICY,
        &redirectPolicy,
        sizeof(redirectPolicy)
    );

    DWORD maxRedirects = options.maxRedirects;
    WinHttpSetOption(
        sess,
        WINHTTP_OPTION_MAX_HTTP_AUTOMATIC_REDIRECTS,
        &maxRedirects,
        sizeof(maxRedirects)
    );

    HINTERNET rawConnect = WinHttpConnect(sess, parsed.host.c_str(), parsed.port, 0);
    if (!rawConnect) {
        errorOut = stopToken.stop_requested()
            ? "Request cancelled"
            : FormatWin32Error("WinHttpConnect failed", GetLastError());
        return false;
    }
    if (!handles.SetConnect(rawConnect)) {
        errorOut = "Request cancelled";
        return false;
    }

    HINTERNET conn = handles.GetConnect();
    if (!conn) {
        errorOut = "Request cancelled";
        return false;
    }

    const DWORD flags = parsed.secure ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET rawRequest = WinHttpOpenRequest(
        conn,
        L"GET",
        parsed.path.c_str(),
        nullptr,
        WINHTTP_NO_REFERER,
        WINHTTP_DEFAULT_ACCEPT_TYPES,
        flags
    );
    if (!rawRequest) {
        errorOut = stopToken.stop_requested()
            ? "Request cancelled"
            : FormatWin32Error("WinHttpOpenRequest failed", GetLastError());
        return false;
    }
    if (!handles.SetRequest(rawRequest)) {
        errorOut = "Request cancelled";
        return false;
    }

    HINTERNET req = handles.GetRequest();
    if (!req) {
        errorOut = "Request cancelled";
        return false;
    }

    // Disable automatic decompression so Content-Length matches the received byte stream.
    DWORD decodeFlags = 0;
    WinHttpSetOption(req, WINHTTP_OPTION_DECOMPRESSION, &decodeFlags, sizeof(decodeFlags));

    if (!WinHttpSendRequest(
            req,
            WINHTTP_NO_ADDITIONAL_HEADERS,
            0,
            WINHTTP_NO_REQUEST_DATA,
            0,
            0,
            0
        )) {
        errorOut = stopToken.stop_requested()
            ? "Request cancelled"
            : FormatWin32Error("WinHttpSendRequest failed", GetLastError());
        return false;
    }

    if (!WinHttpReceiveResponse(req, nullptr)) {
        errorOut = stopToken.stop_requested()
            ? "Request cancelled"
            : FormatWin32Error("WinHttpReceiveResponse failed", GetLastError());
        return false;
    }

    if (const std::string statusErr = QueryStatusCode(req, statusCodeOut); !statusErr.empty()) {
        errorOut = stopToken.stop_requested() ? "Request cancelled" : statusErr;
        return false;
    }

    QueryContentLength(req, contentLengthOut, hasContentLengthOut);
    return true;
}

template <typename SinkFn>
bool StreamBody(
    CancelableWinHttpHandles& handles,
    uint64_t maxBytes,
    uint64_t expectedLength,
    bool hasExpectedLength,
    std::stop_token stopToken,
    const ProgressCallback& onProgress,
    const SinkFn& sink,
    uint64_t& totalReadOut,
    std::string& errorOut
) {
    totalReadOut = 0;
    if (hasExpectedLength && expectedLength > maxBytes) {
        errorOut = std::format("Response Content-Length ({}) exceeds limit ({})", expectedLength, maxBytes);
        return false;
    }

    const uint64_t reportedTotal = hasExpectedLength ? expectedLength : 0;
    if (onProgress) {
        onProgress(0, reportedTotal);
    }

    std::vector<char> buffer(kChunkSize);
    for (;;) {
        if (stopToken.stop_requested()) {
            errorOut = "Download cancelled";
            return false;
        }
        HINTERNET request = handles.GetRequest();
        if (!request) {
            errorOut = "Download cancelled";
            return false;
        }

        DWORD available = 0;
        if (!WinHttpQueryDataAvailable(request, &available)) {
            errorOut = stopToken.stop_requested()
                ? "Download cancelled"
                : FormatWin32Error("WinHttpQueryDataAvailable failed", GetLastError());
            return false;
        }
        if (available == 0) {
            break;
        }

        request = handles.GetRequest();
        if (!request || stopToken.stop_requested()) {
            errorOut = "Download cancelled";
            return false;
        }
        const DWORD toRead = static_cast<DWORD>(std::min<uint64_t>(available, buffer.size()));
        DWORD bytesRead = 0;
        if (!WinHttpReadData(request, buffer.data(), toRead, &bytesRead)) {
            errorOut = stopToken.stop_requested()
                ? "Download cancelled"
                : FormatWin32Error("WinHttpReadData failed", GetLastError());
            return false;
        }
        if (bytesRead == 0) {
            break;
        }

        if (bytesRead > maxBytes - totalReadOut) {
            errorOut = std::format("Response body exceeds limit ({} bytes)", maxBytes);
            return false;
        }
        if (!sink(buffer.data(), static_cast<size_t>(bytesRead), errorOut)) {
            return false;
        }

        totalReadOut += bytesRead;
        if (onProgress) {
            onProgress(totalReadOut, reportedTotal);
        }
    }

    if (hasExpectedLength && totalReadOut != expectedLength) {
        errorOut = std::format(
            "Incomplete download: received {} bytes, expected Content-Length {}",
            totalReadOut,
            expectedLength
        );
        return false;
    }

    return true;
}

} // namespace

HttpTextResult FetchText(
    std::string_view url,
    const HttpOptions& options,
    std::stop_token stopToken
) {
    HttpTextResult result;
    if (stopToken.stop_requested()) {
        result.error = "Request cancelled";
        return result;
    }

    CancelableWinHttpHandles handles;
    std::stop_callback stopCallback(stopToken, [&handles]() noexcept { handles.Cancel(); });
    uint64_t contentLength = 0;
    bool hasContentLength = false;

    if (!OpenAndSendRequest(
            options,
            url,
            stopToken,
            handles,
            result.statusCode,
            contentLength,
            hasContentLength,
            result.error
        )) {
        return result;
    }

    if (result.statusCode < 200 || result.statusCode >= 300) {
        result.error = std::format("HTTP status {}", result.statusCode);
        return result;
    }

    const uint64_t maxBytes = std::min<uint64_t>(options.maxBytes, kDefaultTextMaxBytes);
    uint64_t totalRead = 0;
    const bool ok = StreamBody(
        handles,
        maxBytes,
        contentLength,
        hasContentLength,
        stopToken,
        {},
        [&result](const char* data, size_t size, std::string&) {
            result.body.append(data, size);
            return true;
        },
        totalRead,
        result.error
    );
    if (!ok) {
        result.body.clear();
        return result;
    }

    result.ok = true;
    return result;
}

HttpFileResult DownloadFile(
    std::string_view url,
    const std::filesystem::path& outputPath,
    const HttpOptions& options,
    std::stop_token stopToken,
    const ProgressCallback& onProgress
) {
    HttpFileResult result;
    if (stopToken.stop_requested()) {
        result.error = "Download cancelled";
        return result;
    }

    std::error_code ec;
    if (const auto parent = outputPath.parent_path(); !parent.empty()) {
        std::filesystem::create_directories(parent, ec);
        if (ec) {
            result.error = std::format("Failed to create download directory: {}", ec.message());
            return result;
        }
    }

    CancelableWinHttpHandles handles;
    std::stop_callback stopCallback(stopToken, [&handles]() noexcept { handles.Cancel(); });
    if (!OpenAndSendRequest(
            options,
            url,
            stopToken,
            handles,
            result.statusCode,
            result.contentLength,
            result.hasContentLength,
            result.error
        )) {
        return result;
    }

    if (result.statusCode < 200 || result.statusCode >= 300) {
        result.error = std::format("HTTP status {}", result.statusCode);
        return result;
    }

    std::ofstream out(outputPath, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        result.error = "Failed to open output file for writing";
        return result;
    }

    const bool ok = StreamBody(
        handles,
        options.maxBytes,
        result.contentLength,
        result.hasContentLength,
        stopToken,
        onProgress,
        [&out](const char* data, size_t size, std::string& error) {
            out.write(data, static_cast<std::streamsize>(size));
            if (!out) {
                error = "Failed to write downloaded chunk to disk";
                return false;
            }
            return true;
        },
        result.bytesWritten,
        result.error
    );

    out.flush();
    const bool flushOk = static_cast<bool>(out);
    out.close();

    if (!ok || !flushOk) {
        if (!flushOk && result.error.empty()) {
            result.error = "Failed to flush downloaded file to disk";
        }
        std::filesystem::remove(outputPath, ec);
        return result;
    }

    result.ok = true;
    return result;
}

} // namespace GkmLocalization::Data::Http
