#include "mirror/engine/description_order.hpp"
#include "mirror/engine/description_phrases.hpp"
#include "mirror/engine/local.hpp"
#include "mirror/engine/master_local_rules.hpp"
#include "mirror/engine/text_spacing.hpp"
#include "mirror/engine/voice_bubble_layout.hpp"
#include "mirror/engine/voice_subtitle.hpp"

// Pre-include standard/third-party headers before remapping upstream namespace
// so unmodified upstream-v365 headers compile cleanly in the same TU.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <map>
#include <nlohmann/json.hpp>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#pragma warning(push, 0)
#define GakumasLocal UpstreamGakumasLocal
#include "TextSpacing.hpp"
#include "DescriptionOrder.hpp"
#include "DescriptionPhrases.hpp"
#include "VoiceSubtitle.hpp"
#include "VoiceBubbleLayout.hpp"
#undef GakumasLocal
#pragma warning(pop)

namespace mirror = GakumasLocal;
namespace upstream = UpstreamGakumasLocal;
namespace fs = std::filesystem;

namespace {
    void Require(bool ok, const char* msg) {
        if (!ok) throw std::runtime_error(msg);
    }

    int EnumValue(const char* type, const char* field) {
        static std::map<std::string, int> values;
        if (!*field || std::string_view(field) == "Unknown") return 0;
        const auto key = std::string(type) + "." + field;
        return values.emplace(key, static_cast<int>(values.size()) + 1).first->second;
    }

    mirror::DescriptionOrder::Segment ToMirrorSeg(const upstream::DescriptionOrder::Segment& s) {
        mirror::DescriptionOrder::Segment out;
        out.kind = s.kind == upstream::DescriptionOrder::Kind::Plain
            ? mirror::DescriptionOrder::Kind::Plain
            : mirror::DescriptionOrder::Kind::Other;
        out.text = s.text;
        out.editable = s.editable;
        out.type = s.type;
        out.effect = s.effect;
        out.exam = s.exam;
        out.category = s.category;
        out.position = s.position;
        out.step = s.step;
        out.target = s.target;
        return out;
    }

    int ComparePlans(const upstream::DescriptionOrder::Plan& u,
                     const mirror::DescriptionOrder::Plan& m) {
        if (static_cast<int>(u.rule) != static_cast<int>(m.rule)) return 1;
        if (u.names != m.names) return 1;
        if (u.output.size() != m.output.size()) return 1;
        for (size_t i = 0; i < u.output.size(); ++i) {
            if (u.output[i].source != m.output[i].source) return 1;
            if (u.output[i].replacement != m.output[i].replacement) return 1;
            if (u.output[i].inserted != m.output[i].inserted) return 1;
        }
        return 0;
    }

    int CheckTextSpacingDifferential() {
        int mismatches = 0;
        const std::vector<std::u32string> samples = {
            U"", U"任务", U"活動經費", U"挑战中の偶像", U"100/200",
            U"<color=#fff>第2天</color>", U"<link=\"活动\">OK</link>",
            U"お仕事", U"テスト", U"한국어", U"\U00020000"
        };
        for (const auto& s : samples) {
            std::vector<upstream::TextSpacing::Element> ue;
            std::vector<mirror::TextSpacing::Element> me;
            for (auto c : s) {
                ue.push_back({0, c, 0, 1});
                me.push_back({0, c, 0, 1});
            }
            for (int roleIdx = 0; roleIdx < 3; ++roleIdx) {
                const auto uRole = static_cast<upstream::TextSpacing::Role>(roleIdx);
                const auto mRole = static_cast<mirror::TextSpacing::Role>(roleIdx);
                for (bool outlined : {false, true}) {
                    for (bool translated : {false, true}) {
                        const float uv = upstream::TextSpacing::Resolve(
                            uRole, 3.0f, ue.data(), ue.size(),
                            [=] { return outlined; }, [=] { return translated; });
                        const float mv = mirror::TextSpacing::Resolve(
                            mRole, 3.0f, me.data(), me.size(),
                            [=] { return outlined; }, [=] { return translated; });
                        if (uv != mv) ++mismatches;
                    }
                }
            }
        }
        return mismatches;
    }

