#include "string_parser.hpp"

#include <format>
#include <stdexcept>
#include <tuple>
#include <unordered_set>
#include <utility>
#include <windows.h>

namespace GakumasLocal::Misc {
    // LOCAL PATCH: Windows-only MultiByteToWideChar / WideCharToMultiByte replacing cpprest/codecvt.
    std::u16string ToUTF16(std::string_view str) {
        if (str.empty()) return {};
        const int needed = MultiByteToWideChar(
            CP_UTF8, 0, str.data(), static_cast<int>(str.size()), nullptr, 0);
        if (needed <= 0) return {};
        std::u16string result(static_cast<size_t>(needed), u'\0');
        MultiByteToWideChar(
            CP_UTF8, 0, str.data(), static_cast<int>(str.size()),
            reinterpret_cast<wchar_t*>(result.data()), needed);
        return result;
    }

    std::string ToUTF8(std::u16string_view str) {
        if (str.empty()) return {};
        const int needed = WideCharToMultiByte(
            CP_UTF8, 0, reinterpret_cast<const wchar_t*>(str.data()),
            static_cast<int>(str.size()), nullptr, 0, nullptr, nullptr);
        if (needed <= 0) return {};
        std::string result(static_cast<size_t>(needed), '\0');
        WideCharToMultiByte(
            CP_UTF8, 0, reinterpret_cast<const wchar_t*>(str.data()),
            static_cast<int>(str.size()), result.data(), needed, nullptr, nullptr);
        return result;
    }

    std::string ToUTF8(std::wstring_view str) {
        if (str.empty()) return {};
        const int needed = WideCharToMultiByte(
            CP_UTF8, 0, str.data(), static_cast<int>(str.size()),
            nullptr, 0, nullptr, nullptr);
        if (needed <= 0) return {};
        std::string result(static_cast<size_t>(needed), '\0');
        WideCharToMultiByte(
            CP_UTF8, 0, str.data(), static_cast<int>(str.size()),
            result.data(), needed, nullptr, nullptr);
        return result;
    }

    namespace StringFormat {
        namespace {
            // LOCAL PATCH: Replace fmt::format(fmt::runtime(...)) with C++23 std::vformat.
            template <typename... Args>
            std::string FormatWithArgs(std::string_view fmt, const Args&... args) {
                return std::vformat(fmt, std::make_format_args(args...));
            }

            template <std::size_t... Indices>
            std::string FormatIndexed(std::string_view fmt, const std::vector<std::string>& vec,
                                      std::index_sequence<Indices...>) {
                return FormatWithArgs(fmt, vec[Indices]...);
            }

            std::string DispatchFormat(const std::string& fmt, const std::vector<std::string>& vec) {
                switch (vec.size()) {
                    case 1: return FormatIndexed(fmt, vec, std::make_index_sequence<1>{});
                    case 2: return FormatIndexed(fmt, vec, std::make_index_sequence<2>{});
                    case 3: return FormatIndexed(fmt, vec, std::make_index_sequence<3>{});
                    case 4: return FormatIndexed(fmt, vec, std::make_index_sequence<4>{});
                    case 5: return FormatIndexed(fmt, vec, std::make_index_sequence<5>{});
                    case 6: return FormatIndexed(fmt, vec, std::make_index_sequence<6>{});
                    case 7: return FormatIndexed(fmt, vec, std::make_index_sequence<7>{});
                    case 8: return FormatIndexed(fmt, vec, std::make_index_sequence<8>{});
                    case 9: return FormatIndexed(fmt, vec, std::make_index_sequence<9>{});
                    case 10: return FormatIndexed(fmt, vec, std::make_index_sequence<10>{});
                    case 11: return FormatIndexed(fmt, vec, std::make_index_sequence<11>{});
                    case 12: return FormatIndexed(fmt, vec, std::make_index_sequence<12>{});
                    case 13: return FormatIndexed(fmt, vec, std::make_index_sequence<13>{});
                    case 14: return FormatIndexed(fmt, vec, std::make_index_sequence<14>{});
                    case 15: return FormatIndexed(fmt, vec, std::make_index_sequence<15>{});
                    case 16: return FormatIndexed(fmt, vec, std::make_index_sequence<16>{});
                    case 17: return FormatIndexed(fmt, vec, std::make_index_sequence<17>{});
                    case 18: return FormatIndexed(fmt, vec, std::make_index_sequence<18>{});
                    case 19: return FormatIndexed(fmt, vec, std::make_index_sequence<19>{});
                    case 20: return FormatIndexed(fmt, vec, std::make_index_sequence<20>{});
                    case 21: return FormatIndexed(fmt, vec, std::make_index_sequence<21>{});
                    case 22: return FormatIndexed(fmt, vec, std::make_index_sequence<22>{});
                    case 23: return FormatIndexed(fmt, vec, std::make_index_sequence<23>{});
                    case 24: return FormatIndexed(fmt, vec, std::make_index_sequence<24>{});
                    default: return fmt;
                }
            }
        }

