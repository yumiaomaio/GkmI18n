#include "mirror/engine/voice_bubble_layout.hpp"
#include "mirror/engine/voice_subtitle.hpp"

#include <cstdlib>
#include <iostream>
#include <string>
#include <utility>

using namespace GakumasLocal::VoiceSubtitle;
using namespace std::chrono_literals;

namespace {
    void Require(bool ok, const char* msg) {
        if (!ok) {
            std::cerr << "FAIL: " << msg << '\n';
            std::exit(1);
        }
    }

    Layout::BubbleConfig activeConfig;

    void CheckBubbleSettings() {
        using namespace Layout;
        constexpr Page pages[] = {Page::Home, Page::Dearness, Page::Costume, Page::Schedule, Page::Login};
        constexpr const char* keys[] = {"bubbleHome", "bubbleDearness", "bubbleCostume", "bubbleSchedule", "bubbleLogin"};
        for (unsigned mask = 0; mask < 64; ++mask) {
            nlohmann::json profile = {{"bubbleSubtitles", bool(mask & 32)}};
            for (unsigned i = 0; i < 5; ++i) profile[keys[i]] = bool(mask & (1u << i));
            activeConfig.LoadFromJson(profile);
            Require(!Enabled(Page::Other, activeConfig), "Page::Other must be disabled");
            for (unsigned i = 0; i < 5; ++i) {
                Require(Enabled(pages[i], activeConfig) == bool((mask & 32) && (mask & (1u << i))),
                        "page enable mismatch");
            }
            Require(activeConfig.ToJson() == profile, "bubble settings roundtrip mismatch");
            activeConfig.subtitles = true;
            for (unsigned i = 0; i < 5; ++i) {
                Require(Enabled(pages[i], activeConfig) == bool(mask & (1u << i)),
                        "master re-enable mismatch");
            }
        }
        activeConfig.LoadFromJson(nlohmann::json{{"bubbleCostume", false}});
        Require(!Enabled(Page::Costume, activeConfig) && Enabled(Page::Home, activeConfig),
                "partial bubble config mismatch");
        activeConfig.LoadFromJson(nlohmann::json::object());
        for (Page page : pages) Require(Enabled(page, activeConfig), "default bubble config must enable all");
    }

