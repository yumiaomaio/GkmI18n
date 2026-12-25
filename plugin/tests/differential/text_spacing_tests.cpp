#include "mirror/engine/text_spacing.hpp"

#include <cmath>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

using namespace GakumasLocal::TextSpacing;

static std::vector<Element> Elements(const std::u32string& s) {
    std::vector<Element> result;
    result.reserve(s.size());
    for (auto c : s) result.push_back({0, c, 0, 1});
    return result;
}

int main() {
    int checks = 0;
    auto check = [&](bool ok) {
        if (!ok) {
            std::cerr << "Spacing check " << checks + 1 << " failed\n";
            std::exit(1);
        }
        ++checks;
    };
    auto untranslated = [] { return false; };
    StoryLabels stories;
    int engine1 = 0, engine2 = 0, body = 0, speaker = 0, ruby = 0, vertical = 0;
    stories.Start(&engine1, &body, &ruby, &speaker);
    stories.Start(&engine2, nullptr, &vertical, nullptr);
    check(stories.Get(&body) == Role::HorizontalBody);
    check(stories.Get(&ruby) == Role::RubyOrSpeaker);
    check(stories.Get(&speaker) == Role::RubyOrSpeaker);
    stories.Stop(&engine1);
    check(stories.Get(&body) == Role::Normal && stories.Get(&speaker) == Role::Normal);
    check(stories.Get(&vertical) == Role::RubyOrSpeaker);
    stories.Start(&engine2, &vertical, nullptr, nullptr);
    check(stories.Get(&vertical) == Role::HorizontalBody);
    stories.Stop(&engine2);
    check(stories.Get(&vertical) == Role::Normal);
    check(stories.Get(nullptr) == Role::Normal);

    auto mixed = Elements(U"挑战中の偶像");
    check(IsChinese(mixed.data(), mixed.size(), [] { return true; }));
    check(!IsChinese(mixed.data(), mixed.size(), untranslated));

    for (float before : {-10.f, 0.f, 4.f, 8.f, 18.f}) {
        for (bool outlined : {false, true}) {
            auto expect = [&](Role role, const std::u32string& s, float expected, int queries) {
                auto text = Elements(s);
                int calls = 0;
                auto result = Resolve(role, before, text.data(), text.size(),
                                      [&] { ++calls; return outlined; }, untranslated);
                check(result == expected && queries == calls);
            };
            for (auto s : {U"任务", U"活動經費", U"亲密度", U"工作", U"礼物", U"成就",
                           U"自定义", U"编成", U"活动兑换所", U"<color=#fff>第2天</color>",
                           U"P偶像", U"\U00020000"}) {
                expect(Role::Normal, s, outlined ? 8.f : 0.f, 1);
            }
            for (auto s : {U"", U"100/200", U"C+", U"<link=\"活动\">OK</link>",
                           U"お仕事", U"日本語です", U"テスト", U"アイドル学園", U"한국어"}) {
                expect(Role::Normal, s, before, 0);
            }
            expect(Role::HorizontalBody, U"剧情", 6.f, 0);
            expect(Role::RubyOrSpeaker, U"かな", 12.f, 0);
            expect(Role::RubyOrSpeaker, U"雨夜燕", 12.f, 0);
            float slot = before;
            for (int pass = 0; pass < 2; ++pass) {
                const float style = outlined ? 8.f : 0.f;
                {
                    ScopedSpacing outer(&slot, style);
                    check(slot == style);
                    {
                        ScopedSpacing inner(&slot, 6.f);
                        check(slot == 6.f);
                    }
                    check(slot == style);
                }
                check(slot == before);
            }
            {
                ScopedSpacing guard(&slot, 8.f);
                slot = 2.f;
            }
            check(slot == 2.f);
        }
    }

    auto text = Elements(U"123任务");
    check(!IsChinese(text.data(), 3, untranslated));
    text[2].unicode = 0;
    check(!IsChinese(text.data(), text.size(), untranslated));
    std::cout << "PASS text_spacing_tests checks=" << checks << '\n';
    return 0;
}
