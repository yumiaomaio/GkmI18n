#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

namespace GkmLocalization::TextUtil {

std::wstring Utf8ToWide(std::string_view utf8);
std::string WideToUtf8(std::wstring_view wide);

constexpr char AsciiLowerChar(char ch) noexcept {
    if (ch >= 'A' && ch <= 'Z') {
        return static_cast<char>(ch - 'A' + 'a');
    }
    return ch;
}

inline std::string AsciiToLower(std::string_view input) {
    std::string out;
    out.reserve(input.size());
    for (const char ch : input) {
        out.push_back(AsciiLowerChar(ch));
    }
    return out;
}

constexpr bool IsAsciiWhitespace(char ch) noexcept {
    return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n';
}

constexpr std::string_view TrimAscii(std::string_view input) noexcept {
    size_t start = 0;
    while (start < input.size() && IsAsciiWhitespace(input[start])) {
        ++start;
    }
    size_t end = input.size();
    while (end > start && IsAsciiWhitespace(input[end - 1])) {
        --end;
    }
    return input.substr(start, end - start);
}

inline bool EqualsIgnoreCaseAscii(std::string_view lhs, std::string_view rhs) noexcept {
    if (lhs.size() != rhs.size()) {
        return false;
    }
    for (size_t i = 0; i < lhs.size(); ++i) {
        if (AsciiLowerChar(lhs[i]) != AsciiLowerChar(rhs[i])) {
            return false;
        }
    }
    return true;
}

struct TransparentStringHash {
    using is_transparent = void;

    [[nodiscard]] size_t operator()(std::string_view value) const noexcept {
        return std::hash<std::string_view>{}(value);
    }

    [[nodiscard]] size_t operator()(const std::string& value) const noexcept {
        return std::hash<std::string_view>{}(value);
    }

    [[nodiscard]] size_t operator()(const char* value) const noexcept {
        return std::hash<std::string_view>{}(value ? std::string_view{value} : std::string_view{});
    }
};

struct TransparentStringEqual {
    using is_transparent = void;

    [[nodiscard]] bool operator()(std::string_view lhs, std::string_view rhs) const noexcept {
        return lhs == rhs;
    }
};

} // namespace GkmLocalization::TextUtil