    void CheckLayouts() {
        using namespace Layout;
        const Rect area{0, -959, 520, 959}, start{139, -851, 242, 93}, nav{20, -939, 240, 58};
        auto centered = Dearness(area, start, nav, -959);
        for (float width : {100.f, 240.f, 360.f}) {
            auto box = centered.Box(width, width / 4);
            Require(box.Center() == start.Center(), "dearness center");
            Require(box.y == -738 && box.y - start.Top() == nav.y - area.y, "dearness y");
        }
        Require(Dearness(area, start, {}, -959).limit == 0, "dearness invalid nav");
        Require(Dearness(area, {}, nav, -959).limit == 0, "dearness invalid start");

        const Rect inset{-200, -945, 920, 900};
        Require(Dearness(inset, start, nav, -970).y == start.Top() + 31, "dearness inset gap");
        Require(Dearness(inset, start, nav, nav.y).y == start.Top(), "dearness flush gap");
        Require(Dearness(inset, start, nav, nav.y + 1).limit == 0, "dearness negative gap");
        Require(Dearness(inset, start, {20, -939, 240, 43}, -970).y == start.Top() + 31, "dearness short nav");

        for (float scale : {0.5f, 1.f, 1.5f, 2.f}) {
            const Rect panel{1 * scale, -1245 * scale, 679 * scale, 1207 * scale};
            const Rect confirm{220 * scale, -1096 * scale, 240 * scale, 76 * scale};
            const Rect footer{26 * scale, -1219 * scale, 314 * scale, 74 * scale};
            const Rect tabs{347 * scale, -814 * scale, 151 * scale, 51 * scale};
            auto outfit = Costume(panel, confirm, footer, tabs, panel.y);
            for (float width : {180.f, 327.f, 480.f}) {
                auto box = outfit.Box(width * scale, width / 4 * scale);
                Require(box.Center() == confirm.Center(), "costume center");
                Require(box.y == -737 * scale && box.y - tabs.Top() == footer.y - panel.y, "costume y");
                Require(box.x >= panel.x && box.Right() <= panel.Right(), "costume bounds");
            }
            const auto lowerEdge = panel.y - 12 * scale;
            auto raised = confirm;
            raised.y += 25 * scale;
            auto shorter = footer;
            shorter.height -= 10 * scale;
            auto insetTabs = Costume(panel, raised, shorter, tabs, lowerEdge);
            Require(insetTabs.y - tabs.Top() == 38 * scale, "costume inset");
            Require(insetTabs.y - tabs.Top() == Dearness(panel, confirm, footer, lowerEdge).y - confirm.Top(),
                    "costume dearness parity");
            Require(Costume(panel, confirm, footer, {}, panel.y).limit == 0, "costume missing tabs");
            Require(Costume(panel, {}, footer, tabs, panel.y).limit == 0, "costume missing confirm");
            Require(Costume(panel, confirm, {}, tabs, panel.y).limit == 0, "costume missing footer");
            Require(Costume(panel, confirm, tabs, footer, panel.y).limit == 0, "costume swapped tabs/footer");

            CostumePlacement placement;
            placement.SetUiVisible(true);
            Require(!placement.Ready(outfit, false), "first frame not ready");
            Require(placement.Ready(outfit, false), "second stable frame ready");
            placement.SetUiVisible(false);
            Require(!placement.Ready(outfit, true), "hidden not ready");
            placement.SetUiVisible(true);
            Rect sliding = footer;
            sliding.y -= 180 * scale;
            auto transient = Costume(panel, confirm, sliding, tabs, panel.y);
            Require(transient.limit == 0 && !placement.Ready(transient, false), "sliding not ready");
            sliding.y = footer.y - 18 * scale;
            auto partial = Costume(panel, confirm, sliding, tabs, panel.y);
            Require(partial.limit > 0 && !placement.Ready(partial, false), "partial not ready");
            Require(!placement.Ready(outfit, false), "changed anchor not ready");
            Require(placement.Ready(outfit, false), "restabilized ready");
            Require(placement.Ready(partial, true), "live resize ready");
            placement.SetUiVisible(false);
            placement.SetUiVisible(true);
            Require(!placement.Ready(partial, false), "no stale anchor");
        }

        auto wardrobe = Costume({1, -1320, 722, 1282}, {235, -1161, 254, 80},
                                {28, -1293, 334, 80}, {369, -862, 160, 53}, -1320);
        auto caption = wardrobe.Box(348, 79);
        Require(caption.Center() == 362 && caption.y == -782, "wardrobe 724px");

        const Rect title{94, -230, 465, 109}, receipt{289, -680, 321, 229};
        auto login = Login({33, -1310, 587, 1305}, title, receipt);
        for (float width : {132.f, 290.f}) {
            auto box = login.Box(width, 60);
            Require(box.Right() == 610 && box.y + 30 == -340.5f, "login anchor");
        }
        Require(Login(area, title, {}).limit == 0, "login invalid reward");

        for (float scale : {0.5f, 1.f, 1.5f, 2.f}) {
            Rect white{30 * scale, -131 * scale, 148 * scale, 109 * scale};
            Rect badge{34 * scale, -207 * scale, 128 * scale, 39 * scale};
            Rect teacher{200 * scale, -213 * scale, 440 * scale, 64 * scale};
            for (float width : {666.f, 1183.f, 1184.f, 1185.f, 2000.f}) {
                Rect content{0, -1184 * scale, width * scale, 1184 * scale};
                auto withBadge = Schedule(content, white, badge, teacher, 8);
                Require(withBadge.x == badge.x && withBadge.y == -244 * scale, "schedule with badge");
                Require(withBadge.limit == content.width * 0.30f, "schedule limit");
                auto without = Schedule(content, white, {}, teacher, 8);
                Require(without.limit == withBadge.limit, "schedule no badge limit");
                Require(without.y == white.y - white.height, "schedule no badge y");
                badge.x += width * scale / 2;
                auto right = Schedule(content, white, badge, teacher, 8);
                Require(right.y == without.y && right.x == without.x, "schedule right badge ignored");
                badge.x -= width * scale / 2;
                teacher.y -= 60 * scale;
                teacher.height += 60 * scale;
                auto avoid = Schedule(content, white, badge, teacher, 8);
                Require(avoid.Box(180, 56).Top() == teacher.y - 8, "schedule avoid hint");
                teacher.y += 60 * scale;
                teacher.height -= 60 * scale;
            }
        }

        Viewport viewport;
        auto t = std::chrono::steady_clock::time_point{};
        Require(viewport.Update(666, 1184, t), "viewport initial settling");
        Require(!viewport.Update(666, 1184, t + 200ms), "viewport settled");
        Require(viewport.Update(1185, 1184, t + 201ms), "viewport resize settling");
        Require(viewport.Update(1185, 1184, t + 228ms), "viewport still settling");
        Require(!viewport.Update(0, 0, t + 229ms), "viewport zero ignored");
        Require(!viewport.Update(1185, 1184, t + 400ms), "viewport resettled");
    }