        std::string stringFormatString(const std::string& fmt, const std::vector<std::string>& vec) {
            try {
                return DispatchFormat(fmt, vec);
            } catch (const std::exception&) {
                return fmt;
            }
        }

        std::vector<std::string> split(const std::string& str, char delimiter) {
            std::vector<std::string> result;
            std::string current;
            for (char c : str) {
                if (c == delimiter) {
                    if (!current.empty()) {
                        result.push_back(current);
                    }
                    current.clear();
                } else {
                    current += c;
                }
            }
            if (!current.empty()) {
                result.push_back(current);
            }
            return result;
        }

        std::pair<std::string, std::string> split_once(const std::string& str, const std::string& delimiter) {
            const size_t pos = str.find(delimiter);
            if (pos != std::string::npos) {
                return {str.substr(0, pos), str.substr(pos + delimiter.size())};
            }
            return {str, ""};
        }
    }
}

namespace StringParser {
    std::string ParseItems::ToFmtString() const {
        std::string ret;
        int currFlagIndex = 0;
        for (const auto& i : items) {
            if (i.type == ParseItemType::FLAG) {
                ret.push_back('{');
                ret.append(std::to_string(currFlagIndex));
                ret.push_back('}');
                currFlagIndex++;
            } else {
                ret.append(i.content);
            }
        }
        return ret;
    }

    std::vector<std::string> ParseItems::GetFlagValues() const {
        std::vector<std::string> ret{};
        for (const auto& i : items) {
            if (i.type == ParseItemType::FLAG) {
                ret.push_back(i.content);
            }
        }
        return ret;
    }

    ParseItems ParseItems::parse(std::string_view str, bool parseTags) {
        static const std::unordered_set<char16_t> splitFlags = {
            u'0', u'1', u'2', u'3', u'4', u'5',
            u'6', u'7', u'8', u'9', u'+', u'＋',
            u'-', u'－', u'%', u'％',
            u'.', u'×', u',', u'，'
        };

        ParseItems result;
        if (str.contains('{')) {
            result.isValid = false;
            return result;
        }
        const std::u16string origText = GakumasLocal::Misc::ToUTF16(str);
        bool isInTag = false;
        bool isInFlagSequence = false;
        std::u16string currentCacheText;

        for (char16_t currChar : origText) {
            if (parseTags && currChar == u'<') {
                if (!currentCacheText.empty()) {
                    result.items.push_back({
                        isInFlagSequence ? ParseItemType::FLAG : ParseItemType::TEXT,
                        GakumasLocal::Misc::ToUTF8(currentCacheText)
                    });
                    currentCacheText.clear();
                    isInFlagSequence = false;
                }
                isInTag = true;
                currentCacheText.push_back(currChar);
            } else if (parseTags && currChar == u'>') {
                isInTag = false;
                currentCacheText.push_back(currChar);
                result.items.push_back({
                    ParseItemType::FLAG,
                    GakumasLocal::Misc::ToUTF8(currentCacheText)
                });
                currentCacheText.clear();
            } else if (isInTag) {
                currentCacheText.push_back(currChar);
            } else if (splitFlags.contains(currChar)) {
                if (!isInFlagSequence && !currentCacheText.empty()) {
                    result.items.push_back({
                        ParseItemType::TEXT,
                        GakumasLocal::Misc::ToUTF8(currentCacheText)
                    });
                    currentCacheText.clear();
                }
                isInFlagSequence = true;
                currentCacheText.push_back(currChar);
            } else {
                if (isInFlagSequence && !currentCacheText.empty()) {
                    result.items.push_back({
                        ParseItemType::FLAG,
                        GakumasLocal::Misc::ToUTF8(currentCacheText)
                    });
                    currentCacheText.clear();
                    isInFlagSequence = false;
                }
                currentCacheText.push_back(currChar);
            }
        }

        if (!currentCacheText.empty()) {
            result.items.push_back({
                isInFlagSequence ? ParseItemType::FLAG : ParseItemType::TEXT,
                GakumasLocal::Misc::ToUTF8(currentCacheText)
            });
        }

        for (const auto& i : result.items) {
            if (i.type == ParseItemType::FLAG) {
                return result;
            }
        }
        result.isValid = false;
        return result;
    }

    std::string ParseItems::MergeText(const ParseItems& textTarget, const ParseItems& valueTarget) {
        if (!textTarget.isValid) return "";
        if (!valueTarget.isValid) return "";
        const auto fmtText = textTarget.ToFmtString();
        const auto values = valueTarget.GetFlagValues();
        return GakumasLocal::Misc::StringFormat::stringFormatString(fmtText, values);
    }

    std::string ParseItems::MergeText(const std::string& newStr) const {
        if (!isValid) return "";
        const auto values = GetFlagValues();
        return GakumasLocal::Misc::StringFormat::stringFormatString(newStr, values);
    }

    int ParseItems::GetFlagCount() const {
        int ret = 0;
        for (const auto& i : items) {
            if (i.type == ParseItemType::FLAG) {
                ret++;
            }
        }
        return ret;
    }
}
