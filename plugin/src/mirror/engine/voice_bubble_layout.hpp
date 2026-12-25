#pragma once

#include <algorithm>
#include <chrono>
#include <cmath>
#include <nlohmann/json.hpp>
#include <string_view>

namespace GakumasLocal::VoiceSubtitle::Layout {
    enum class Page { Other, Home, Dearness, Costume, Schedule, Login };

    // LOCAL PATCH: Decoupled from global Config::bubble* atomics via value struct or predicate.
    struct BubbleConfig {
        bool subtitles = true;
        bool home = true;
        bool dearness = true;
        bool costume = true;
        bool schedule = true;
        bool login = true;

        void LoadFromJson(const nlohmann::json& profile) {
            subtitles = profile.value("bubbleSubtitles", true);
            home = profile.value("bubbleHome", true);
            dearness = profile.value("bubbleDearness", true);
            costume = profile.value("bubbleCostume", true);
            schedule = profile.value("bubbleSchedule", true);
            login = profile.value("bubbleLogin", true);
        }

        [[nodiscard]] nlohmann::json ToJson() const {
            return nlohmann::json{
                {"bubbleSubtitles", subtitles},
                {"bubbleHome", home},
                {"bubbleDearness", dearness},
                {"bubbleCostume", costume},
                {"bubbleSchedule", schedule},
                {"bubbleLogin", login},
            };
        }
    };

    using EnabledFn = bool (*)(Page);

    inline bool Enabled(Page page, const BubbleConfig& config) noexcept {
        if (!config.subtitles) return false;
        switch (page) {
            case Page::Home: return config.home;
            case Page::Dearness: return config.dearness;
            case Page::Costume: return config.costume;
            case Page::Schedule: return config.schedule;
            case Page::Login: return config.login;
            default: return false;
        }
    }

    inline bool Enabled(Page page, EnabledFn enabledFn) {
        return enabledFn ? enabledFn(page) : false;
    }

    inline Page Identify(std::string_view presenter) noexcept {
        if (presenter == "HomeTopScreenPresenter") return Page::Home;
        if (presenter == "IdolDearnessTopScreenPresenter") return Page::Dearness;
        if (presenter == "CostumeSelectScreenPresenter") return Page::Costume;
        if (presenter == "ScheduleScreenPresenter") return Page::Schedule;
        if (presenter == "DailyLoginBonusScreenPresenter" ||
            presenter == "EventSimpleLoginBonusScreenPresenter" ||
            presenter == "EventSpecialLoginBonusScreenPresenter") {
            return Page::Login;
        }
        return Page::Other;
    }

    // Cue groups overlap. The foreground presenter and (for the schedule)
    // the actual tap must match before the catalog is consulted.
    inline bool Matches(Page page, std::string_view cue) noexcept {
        const auto has = [cue](std::string_view part) { return cue.find(part) != std::string_view::npos; };
        const bool reaction = cue.starts_with("sud_vo_general_part_");
        constexpr std::string_view prefix = "sud_vo_system_";
        const bool system = cue.starts_with(prefix);
        switch (page) {
            case Page::Dearness:
                return system && (has("_home_cmmn-") || has("_home_touch-") || has("_dear_"));
            case Page::Costume:
                return reaction || (system && (has("_cmmn_clothe-") ||
                    cue.find('-', prefix.size()) == prefix.size() + 4));
            case Page::Schedule:
                return reaction || (system && has("_produce_schedule-"));
            case Page::Login:
                return system && has("_login_");
            default:
                return false;
        }
    }

    struct ScheduleTap {
        using Clock = std::chrono::steady_clock;
        void* screen = nullptr; // identity only, never dereferenced
        Clock::time_point until{};

        void Arm(void* owner, Clock::time_point at) noexcept {
            screen = owner;
            // Loading a tap reaction can be asynchronous. Never carry it
            // into the next step or let a second cue reuse the same tap.
            until = at + std::chrono::seconds(2);
        }

        bool Consume(void* owner, std::string_view cue, Clock::time_point at) noexcept {
            if (!owner || owner != screen || at > until) {
                screen = nullptr;
                return false;
            }
            if (!Matches(Page::Schedule, cue)) return false;
            screen = nullptr;
            return true;
        }
    };

    // All bounds use the adapted content RectTransform, with +Y pointing up.
    struct Rect {
        float x = 0, y = 0, width = 0, height = 0;

