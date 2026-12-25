/**
 * @file version.cpp
 * @brief Dotted release version parser and comparator.
 *
 * Key Mechanisms:
 * - Zero-Padding Comparison: Compares missing trailing segments as 0 (e.g., 2.3 == 2.3.0).
 * - Prefix Tolerance: Strips ASCII whitespace and an optional leading 'v'/'V'.
 */

#include "shell/data/version.hpp"

#include "shell/host/text_util.hpp"

#include <algorithm>
#include <charconv>

namespace GkmLocalization::Data {

std::optional<DottedVersion> DottedVersion::Parse(std::string_view raw) {
    std::string_view text = TextUtil::TrimAscii(raw);
    if (text.empty()) {
        return std::nullopt;
    }
    if (text.front() == 'v' || text.front() == 'V') {
        text.remove_prefix(1);
    }
    if (text.empty()) {
        return std::nullopt;
    }

    DottedVersion result;
    size_t pos = 0;
    while (pos <= text.size()) {
        const size_t dot = text.find('.', pos);
        const std::string_view segment = (dot == std::string_view::npos)
            ? text.substr(pos)
            : text.substr(pos, dot - pos);
        if (segment.empty()) {
            return std::nullopt;
        }
        uint64_t value = 0;
        const auto [ptr, ec] = std::from_chars(segment.data(), segment.data() + segment.size(), value);
        if (ec != std::errc{} || ptr != segment.data() + segment.size()) {
            return std::nullopt;
        }
        result.parts.push_back(value);
        if (dot == std::string_view::npos) {
            break;
        }
        pos = dot + 1;
    }
    return result;
}

std::string DottedVersion::Normalize() const {
    std::string out;
    for (size_t i = 0; i < parts.size(); ++i) {
        if (i > 0) {
            out.push_back('.');
        }
        out.append(std::to_string(parts[i]));
    }
    return out;
}

std::strong_ordering DottedVersion::operator<=>(const DottedVersion& other) const noexcept {
    const size_t maxLen = std::max(parts.size(), other.parts.size());
    for (size_t i = 0; i < maxLen; ++i) {
        const uint64_t a = i < parts.size() ? parts[i] : 0;
        const uint64_t b = i < other.parts.size() ? other.parts[i] : 0;
        if (const auto cmp = a <=> b; cmp != std::strong_ordering::equal) {
            return cmp;
        }
    }
    return std::strong_ordering::equal;
}

bool DottedVersion::operator==(const DottedVersion& other) const noexcept {
    return (*this <=> other) == std::strong_ordering::equal;
}

std::optional<int> CompareVersions(std::string_view lhs, std::string_view rhs) {
    const auto a = DottedVersion::Parse(lhs);
    const auto b = DottedVersion::Parse(rhs);
    if (!a || !b) {
        return std::nullopt;
    }
    const auto cmp = *a <=> *b;
    if (cmp < 0) {
        return -1;
    }
    if (cmp > 0) {
        return 1;
    }
    return 0;
}

bool IsVersionNewer(std::string_view candidate, std::string_view current) {
    const auto cmp = CompareVersions(candidate, current);
    return cmp.has_value() && *cmp > 0;
}

} // namespace GkmLocalization::Data
