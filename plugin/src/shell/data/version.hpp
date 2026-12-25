#pragma once

#include <compare>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace GkmLocalization::Data {

struct DottedVersion {
    std::vector<uint64_t> parts;

    [[nodiscard]] static std::optional<DottedVersion> Parse(std::string_view raw);
    [[nodiscard]] std::string Normalize() const;

    [[nodiscard]] std::strong_ordering operator<=>(const DottedVersion& other) const noexcept;
    [[nodiscard]] bool operator==(const DottedVersion& other) const noexcept;
};

// Compares dotted release versions (tolerant of leading 'v'/'V' and surrounding whitespace).
// Returns < 0 if lhs < rhs, 0 if equal, > 0 if lhs > rhs, or std::nullopt if either is invalid.
[[nodiscard]] std::optional<int> CompareVersions(std::string_view lhs, std::string_view rhs);

[[nodiscard]] bool IsVersionNewer(std::string_view candidate, std::string_view current);

} // namespace GkmLocalization::Data