    void CheckRouting() {
        using namespace Layout;
        Require(Identify("HomeTopScreenPresenter") == Page::Home, "identify home");
        Require(Identify("IdolDearnessTopScreenPresenter") == Page::Dearness, "identify dearness");
        Require(Identify("CostumeSelectScreenPresenter") == Page::Costume, "identify costume");
        Require(Identify("ScheduleScreenPresenter") == Page::Schedule, "identify schedule");
        for (auto name : {"DailyLoginBonusScreenPresenter", "EventSimpleLoginBonusScreenPresenter",
                          "EventSpecialLoginBonusScreenPresenter"}) {
            Require(Identify(name) == Page::Login, "identify login");
        }
        for (auto name : {"WorkSelectScreenPresenter", "RefineScheduleScreenPresenter", "ExamScreenPresenter",
                          "ScheduleOpenLessonScreenPresenter", "ContestTotalResultScreenPresenter",
                          "ProduceResultScreenPresenter", "ScheduleStepTransitionScreenPresenter"}) {
            Require(Identify(name) == Page::Other, "identify other");
        }
        Require(Matches(Page::Login, "sud_vo_system_nasr_login_total-09"), "match login");
        Require(Matches(Page::Dearness, "sud_vo_system_dear_amao_021-01"), "match dearness");
        Require(Matches(Page::Dearness, "sud_vo_system_amao_home_touch-02"), "match home touch");
        Require(Matches(Page::Costume, "sud_vo_system_amao-casl-0000_01"), "match costume");
        Require(!Matches(Page::Costume, "sud_vo_system_cidol-amao-1-000_home_cmmn-01"), "reject home in costume");
        Require(!Matches(Page::Schedule, "sud_vo_system_pweek_hmsz_week-cmmn-15"), "reject pweek in schedule");

        const char* cue = "sud_vo_system_cidol-amao-3-000_produce_schedule-01";
        int page = 0, other = 0;
        auto t = std::chrono::steady_clock::time_point{};
        ScheduleTap tap;
        Require(!tap.Consume(&page, cue, t), "unarmed tap");
        tap.Arm(&page, t);
        Require(!tap.Consume(&page, "sud_vo_system_amao_produce_fanpresent-01", t), "wrong cue");
        Require(tap.Consume(&page, cue, t + 100ms), "armed cue");
        Require(!tap.Consume(&page, cue, t + 101ms), "tap reused");
        tap.Arm(&page, t);
        Require(!tap.Consume(&other, cue, t), "wrong owner");
        tap.Arm(&page, t);
        Require(!tap.Consume(&page, cue, t + 3s), "expired tap");
        tap.Arm(&page, t);
        Require(tap.Consume(&page, "sud_vo_general_part_hmsz_033", t), "reaction cue");
    }

    struct Ref {
        inline static int held = 0;
        void* value;
        explicit Ref(void* p = nullptr) : value(p) { if (p) ++held; }
        Ref(const Ref&) = delete;
        Ref& operator=(const Ref&) = delete;
        Ref(Ref&& other) noexcept : value(std::exchange(other.value, nullptr)) {}
        Ref& operator=(Ref&& other) noexcept {
            std::swap(value, other.value);
            return *this;
        }
        ~Ref() { Set(); }
        void Set() { if (value) --held; value = nullptr; }
        void* Get() const { return value; }
    };

    struct Screen final : Scene {
        void* expected = nullptr;
        Layout::Page page = Layout::Page::Home;
        bool ready = true;
        bool positioned = true;
        float alpha = 1;
        std::string caption;
        int renders = 0;
        int layouts = 0;

