#pragma once

#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace GakumasLocal::Misc {
    std::u16string ToUTF16(std::string_view str);
    std::string ToUTF8(std::u16string_view str);
    std::string ToUTF8(std::wstring_view str);

    namespace StringFormat {
        std::string stringFormatString(const std::string& fmt, const std::vector<std::string>& vec);
        std::vector<std::string> split(const std::string& str, char delimiter);
        std::pair<std::string, std::string> split_once(const std::string& str, const std::string& delimiter);
    }
}

namespace StringParser {
    enum class ParseItemType {
        FLAG,
        TEXT
    };

    struct ParseItem {
        ParseItemType type;
        std::string content;
    };

    struct ParseItems {
        bool isValid = true;
        std::vector<ParseItem> items;

        [[nodiscard]] std::string ToFmtString() const;
        [[nodiscard]] std::vector<std::string> GetFlagValues() const;
        [[nodiscard]] std::string MergeText(const std::string& newStr) const;
        [[nodiscard]] int GetFlagCount() const;

        static ParseItems parse(std::string_view str, bool parseTags);
        static std::string MergeText(const ParseItems& textTarget, const ParseItems& valueTarget);
    };
}
