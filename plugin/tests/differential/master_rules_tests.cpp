#include "mirror/engine/master_local_rules.hpp"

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

    void CompareTables(const GakumasLocal::MasterLocal::TableLocalData& a,
                       const GakumasLocal::MasterLocal::TableLocalData& b) {
        Require(a.itemRule.mainPrimaryKey == b.itemRule.mainPrimaryKey, "mainPrimaryKey mismatch");
        Require(a.itemRule.mainLocalKey == b.itemRule.mainLocalKey, "mainLocalKey mismatch");
        Require(a.itemRule.subPrimaryKey == b.itemRule.subPrimaryKey, "subPrimaryKey mismatch");
        Require(a.itemRule.subLocalKey == b.itemRule.subLocalKey, "subLocalKey mismatch");
        Require(a.mainKeyType == b.mainKeyType, "mainKeyType mismatch");
        Require(a.subKeyType == b.subKeyType, "subKeyType mismatch");
        Require(a.transData.size() == b.transData.size(), "transData size mismatch");
        for (const auto& [k, v] : a.transData) {
            const auto it = b.transData.find(k);
            Require(it != b.transData.end() && it->second == v, "transData value mismatch");
        }
        Require(a.transStrListData == b.transStrListData, "transStrListData mismatch");
    }
}

int main() {
    namespace fs = std::filesystem;
    using namespace GakumasLocal::MasterLocal;
    const auto tempRoot = fs::temp_directory_path() / "gkm_master_rules_test";
    std::error_code ec;
    fs::remove_all(tempRoot, ec);
    const auto masterDir = tempRoot / "masterTrans";

    // Build a >300 row table so the 256-row streaming batch flush is exercised.
    nlohmann::json bigTable;
    bigTable["rules"]["primaryKeys"] = nlohmann::json::array({"id", "upgradeCount"});
    auto& data = bigTable["data"] = nlohmann::json::array();
    // Row 0 defines all localizable field types (upstream BuildObjectItemLocalRule stops at the
    // first row yielding any local key).
    data.push_back({
        {"id", "card_0"},
        {"upgradeCount", 0},
        {"name", "卡牌0"},
        {"tags", nlohmann::json::array({"标签0"})},
        {"produceDescriptions", nlohmann::json::array({
            {{"text", "效果0"}},
            {{"text", "追加0"}}
        })}
    });
    for (int i = 1; i <= 300; ++i) {
        data.push_back({
            {"id", "card_" + std::to_string(i)},
            {"upgradeCount", i % 2},
            {"name", "卡牌" + std::to_string(i)},
            {"tags", nlohmann::json::array({"标签A", "标签B"})},
            {"produceDescriptions", nlohmann::json::array({
                {{"text", "效果" + std::to_string(i)}},
                {{"text", "追加" + std::to_string(i)}}
            })}
        });
    }
    const auto bigPath = masterDir / "ProduceCard.json";
    WriteText(bigPath, bigTable.dump());

    // Compare streaming batch=true vs full-doc batch=false directly.
    {
        GakumasLocal::MappedInput input(bigPath);
        Require(input.size() > 0, "MappedInput empty");
        TableLocalData batched, full;
        Require(LoadTable(input, batched, true), "batch load failed");
        Require(LoadTable(input, full, false), "full load failed");
        CompareTables(batched, full);
    }

    // Late "rules" key forces fallback to full-doc parse cleanly.
    const auto lateRulesPath = masterDir / "LateRules.json";
    WriteText(lateRulesPath, R"({
        "data": [{"id": "r1", "title": "标题1"}],
        "rules": {"primaryKeys": ["id"]}
    })");
    {
        GakumasLocal::MappedInput input(lateRulesPath);
        TableLocalData batched, full;
        Require(LoadTable(input, batched, true), "late rules batch fallback failed");
        Require(LoadTable(input, full, false), "late rules full failed");
        CompareTables(batched, full);
    }

    // Full Dictionary::Load + zero-alloc IsTranslated + Publish stability.
    Dictionary dict;
    Require(dict.Load(masterDir, true), "Dictionary::Load failed");
    Require(dict.TableCount() == 2, "expected 2 master tables");
    Require(dict.IsTranslated(std::string_view("卡牌150")), "IsTranslated string_view miss");
    Require(dict.IsTranslated(std::string_view("效果300")), "IsTranslated sub-array miss");
    Require(dict.IsTranslated(std::string_view("标签A")), "IsTranslated string list miss");
    Require(!dict.IsTranslated(std::string_view("不存在的文本")), "IsTranslated false positive");

    const auto snap = dict.GetSnapshot();
    const auto& cardTable = snap->tables.at("ProduceCard");
    Require(dict.GetTransString("card_42|0|name", cardTable) == "卡牌42", "GetTransString mismatch");
    Require(dict.GetTransString("card_42|0|produceDescriptions|[1]|text", cardTable) == "追加42",
            "GetTransString sub-object mismatch");
    const auto tags = dict.GetTransArrayString("card_42|0|tags", cardTable);
    Require(tags.size() == 2 && tags[0] == "标签A" && tags[1] == "标签B", "GetTransArrayString mismatch");

    // Missing nested keys in object / array-of-objects rows must not crash.
    const auto sparsePath = masterDir / "SparseNested.json";
    WriteText(sparsePath, R"({
        "rules": {"primaryKeys": ["id"]},
        "data": [
            {"id": "k1", "meta": {"title": "标题1", "tags": ["t1"]}, "items": [{"text": "项1", "labels": ["l1"]}]},
            {"id": "k2", "meta": {"title": "标题2"}, "items": [{}, {"text": "项2"}]}
        ]
    })");
    {
        GakumasLocal::MappedInput input(sparsePath);
        TableLocalData sparse;
        Require(LoadTable(input, sparse, true), "sparse nested load failed");
        Require(sparse.transData.at("k2|meta|title") == "标题2", "sparse nested object key mismatch");
        Require(sparse.transData.at("k2|items|[1]|text") == "项2", "sparse nested array key mismatch");
        Require(!sparse.transData.contains("k2|items|[0]|text"), "missing key should be skipped");
    }

    fs::remove_all(tempRoot, ec);
    std::cout << "PASS master_rules_tests\n";
    return 0;
}
