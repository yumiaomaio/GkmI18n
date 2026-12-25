#pragma once

#include <cstddef>
#include <cstdint>
#include <unordered_map>

namespace GakumasLocal::TextSpacing {
    // TMP_Text.TextProcessingElement, after translation and escape processing.
    struct Element {
        std::int32_t type;
        std::uint32_t unicode;
        std::int32_t stringIndex;
        std::int32_t length;
    };

    template <class TranslationQuery>
    inline bool IsChinese(const Element* text, std::size_t count, TranslationQuery translated) {
        bool han = false;
        bool mixed = false;
        for (std::size_t i = 0; i < count; ++i) {
            const auto c = text[i].unicode;
            if (!c) break;
            if (c == '<') {
                auto end = i + 1;
                while (end < count && text[end].unicode && text[end].unicode != '>' &&
                       text[end].unicode != '<') {
                    ++end;
                }
                if (end < count && text[end].unicode == '>') {
                    i = end;
                    continue;
                }
            }
            if ((c >= 0x3041 && c <= 0x309f) || (c >= 0x30a1 && c <= 0x30fa) ||
                (c >= 0xff66 && c <= 0xff9f) || (c >= 0xac00 && c <= 0xd7a3)) {
                mixed = true;
            }
            if ((c >= 0x3400 && c <= 0x4dbf) || (c >= 0x4e00 && c <= 0x9fff) ||
                (c >= 0xf900 && c <= 0xfaff) || (c >= 0x20000 && c <= 0x323af)) {
                han = true;
            }
        }
        // Some translations keep a Japanese particle.
        // Only mixed-script labels need a dictionary lookup.
        return han && (!mixed || translated());
    }

    enum class Role { Normal, HorizontalBody, RubyOrSpeaker };

    class StoryLabels {
        struct Labels {
            void* body;
            void* ruby;
            void* speaker;
        };
        std::unordered_map<void*, Labels> playing;

    public:
        void Start(void* engine, void* horizontalBody, void* ruby, void* speaker) {
            playing[engine] = {horizontalBody, ruby, speaker};
        }

        void Stop(void* engine) {
            playing.erase(engine);
        }

        [[nodiscard]] Role Get(void* label) const {
            if (!label) return Role::Normal;
            for (const auto& [engine, labels] : playing) {
                (void)engine;
                if (label == labels.ruby || label == labels.speaker) return Role::RubyOrSpeaker;
                if (label == labels.body) return Role::HorizontalBody;
            }
            return Role::Normal;
        }
    };

    // The outline query reads the live TMP material. Numeric and ADV text skip it.
    template <class OutlineQuery, class TranslationQuery>
    inline float Resolve(Role role, float original, const Element* text, std::size_t count,
                         OutlineQuery hasOutline, TranslationQuery translated) {
        if (role == Role::HorizontalBody) return 6.0f;
        if (role == Role::RubyOrSpeaker) return 12.0f;
        if (!text || !IsChinese(text, count, translated)) return original;
        return hasOutline() ? 8.0f : 0.0f;
    }

    // Do not call TMP setters during a layout pass: they enqueue a new rebuild.
    // A pooled label must retain its own spacing when it is reused for a number.
    class ScopedSpacing {
        float* slot;
        float before;
        float applied;

    public:
        ScopedSpacing(float* field, float target)
            : slot(field), before(field ? *field : 0.0f), applied(target) {
            if (slot && before != applied) *slot = applied;
        }

        ScopedSpacing(const ScopedSpacing&) = delete;
        ScopedSpacing& operator=(const ScopedSpacing&) = delete;

        ~ScopedSpacing() {
            if (slot && before != applied && *slot == applied) *slot = before;
        }
    };
}