        bool Enabled() const override { return Layout::Enabled(page, activeConfig); }
        bool Accepts(std::string_view cue, void* actor) const override {
            return cue != "sud_vo_native" && (!actor || actor == expected);
        }
        bool Prepare() override { return ready; }
        float FollowFade() override { return alpha; }
        bool Display(const std::string& text) override {
            if (!positioned) return false;
            ++renders;
            caption = text;
            return true;
        }
        void Reposition() override { ++layouts; }
        void Hide() override { caption.clear(); }
    };
}

int main() {
    CheckBubbleSettings();
    CheckLayouts();
    CheckRouting();

    int a = 0, b = 0, idol = 0, other = 0, story1 = 0, story2 = 0;
    Require(!playing.player && !playing.actor, "clean play context");
    {
        PlayScope outer(&a, &idol);
        PlayScope same(&a);
        Require(playing.actor == &idol, "same player inherits actor");
        try {
            PlayScope nested(&b);
            Require(playing.player == &b && !playing.actor, "nested player resets actor");
            throw 1;
        } catch (int) {
        }
        Require(playing.player == &a && playing.actor == &idol, "scope restored on throw");
    }
    Require(!playing.player && !playing.actor, "scope cleared");

    Screen home, detail;
    detail.page = Layout::Page::Dearness;
    home.expected = &idol;
    Playback<Ref> p;
    auto now = std::chrono::steady_clock::time_point{};
    bool ended = false;
    auto tick = [&](bool dirty = false) {
        p.Tick(now, dirty, [&](void* player) { Require(player != nullptr, "null player"); return ended; });
        now += 16ms;
    };

    p.catalog.Load(nlohmann::json::parse(R"({"showCueWhenMissing":true,"subtitles":{
        "sud_vo_empty":" \t\r\n", "sud_vo_normal":"text"}})"));
    Require(p.catalog.Lookup("sud_vo_empty").empty(), "empty silenced");
    Require(p.catalog.Lookup("sud_vo_normal") == "text", "normal lookup");
    Require(p.catalog.Lookup("sud_vo_x_home_missing") == "语音字幕测试\nhome_missing", "missing home preview");
    Require(p.catalog.Lookup("sud_vo_y") == "语音字幕测试\nsud_vo_y", "missing preview");

    p.catalog.Load(nlohmann::json::parse(R"({"subtitles":[
        {"voiceAssetId":"sud_vo_system_amao_home_cmmn-01","text":"old"},
        {"voiceAssetId":"sud_vo_system_amao_home_cmmn-01","text":"第一行\n第二行"},
        {"voiceAssetId":"sud_vo_system_dear_kcna_037-01","text":"亲密度"},
        {"voiceAssetId":"sud_vo_general_part_amao_016","text":"反应"},
        {"voiceAssetId":"sud_vo_native","text":"already shown"},
        {"voiceAssetId":"sud_vo_adv_dear","text":"story"},
        {"voiceAssetId":"sud_se_x","text":"effect"},
        {"voiceAssetId":"sud_vo_empty"}]})"));
    const std::string first = "sud_vo_system_amao_home_cmmn-01";
    const std::string second = "sud_vo_system_dear_kcna_037-01";
    const std::string third = "sud_vo_general_part_amao_016";
    Require(p.catalog.Lookup("missing").empty(), "missing returns empty");

    {
        Screen test;
        test.page = Layout::Page::Costume;
        p.Enter(test);
        p.Play(Ref(&a), nullptr, third);
        tick();
        Require(test.caption == "反应", "costume caption");
        activeConfig.home = false;
        tick();
        Require(test.caption == "反应", "home off keeps costume");
        activeConfig.costume = false;
        tick();
        Require(test.caption.empty() && !p.NeedsTick() && Ref::held == 0, "costume off clears");
        p.Play(Ref(&a), nullptr, third);
        activeConfig.costume = true;
        tick();
        Require(test.caption.empty() && test.renders == 1, "no replay after re-enable");
        test.positioned = false;
        p.Play(Ref(&a), nullptr, third);
        tick();
        activeConfig.subtitles = false;
        tick();
        test.positioned = true;
        activeConfig.subtitles = true;
        activeConfig.home = true;
        tick();
        Require(test.caption.empty() && !p.HasVoice(), "master off cleared pending");
        p.Play(Ref(&a), nullptr, third);
        tick();
        Require(test.renders == 2, "renders resumed");
        activeConfig.subtitles = false;
        tick();
        Require(test.caption.empty() && Ref::held == 0, "master off cleared shown");
        activeConfig.subtitles = true;
        p.Leave(test);
    }

    p.Play(Ref(&a), &idol, first);
    p.Enter(home);
    tick();
    Require(!p.NeedsTick() && Ref::held == 0, "play before enter ignored");
    for (auto id : {"sud_se_x", "sud_vo_adv_dear", "sud_vo_native", "sud_vo_empty", "sud_vo_unknown"}) {
        p.Play(Ref(&a), nullptr, id);
        tick();
        Require(!p.NeedsTick() && home.caption.empty() && Ref::held == 0, "ignored cue");
    }
    p.Play(Ref(&a), &other, first);
    Require(Ref::held == 0, "wrong actor rejected");

    home.rebuild = true;
    home.ready = false;
    p.Play(Ref(&a), &idol, first);
    tick();
    Require(home.caption.empty() && Ref::held == 1, "waiting for prepare");
    home.ready = true;
    tick();
    Require(home.caption == "第一行\n第二行" && home.renders == 1, "shown after prepare");
    tick();
    Require(!home.layouts, "no premature reposition");
    tick(true);
    Require(home.layouts == 1 && home.renders == 1, "dirty reposition");
    now += 100ms;
    tick();
    Require(home.layouts == 2, "timed reposition");
    p.Stop(&b);
    p.Play(Ref(&b), nullptr, "sud_vo_unknown");
    tick();
    Require(!home.caption.empty(), "other player ignored");
    p.Play(Ref(&a), &idol, second);
    tick();
    Require(home.caption == "亲密度" && Ref::held == 1, "replace caption");
    p.Play(Ref(&a), &other, first);
    tick();
    Require(home.caption.empty() && Ref::held == 0, "wrong actor stops same player");

    p.Play(Ref(&a), nullptr, third);
    p.Stop(&a);
    p.Play(Ref(&a), nullptr, first);
    tick();
    Require(home.caption == "第一行\n第二行", "restart after stop");
    p.SetHidden(home, true);
    home.alpha = 0.4f;
    p.Play(Ref(&a), &idol, second);
    tick();
    Require(!home.caption.empty(), "hidden keeps shown fading");
    home.alpha = 0;
    tick();
    p.SetHidden(home, false);
    home.alpha = 1;
    tick();
    Require(home.caption.empty() && Ref::held == 0, "hidden cleared pending");

    p.Play(Ref(&a), nullptr, first);
    tick();
    p.NativeDialogue(&story1, true);
    p.NativeDialogue(&story2, true);
    p.NativeDialogue(&story1, false);
    p.Play(Ref(&b), nullptr, second);
    p.NativeDialogue(&story2, false);
    tick();
    Require(home.caption.empty() && Ref::held == 0, "native dialogue suppresses");

    p.Play(Ref(&a), nullptr, first);
    tick();
    p.Enter(detail);
    p.Play(Ref(&b), nullptr, third);
    p.Interrupt(home);
    p.Leave(home);
    p.Stop(&a);
    tick();
    Require(home.caption.empty() && detail.caption == "反应", "scene transition");
    p.Interrupt(detail);
    Require(detail.caption.empty() && Ref::held == 0, "interrupt clears");
    detail.positioned = false;
    p.Play(Ref(&b), nullptr, third);
    tick();
    ended = true;
    detail.positioned = true;
    tick();
    Require(!p.NeedsTick() && detail.renders == 1 && Ref::held == 0, "ended before display");
    ended = false;
    p.Play(Ref(&a), nullptr, third);
    tick();
    p.Fail();
    Require(detail.uiFailed && Ref::held == 0 && detail.caption.empty(), "fail clears");
    p.Leave(detail);
    p.Enter(home);
    p.Play(Ref(&a), nullptr, third);
    tick();
    Require(home.caption == "反应", "recover on new scene");
    p.Leave(home);
    Require(Ref::held == 0 && home.caption.empty(), "final cleanup");

    std::cout << "PASS voice_subtitle_tests\n";
    return 0;
}
