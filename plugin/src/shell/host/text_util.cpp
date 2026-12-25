/**
 * @file text_util.cpp
 * @brief Windows UTF-8 / UTF-16 conversion helpers for the plugin shell.
 *
 * Key Mechanisms:
 * - MultiByteToWideChar / WideCharToMultiByte: Exact-size two-pass conversion without truncation.
 */

#include "shell/host/text_util.hpp"

#include <windows.h>

namespace GkmLocalization::TextUtil {

std::wstring Utf8ToWide(std::string_view utf8) {
    if (utf8.empty()) {
        return {};
    }
    const int needed = MultiByteToWideChar(
        CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0
    );
    if (needed <= 0) {
        return {};
    }
    std::wstring wide(static_cast<size_t>(needed), L'\0');
    const int written = MultiByteToWideChar(
        CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), wide.data(), needed
    );
    if (written <= 0) {
        return {};
    }
    wide.resize(static_cast<size_t>(written));
    return wide;
}

std::string WideToUtf8(std::wstring_view wide) {
    if (wide.empty()) {
        return {};
    }
    const int needed = WideCharToMultiByte(
        CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr
    );
    if (needed <= 0) {
        return {};
    }
    std::string utf8(static_cast<size_t>(needed), '\0');
    const int written = WideCharToMultiByte(
        CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), utf8.data(), needed, nullptr, nullptr
    );
    if (written <= 0) {
        return {};
    }
    utf8.resize(static_cast<size_t>(written));
    return utf8;
}

} // namespace GkmLocalization::TextUtil
