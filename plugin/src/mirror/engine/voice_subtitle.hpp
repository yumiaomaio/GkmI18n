#pragma once

#include "string_hash.hpp"
#include <chrono>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>

namespace GakumasLocal::VoiceSubtitle {
    bool IsVoice(std::string_view cue) noexcept;

    struct Catalog {
        bool showCueWhenMissing = false;
        // LOCAL PATCH: TransparentStringHash for zero-alloc Lookup(std::string_view).
        TextMap<std::string> lines;

        void Load(const nlohmann::json& config);
        [[nodiscard]] std::string Lookup(std::string_view cue) const;
    };

    // PlayWith may call Play synchronously. Nested players must not inherit a
    // different player's actor. The managed pointers only live on this stack.
    struct PlayContext {
        void* player = nullptr;
        void* actor = nullptr;
    };

    inline thread_local PlayContext playing;

    struct PlayScope {
        PlayContext previous = playing;

        explicit PlayScope(void* player) {
            playing = {player, previous.player == player ? previous.actor : nullptr};
        }

        PlayScope(void* player, void* actor) {
            playing = {player, actor};
        }

        ~PlayScope() {
            playing = previous;
        }
    };

    // Each adapter owns its native controls and layout. Keep it alive from
    // Enter through Leave. All calls below run on the Unity main thread.
    struct Scene {
        bool rebuild = false;
        bool uiHidden = false;
        bool uiFailed = false;

        [[nodiscard]] virtual bool Enabled() const = 0;
        [[nodiscard]] virtual bool Accepts(std::string_view cue, void* actor) const = 0;
        virtual bool Prepare() = 0; // false while the scene is loading
        virtual float FollowFade() = 0; // negative if the native UI went away
        virtual bool Display(const std::string& text) = 0;
        virtual void Reposition() = 0;
        virtual void Hide() = 0;
        virtual ~Scene() = default;
    };

    // Only the foreground scene owns a caption. A delayed Leave or actor
    // change from a previous screen cannot cancel the new screen's voice.
    template <class PlayerRef>
    class Playback {
        using Clock = std::chrono::steady_clock;
        enum class Phase { Idle, Pending, Shown };

        Scene* active = nullptr;
        Phase phase = Phase::Idle;
        PlayerRef player;
        std::string text;
        bool stopped = false;
        Clock::time_point nextPosition{};
        std::unordered_set<void*> dialogues; // identity only, never dereferenced

        void Clear() {
            const bool visible = phase == Phase::Shown;
            phase = Phase::Idle;
            stopped = false;
            player.Set();
            text.clear();
            if (visible) active->Hide();
        }

    public:
        Catalog catalog;

        [[nodiscard]] bool HasVoice() const noexcept { return phase != Phase::Idle; }
        [[nodiscard]] bool IsActive(const Scene& scene) const noexcept { return active == &scene; }

        void Enter(Scene& scene) {
            if (active == &scene) return;
            Clear();
            active = &scene;
        }

        void Leave(Scene& scene) {
            if (active != &scene) return;
            Clear();
            active = nullptr;
        }

        void Interrupt(Scene& scene) {
            if (active == &scene) Clear();
        }

        void SetHidden(Scene& scene, bool hidden) {
            scene.uiHidden = hidden;
            // FreeLook fades the displayed text with the native header. Never
            // reveal an utterance which was waiting for layout when it started.
            if (active == &scene && hidden && phase == Phase::Pending) Clear();
        }

        void NativeDialogue(void* owner, bool started) {
            if (!owner) return;
            if (started) {
                dialogues.insert(owner);
                Clear();
            } else {
                dialogues.erase(owner);
            }
        }

        void Play(PlayerRef source, void* actor, std::string_view cue) {
            if (!active || !source.Get()) return;
            if (!active->Enabled() || active->uiHidden || active->uiFailed || !dialogues.empty() ||
                !IsVoice(cue) || !active->Accepts(cue, actor)) {
                Stop(source.Get());
                return;
            }
            auto line = catalog.Lookup(cue);
            if (line.empty()) {
                // An unrelated voice on another player must not erase a caption.
                Stop(source.Get());
                return;
            }
            Clear();
            player = std::move(source);
            text = std::move(line);
            phase = Phase::Pending;
        }

        void Stop(void* source) noexcept {
            if (source && player.Get() == source) stopped = true;
        }

        [[nodiscard]] bool NeedsTick() const noexcept {
            return active && !active->uiFailed && (phase != Phase::Idle ||
                (active->rebuild && !active->uiHidden && dialogues.empty() && active->Enabled()));
        }

        template <class Ended>
        void Tick(Clock::time_point now, bool layoutChanged, Ended ended) {
            if (!NeedsTick()) return;
            // Clear pending and displayed captions on Unity's thread. A later
            // re-enable must wait for the next line rather than replaying one.
            if (!active->Enabled()) {
                Clear();
                return;
            }
            if (phase != Phase::Idle) {
                // A pooled player can already be running again after Stop or Reset.
                stopped = stopped || ended(player.Get());
                if (stopped && !active->uiHidden) {
                    Clear();
                    return;
                }
            }
            if (!active->uiHidden && active->rebuild) {
                if (!active->Prepare()) return;
                active->rebuild = false;
            }
            if (phase == Phase::Idle) return;
            const float alpha = active->FollowFade();
            if (alpha < 0 || (stopped && alpha <= 0.001f)) {
                Clear();
                return;
            }
            if (active->uiHidden) return;
            if (phase == Phase::Pending) {
                if (!active->Display(text)) return;
                phase = Phase::Shown;
            } else if (layoutChanged || now >= nextPosition) {
                active->Reposition();
            } else {
                return;
            }
            nextPosition = now + std::chrono::milliseconds(100);
        }

        void Fail() {
            if (!active) return;
            active->uiFailed = true;
            phase = Phase::Idle;
            player.Set();
            text.clear();
            try {
                active->Hide();
            } catch (...) {
            }
        }
    };
}
