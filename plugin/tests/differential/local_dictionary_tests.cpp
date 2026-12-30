#include "mirror/engine/local.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

namespace {
    void Require(bool ok, const char* msg) {
        if (!ok) {
            std::cerr << "FAIL: " << msg << '\n';
            std::exit(1);
        }
    }

    void WriteText(const std::filesystem::path& path, const std::string& content) {
        std::filesystem::create_directories(path.parent_path());
        std::ofstream out(path, std::ios::binary);
        out << content;
    }

    bool ExternalPredicate(std::string_view text) {
        return text == "MASTER_ALREADY_TRANSLATED";
    }
}

int main() {
    namespace fs = std::filesystem;
    const auto tempRoot = fs::temp_directory_path() / "gkm_local_dict_test";
    std::error_code ec;
    fs::remove_all(tempRoot, ec);
    const auto localFiles = tempRoot / "local-files";

    WriteText(localFiles / "localization.json", R"({
        "ui.ok": "确定",
        "ui.cancel": "取消"
    })");
    WriteText(localFiles / "generic.json", R"({
        "アピール": "表现",
        "[__split__]体力を": "[__split__]体力",
        "スコア<color=#ff0>10</color>増加": "分数<color=#ff0>10</color>增加"
    })");
    // generic.split.json clears previous split entries (upstream quirk).
    WriteText(localFiles / "generic.split.json", R"({
        "[__split__]回復": "[__split__]回复",
        "やる気": "干劲"
    })");
    // Inside genericTrans/: *.split.json loads into BOTH genericSplitText AND genericText (upstream quirk).
    WriteText(localFiles / "genericTrans" / "sub" / "extra.split.json", R"({
        "好印象": "好印象_ZH",
        "[__split__]集中": "[__split__]集中_ZH"
    })");
    WriteText(localFiles / "genericTrans" / "sub" / "template.fmt.json", R"({
        "体力{0}回復": "恢复{0}体力"
    })");
    // Must be skipped during genericTrans scan!
    WriteText(localFiles / "genericTrans" / "lyrics" / "home_voice_subtitles.json", R"({
        "SHOULD_SKIP": "MUST_NOT_APPEAR"
    })");
    WriteText(localFiles / "genericTrans" / "pCardTypes.json", R"({
        "i_card-test-1-000": "常"
    })");
    WriteText(localFiles / "resource" / "adv" / "Scene01.txt", "hello adv");

    GakumasLocal::Local::TextDictionary dict;
    dict.SetExternalTranslatedPredicate(&ExternalPredicate);
    Require(dict.Load(tempRoot), "dictionary Load failed");

    std::string out;
    // i18n lookup
    Require(dict.GetI18n("ui.ok", &out) && out == "确定", "i18n lookup mismatch");
    Require(!dict.GetI18n("ui.missing", &out), "missing i18n must return false");

    // home_voice_subtitles.json skipped
    Require(!dict.GetGenericText("SHOULD_SKIP", &out), "home_voice_subtitles.json was not skipped");
    // pCardTypes.json skipped
    Require(!dict.GetGenericText("i_card-test-1-000", &out), "pCardTypes.json was not skipped");

    // Step 1: exact match
    Require(dict.GetGenericText("アピール", &out) && out == "表现", "exact generic match failed");
    // Upstream quirk: *.split.json inside genericTrans/ also lands in genericText
    Require(dict.GetGenericText("好印象", &out) && out == "好印象_ZH", "genericTrans *.split.json quirk missing");

    // ProcessGenericTextLabels extracted prefix/suffix around pure-value tags
    Require(dict.GetGenericText("スコア", &out) && out == "分数", "ProcessGenericTextLabels prefix failed");
    Require(dict.GetGenericText("増加", &out) && out == "增加", "ProcessGenericTextLabels suffix failed");

    // Step 2: skip already-translated (internal & external predicate)
    Require(!dict.GetGenericText("表现", &out), "internal translated text must not re-translate");
    Require(!dict.GetGenericText("MASTER_ALREADY_TRANSLATED", &out), "external translated text must not re-translate");
    Require(dict.IsTranslated("MASTER_ALREADY_TRANSLATED"), "IsTranslated must consult external predicate");

    // Step 3: upgrade card '+' suffix match
    Require(dict.GetGenericText("アピール++", &out) && out == "表现++", "upgrade '+' match failed");

    // Step 4: fmt match
    Require(dict.GetGenericText("体力25回復", &out) && out == "恢复25体力", "fmt template match failed");

    // Step 5: split match (also confirms generic.split.json cleared earlier split entries from generic.json)
    Require(dict.GetGenericText("回復10%", &out) && out == "回复10%", "split match failed");
    Require(dict.GetGenericText("集中+3", &out) && out == "集中_ZH+3", "genericTrans split match failed");
    Require(!dict.GetGenericText("体力を5", &out), "generic.split.json must have cleared generic.json splits");

    // ResourceIndex checks (case-insensitive & slash normalization, traversal blocked)
    GakumasLocal::Local::ResourceIndex resIndex;
    Require(resIndex.Build(localFiles) == 1, "ResourceIndex count mismatch");
    Require(resIndex.Contains("ADV\\scene01.txt"), "ResourceIndex normalized hit failed");
    Require(!resIndex.Contains("adv/missing.txt"), "ResourceIndex miss failed");
    Require(!resIndex.Contains("../localization.json"), "ResourceIndex must block traversal");
    Require(!resIndex.Contains("adv/../../localization.json"), "ResourceIndex must block nested traversal");
    Require(!resIndex.Contains("/adv/Scene01.txt"), "ResourceIndex must reject leading '/'");
    Require(!resIndex.Contains("\\adv\\Scene01.txt"), "ResourceIndex must reject leading '\\'");
    Require(!resIndex.Contains("C:/adv/Scene01.txt"), "ResourceIndex must reject drive specifier");
    Require(!resIndex.ReadResourceText("/adv/Scene01.txt", &out), "ReadResourceText must reject leading '/'");
    Require(!resIndex.ReadResourceText("\\adv\\Scene01.txt", &out), "ReadResourceText must reject leading '\\'");
    Require(!resIndex.ReadResourceText("C:/adv/Scene01.txt", &out), "ReadResourceText must reject drive specifier");
    Require(!resIndex.ReadResourceText("../localization.json", &out), "ReadResourceText must block traversal");
    Require(resIndex.ReadResourceText("adv/Scene01.txt", &out) && out == "hello adv", "ReadResourceText failed");
    Require(!resIndex.ReadResourceText("adv/missing.txt", &out), "ReadResourceText miss failed");

    fs::remove_all(tempRoot, ec);
    std::cout << "PASS local_dictionary_tests\n";
    return 0;
}