    int CheckVoiceLayoutDifferential() {
        int mismatches = 0;
        const std::vector<std::string_view> presenters = {
            "HomeTopScreenPresenter", "IdolDearnessTopScreenPresenter",
            "CostumeSelectScreenPresenter", "ScheduleScreenPresenter",
            "DailyLoginBonusScreenPresenter", "EventSimpleLoginBonusScreenPresenter",
            "EventSpecialLoginBonusScreenPresenter", "WorkSelectScreenPresenter"
        };
        const std::vector<std::string_view> cues = {
            "sud_vo_system_dear_amao_021-01",
            "sud_vo_system_amao_home_touch-02",
            "sud_vo_system_amao-casl-0000_01",
            "sud_vo_system_cidol-amao-1-000_home_cmmn-01",
            "sud_vo_system_cidol-amao-3-000_produce_schedule-01",
            "sud_vo_system_nasr_login_total-09",
            "sud_vo_general_part_hmsz_033",
            "sud_vo_adv_dear_001",
            "sud_se_click"
        };
        for (auto p : presenters) {
            const auto up = upstream::VoiceSubtitle::Layout::Identify(p);
            const auto mp = mirror::VoiceSubtitle::Layout::Identify(p);
            if (static_cast<int>(up) != static_cast<int>(mp)) ++mismatches;
            for (auto c : cues) {
                if (upstream::VoiceSubtitle::IsVoice(c) != mirror::VoiceSubtitle::IsVoice(c)) ++mismatches;
                if (upstream::VoiceSubtitle::Layout::Matches(up, c) !=
                    mirror::VoiceSubtitle::Layout::Matches(mp, c)) {
                    ++mismatches;
                }
            }
        }
        const upstream::VoiceSubtitle::Layout::Rect ua{0, -1000, 720, 1000}, u1{200, -850, 260, 80}, u2{20, -960, 240, 60}, u3{350, -700, 160, 50};
        const mirror::VoiceSubtitle::Layout::Rect ma{0, -1000, 720, 1000}, m1{200, -850, 260, 80}, m2{20, -960, 240, 60}, m3{350, -700, 160, 50};
        auto checkAnchor = [&](const auto& u, const auto& m) {
            if (u.x != m.x || u.y != m.y || u.pivotX != m.pivotX || u.pivotY != m.pivotY || u.limit != m.limit) {
                ++mismatches;
            }
        };
        checkAnchor(upstream::VoiceSubtitle::Layout::Dearness(ua, u1, u2, -1000),
                    mirror::VoiceSubtitle::Layout::Dearness(ma, m1, m2, -1000));
        checkAnchor(upstream::VoiceSubtitle::Layout::Costume(ua, u1, u2, u3, -1000),
                    mirror::VoiceSubtitle::Layout::Costume(ma, m1, m2, m3, -1000));
        checkAnchor(upstream::VoiceSubtitle::Layout::Schedule(ua, u1, u2, u3, 8.f),
                    mirror::VoiceSubtitle::Layout::Schedule(ma, m1, m2, m3, 8.f));
        checkAnchor(upstream::VoiceSubtitle::Layout::Login(ua, u3, u1),
                    mirror::VoiceSubtitle::Layout::Login(ma, m3, m1));
        return mismatches;
    }

