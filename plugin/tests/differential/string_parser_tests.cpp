#include "mirror/engine/string_parser.hpp"

#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

namespace {
    void Require(bool ok, const char* msg) {
        if (!ok) {
            std::cerr << "FAIL: " << msg << '\n';
            std::exit(1);
        }
    }
}

int main() {
    using namespace StringParser;
    using namespace GakumasLocal::Misc;

    // UTF-8 / UTF-16 roundtrip (BMP + non-BMP emoji + CJK).
    const std::string sample = "偶像大师学园 100% +20 <color=#ff0>测试</color> \xF0\x9F\x8E\xB5";
    const auto u16 = ToUTF16(sample);
    Require(ToUTF8(u16) == sample, "UTF-8/UTF-16 roundtrip mismatch");
    Require(ToUTF16("").empty() && ToUTF8(std::u16string_view{}).empty(), "empty UTF conversion");

    // Brace rejection (upstream quirk).
    const auto braced = ParseItems::parse("Value {0}", false);
    Require(!braced.isValid, "string containing '{' must be invalid");

    // Plain string without flags is invalid.
    const auto noFlags = ParseItems::parse("hello world", false);
    Require(!noFlags.isValid, "string without flags must be invalid");

    // Numeric / punctuation flag parsing without tags.
    const auto parsed = ParseItems::parse("スコア+120%を3回獲得", false);
    Require(parsed.isValid, "numeric string must be valid");
    Require(parsed.GetFlagCount() == 2, "expected 2 flags");
    Require(parsed.ToFmtString() == "スコア{0}を{1}回獲得", "ToFmtString mismatch");
    const auto flags = parsed.GetFlagValues();
    Require(flags.size() == 2 && flags[0] == "+120%" && flags[1] == "3", "flag values mismatch");
    Require(parsed.MergeText("获得{1}次得分{0}") == "获得3次得分+120%", "MergeText mismatch");

    // Tag parsing enabled.
    const auto tagged = ParseItems::parse("<color=#fff>体力</color>+10", true);
    Require(tagged.isValid && tagged.GetFlagCount() == 3, "tagged parse flag count mismatch");
    Require(tagged.ToFmtString() == "{0}体力{1}{2}", "tagged ToFmtString mismatch");

    // MergeText(textTarget, valueTarget)
    const auto textTarget = ParseItems::parse("A1B2", false);
    const auto valTarget = ParseItems::parse("X99Y42", false);
    Require(ParseItems::MergeText(textTarget, valTarget) == "A99B42", "static MergeText mismatch");

    // Malformed format string falls back to fmt string itself.
    Require(StringFormat::stringFormatString("bad {0} {5}", {"a"}) == "bad {0} {5}",
            "invalid format must fall back to fmt");
    // 0 args returns fmt unchanged (matches upstream switch).
    Require(StringFormat::stringFormatString("keep {0}", {}) == "keep {0}",
            "0-arg format must return fmt unchanged");
    // >24 args returns fmt unchanged (matches upstream switch).
    std::vector<std::string> tooMany(25, "x");
    Require(StringFormat::stringFormatString("too many {0}", tooMany) == "too many {0}",
            "25-arg format must return fmt unchanged");
    // 24 args works.
    std::vector<std::string> exact24;
    for (int i = 0; i < 24; ++i) exact24.push_back(std::to_string(i));
    Require(StringFormat::stringFormatString("{0}-{23}", exact24) == "0-23", "24-arg format mismatch");

    // split / split_once helpers.
    const auto parts = StringFormat::split("a,,b,c", ',');
    Require(parts.size() == 3 && parts[0] == "a" && parts[1] == "b" && parts[2] == "c", "split mismatch");
    const auto [lhs, rhs] = StringFormat::split_once("parent.child.leaf", ".");
    Require(lhs == "parent" && rhs == "child.leaf", "split_once mismatch");
    const auto [lhs2, rhs2] = StringFormat::split_once("nodot", ".");
    Require(lhs2 == "nodot" && rhs2.empty(), "split_once missing delim mismatch");

    std::cout << "PASS string_parser_tests\n";
    return 0;
}