        [[nodiscard]] float Right() const noexcept { return x + width; }
        [[nodiscard]] float Top() const noexcept { return y + height; }
        [[nodiscard]] float Center() const noexcept { return x + width * 0.5f; }
        [[nodiscard]] bool Valid() const noexcept {
            return width > 0 && height > 0 && std::isfinite(x) && std::isfinite(y) &&
                std::isfinite(Right()) && std::isfinite(Top());
        }
    };

    struct Anchor {
        float x = 0, y = 0, pivotX = 0, pivotY = 0, limit = 0;

        [[nodiscard]] Rect Box(float width, float height) const noexcept {
            return {x - pivotX * width, y - pivotY * height, width, height};
        }
    };

    // Both screens mirror the space below the footer, even when the
    // adapted content is inset from the bottom of the game window.
    inline Anchor CenteredAbove(Rect area, Rect action, float top, Rect navigation, float screenBottom) noexcept {
        if (!action.Valid() || !navigation.Valid() || top < action.Top()) return {};
        const float gap = navigation.y - screenBottom;
        if (!std::isfinite(gap) || gap < 0) return {}; // Footer sliding off screen.
        const float x = action.Center();
        return {x, top + gap, 0.5f, 0, 2 * (std::min)(x - area.x, area.Right() - x)};
    }

    inline Anchor Dearness(Rect area, Rect start, Rect navigation, float screenBottom) noexcept {
        return CenteredAbove(area, start, start.Top(), navigation, screenBottom);
    }

    inline Anchor Costume(Rect area, Rect confirm, Rect navigation, Rect tabs, float screenBottom) noexcept {
        if (!tabs.Valid() || confirm.y < navigation.Top()) return {};
        return CenteredAbove(area, confirm, tabs.Top(), navigation, screenBottom);
    }

    struct CostumePlacement {
        Anchor previous{};
        bool visible = false;

        void SetUiVisible(bool shown) noexcept {
            visible = shown;
            if (!shown) previous = {};
        }

        // During restoration the tabs and footer can finish moving on
        // different frames. Reacquire before showing, then follow live resizes.
        bool Ready(Anchor next, bool positioned) noexcept {
            if (!visible) return false;
            const bool stable = previous.limit > 0 && std::abs(previous.x - next.x) < 0.5f &&
                std::abs(previous.y - next.y) < 0.5f && std::abs(previous.limit - next.limit) < 0.5f;
            previous = next;
            return next.limit > 0 && (positioned || stable);
        }
    };

    inline Anchor Schedule(Rect area, Rect countdown, Rect stars, Rect hint, float margin) noexcept {
        if (!countdown.Valid()) return {};
        const float gap = countdown.y - stars.Top();
        // Only the small badge immediately below the left countdown qualifies.
        // Other routes display a progress gauge on the opposite side.
        const bool sameColumn = stars.Valid() && stars.Center() >= countdown.x &&
            stars.Center() <= countdown.Right() && gap >= 0 && gap < countdown.height;
        const float x = sameColumn ? stars.x : countdown.x + countdown.width * 0.025f;
        float top = sameColumn ? stars.y - gap : countdown.y - countdown.height;
        const float limit = (std::min)(area.Right() - x, area.width * 0.30f);
        if (hint.Valid() && hint.x < x + limit && hint.Right() > x && hint.Top() >= top) {
            top = (std::min)(top, hint.y - margin);
        }
        return {x, top, 0, 1, limit};
    }

    inline Anchor Login(Rect area, Rect title, Rect reward) noexcept {
        if (!title.Valid() || !reward.Valid() || title.y <= reward.Top()) return {};
        const float right = (std::min)(reward.Right(), area.Right());
        return {right, (title.y + reward.Top()) * 0.5f, 1, 0.5f, right - area.x};
    }

    struct Viewport {
        int width = 0, height = 0;
        using Clock = std::chrono::steady_clock;
        Clock::time_point settling{};

        bool Update(int w, int h, Clock::time_point now) noexcept {
            if (w <= 0 || h <= 0) return false;
            if (w != width || h != height) {
                width = w;
                height = h;
                // CanvasScaler and the footer can settle after the resize event.
                settling = now + std::chrono::milliseconds(120);
            }
            return now < settling;
        }
    };
}