    int CheckRealDataParity(const fs::path& localFiles) {
        using Clock = std::chrono::steady_clock;
        int mismatches = 0;

        // 1. Dictionary load & sample lookups
        {
            const auto t0 = Clock::now();
            mirror::Local::TextDictionary dict;
            Require(dict.LoadFromLocalFiles(localFiles), "real-data TextDictionary load failed");
            const auto snap = dict.GetSnapshot();
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count();
            std::cout << "  [real] TextDictionary: i18n=" << snap->i18nData.size()
                      << " generic=" << snap->genericText.size()
                      << " split=" << snap->genericSplitText.size()
                      << " fmt=" << snap->genericFmtText.size()
                      << " translated=" << snap->translatedText.size()
                      << " (" << ms << " ms)\n";
        }

        // 2. Master tables: batch=true vs batch=false exact equality on EVERY real table
        const auto masterDir = localFiles / "masterTrans";
        if (fs::is_directory(masterDir)) {
            const auto t0 = Clock::now();
            size_t tableCount = 0;
            size_t keyCount = 0;
            for (const auto& entry : fs::directory_iterator(masterDir)) {
                if (!entry.is_regular_file() || entry.path().extension() != ".json") continue;
                mirror::MappedInput input(entry.path());
                if (input.size() == 0) continue;
                mirror::MasterLocal::TableLocalData batched, full;
                const bool okBatch = mirror::MasterLocal::LoadTable(input, batched, true);
                const bool okFull = mirror::MasterLocal::LoadTable(input, full, false);
                if (okBatch != okFull) {
                    ++mismatches;
                    continue;
                }
                if (!okBatch) continue;
                if (batched.itemRule.mainPrimaryKey != full.itemRule.mainPrimaryKey ||
                    batched.itemRule.mainLocalKey != full.itemRule.mainLocalKey ||
                    batched.itemRule.subPrimaryKey != full.itemRule.subPrimaryKey ||
                    batched.itemRule.subLocalKey != full.itemRule.subLocalKey ||
                    batched.mainKeyType != full.mainKeyType ||
                    batched.subKeyType != full.subKeyType ||
                    batched.transData.size() != full.transData.size() ||
                    batched.transStrListData != full.transStrListData) {
                    std::cerr << "  MISMATCH master table: " << entry.path().filename().string() << '\n';
                    ++mismatches;
                } else {
                    for (const auto& [k, v] : batched.transData) {
                        const auto it = full.transData.find(k);
                        if (it == full.transData.end() || it->second != v) {
                            ++mismatches;
                            break;
                        }
                    }
                }
                ++tableCount;
                keyCount += batched.transData.size();
            }
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count();
            std::cout << "  [real] MasterTrans: tables=" << tableCount
                      << " keys=" << keyCount
                      << " mismatches=" << mismatches
                      << " (" << ms << " ms)\n";
        }

        // 3. DescriptionOrder real rules: upstream vs mirror EXACT parity on every compiled recipe
        const auto descPath = localFiles / "descriptionOrder.json";
        if (fs::is_regular_file(descPath)) {
            const auto t0 = Clock::now();
            std::ifstream in(descPath, std::ios::binary);
            const auto cfg = nlohmann::json::parse(in);
            const auto& rules = cfg.at("rules");
            const bool sourceRequired = cfg.value("sourceRequired", false);

            upstream::DescriptionOrder::Phrases up;
            mirror::DescriptionOrder::Phrases mp;
            int upErr = 0, mpErr = 0;
            up.Load(rules, EnumValue, [&](const auto&, const char*) { ++upErr; }, sourceRequired);
            mp.Load(rules, EnumValue, [&](const auto&, const char*) { ++mpErr; }, sourceRequired);

            if (up.count != mp.count || up.definitions.size() != mp.definitions.size() ||
                up.owners != mp.owners || upErr != mpErr) {
                ++mismatches;
            }
            size_t reordered = 0;
            for (const auto& [owner, slots] : up.bySource) {
                for (const auto& [start, idx] : slots) {
                    if (idx == upstream::DescriptionOrder::Phrases::ambiguous) continue;
                    const auto& recipe = up.definitions.at(idx);
                    std::vector<upstream::DescriptionOrder::Segment> uSegs = recipe.before;
                    uSegs.insert(uSegs.end(), recipe.match.begin(), recipe.match.end());
                    uSegs.insert(uSegs.end(), recipe.after.begin(), recipe.after.end());

                    std::vector<mirror::DescriptionOrder::Segment> mSegs;
                    mSegs.reserve(uSegs.size());
                    for (const auto& s : uSegs) mSegs.push_back(ToMirrorSeg(s));

                    std::vector<upstream::DescriptionOrder::Source> uSrc(uSegs.size());
                    std::vector<mirror::DescriptionOrder::Source> mSrc(mSegs.size());
                    for (size_t k = 0; k < recipe.match.size(); ++k) {
                        uSrc[recipe.before.size() + k] = {owner, start + k};
                        mSrc[recipe.before.size() + k] = {owner, start + k};
                    }
                    const auto uPlan = up.Reorder(uSegs, uSrc);
                    const auto mPlan = mp.Reorder(mSegs, mSrc);
                    mismatches += ComparePlans(uPlan, mPlan);
                    ++reordered;
                }
            }
            for (const auto& [type, list] : up.byType) {
                (void)type;
                for (const auto& recipe : list) {
                    std::vector<upstream::DescriptionOrder::Segment> uSegs = recipe.before;
                    uSegs.insert(uSegs.end(), recipe.match.begin(), recipe.match.end());
                    uSegs.insert(uSegs.end(), recipe.after.begin(), recipe.after.end());
                    std::vector<mirror::DescriptionOrder::Segment> mSegs;
                    mSegs.reserve(uSegs.size());
                    for (const auto& s : uSegs) mSegs.push_back(ToMirrorSeg(s));
                    mismatches += ComparePlans(up.Reorder(uSegs), mp.Reorder(mSegs));
                    ++reordered;
                }
            }
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count();
            std::cout << "  [real] DescriptionOrder: rules=" << mp.count
                      << " defs=" << mp.definitions.size()
                      << " owners=" << mp.owners.size()
                      << " reordered=" << reordered
                      << " errors=" << mpErr
                      << " (" << ms << " ms)\n";
        }

        // 4. Voice subtitle catalog parity
        const auto voicePath = localFiles / "genericTrans" / "genericTrans" / "lyrics" / "home_voice_subtitles.json";
        if (fs::is_regular_file(voicePath)) {
            const auto t0 = Clock::now();
            std::ifstream in(voicePath, std::ios::binary);
            const auto cfg = nlohmann::json::parse(in);
            upstream::VoiceSubtitle::Catalog up;
            mirror::VoiceSubtitle::Catalog mp;
            up.Load(cfg);
            mp.Load(cfg);
            if (up.showCueWhenMissing != mp.showCueWhenMissing || up.lines.size() != mp.lines.size()) {
                ++mismatches;
            }
            for (const auto& [cue, text] : up.lines) {
                (void)text;
                if (up.Lookup(cue) != mp.Lookup(cue)) ++mismatches;
            }
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count();
            std::cout << "  [real] VoiceSubtitle: lines=" << mp.lines.size() << " (" << ms << " ms)\n";
        }

        // 5. ResourceIndex scan
        {
            const auto t0 = Clock::now();
            mirror::Local::ResourceIndex resIndex;
            const size_t count = resIndex.Build(localFiles);
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count();
            Require(!resIndex.Contains("__nonexistent_adv_key__"), "ResourceIndex false positive");
            std::cout << "  [real] ResourceIndex: files=" << count << " (" << ms << " ms)\n";
        }

        return mismatches;
    }
}

int main() try {
    int mismatches = 0;
    mismatches += CheckTextSpacingDifferential();
    mismatches += CheckVoiceLayoutDifferential();
    Require(mismatches == 0, "synthetic differential mismatch detected");

    const fs::path realLocalFiles = R"(C:\Users\luokeke\Saved Games\gakumas\gakumas-local\local-files)";
    std::error_code ec;
    if (fs::is_directory(realLocalFiles, ec) && !ec) {
        mismatches += CheckRealDataParity(realLocalFiles);
        Require(mismatches == 0, "real-data parity mismatch detected");
    } else {
        std::cout << "  [real] skipped (local-files directory not present)\n";
    }

    std::cout << "PASS upstream_differential_tests mismatches=" << mismatches << '\n';
    return 0;
} catch (const std::exception& e) {
    std::cerr << "FAIL: " << e.what() << '\n';
    return 1;
}
