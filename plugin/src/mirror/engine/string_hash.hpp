#pragma once

#include <cstddef>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

// LOCAL PATCH: Transparent string hashing for zero-allocation std::string_view lookups.
namespace GakumasLocal {
    struct TransparentStringHash {
        using is_transparent = void;

        [[nodiscard]] std::size_t operator()(std::string_view value) const noexcept {
            return std::hash<std::string_view>{}(value);
        }

        [[nodiscard]] std::size_t operator()(const std::string& value) const noexcept {
            return std::hash<std::string_view>{}(value);
        }

        [[nodiscard]] std::size_t operator()(const char* value) const noexcept {
            return std::hash<std::string_view>{}(value);
        }
    };

    template <typename Value>
    using TextMap = std::unordered_map<std::string, Value, TransparentStringHash, std::equal_to<>>;

    using TextSet = std::unordered_set<std::string, TransparentStringHash, std::equal_to<>>;
}
