/**
 * @file spacing_hooks.cpp
 * @brief Mirror of upstream Hook.cpp Chinese text spacing hooks integrated with TextSpacing.hpp.
 *
 * Key Mechanisms:
 * - Host Lifecycle Forwarding: ADVEngine.OnPlay/OnStop are forwarded via OnAdvPlay/OnAdvStop
 *   from GkmCore (never hooks ADVEngine.OnPlay directly to avoid colliding with lifecycle_events).
 * - Direct Field ScopedSpacing: Adjusts m_characterSpacing directly during measurement/drawing
 *   and restores it on scope exit without triggering TMP rebuilds.
 */

#include "mirror/hooks/spacing_hooks.hpp"

#include "mirror/engine/text_spacing.hpp"
#include "mirror/hooks/mirror_state.hpp"
#include "shell/host/config.hpp"
#include "shell/host/hook_bridge.hpp"
#include "shell/il2cpp/api.hpp"
#include "shell/il2cpp/managed.hpp"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>

namespace GkmLocalization::MirrorHooks::Spacing {
namespace {

using Il2Cpp::Il2CppArray;
using Il2Cpp::Il2CppClass;
using Il2Cpp::Il2CppString;
using Il2Cpp::MethodInfo;

// IL2CPP passes UnityEngine.Vector2 by value as a plain two-float aggregate.
struct TextSize {
    float x;
    float y;
};

struct Color32 {
    uint8_t r;
    uint8_t g;
    uint8_t b;
    uint8_t a;
};

using CalcPreferredValuesFn = TextSize (*)(void*, float*, TextSize, bool, int32_t, const MethodInfo*);
using GenerateTextMeshFn = void (*)(void*, const MethodInfo*);

CalcPreferredValuesFn calcPreferredValuesOrig = nullptr;
GenerateTextMeshFn uguiGenerateTextMeshOrig = nullptr;
GenerateTextMeshFn tmpGenerateTextMeshOrig = nullptr;

std::mutex labelsMutex;
GakumasLocal::TextSpacing::StoryLabels advLabels;

struct SpacingMetadata {
    size_t characterSpacingOffset = 0;
    size_t textProcessingArrayOffset = 0;
    size_t textProcessingSizeOffset = 0;
    size_t sharedMaterialOffset = 0;

    const MethodInfo* getText = nullptr;
    const MethodInfo* getOutlineWidth = nullptr;
    const MethodInfo* getOutlineColor = nullptr;
    const MethodInfo* getFrameCount = nullptr;

    const MethodInfo* advGetEngineType = nullptr;
    const MethodInfo* advGetUI = nullptr;
    const MethodInfo* uiGetMessageContainer = nullptr;
    size_t containerNameLabelOffset = 0;
    const MethodInfo* containerGetMessageText = nullptr;
    const MethodInfo* rubyGetTargetTmp = nullptr;
    const MethodInfo* rubyGetRubyTmp = nullptr;
    const MethodInfo* uguiSetAllDirty = nullptr;
};

SpacingMetadata meta{};

void ResolveMetadata() {
    meta = {};
    if (Il2CppClass* tmpClass = Il2Cpp::FindClass("Unity.TextMeshPro.dll", "TMPro", "TMP_Text")) {
        meta.characterSpacingOffset = Il2Cpp::FieldOffset(tmpClass, "m_characterSpacing");
        meta.textProcessingArrayOffset = Il2Cpp::FieldOffset(tmpClass, "m_TextProcessingArray");
        meta.textProcessingSizeOffset = Il2Cpp::FieldOffset(tmpClass, "m_InternalTextProcessingArraySize");
        meta.sharedMaterialOffset = Il2Cpp::FieldOffset(tmpClass, "m_sharedMaterial");
        meta.getText = Il2Cpp::FindMethod(tmpClass, "get_text", 0);
        meta.getOutlineWidth = Il2Cpp::FindMethod(tmpClass, "get_outlineWidth", 0);
        meta.getOutlineColor = Il2Cpp::FindMethod(tmpClass, "get_outlineColor", 0);
    }

    if (Il2CppClass* timeClass = Il2Cpp::FindClass("UnityEngine.CoreModule.dll", "UnityEngine", "Time")) {
        meta.getFrameCount = Il2Cpp::FindMethod(timeClass, "get_frameCount", 0);
    }

    if (Il2CppClass* advClass = Il2Cpp::FindClass("ADV.Runtime.dll", "Campus.ADV", "ADVEngine")) {
        meta.advGetEngineType = Il2Cpp::FindMethod(advClass, "get_EngineType", 0);
        meta.advGetUI = Il2Cpp::FindMethod(advClass, "get_UI", 0);
    }
    if (Il2CppClass* uiClass = Il2Cpp::FindClass("ADV.Runtime.dll", "Campus.ADV", "UIManager")) {
        meta.uiGetMessageContainer = Il2Cpp::FindMethod(uiClass, "get_MessageContainer", 0);
    }
    if (Il2CppClass* containerClass = Il2Cpp::FindClass("ADV.Runtime.dll", "Campus.ADV", "MessageContainer")) {
        meta.containerNameLabelOffset = Il2Cpp::FieldOffset(containerClass, "_nameLabel");
        meta.containerGetMessageText = Il2Cpp::FindMethod(containerClass, "get_MessageText", 0);
    }
    if (Il2CppClass* rubyClass = Il2Cpp::FindClass("quaunity-ui.Runtime.dll", "Qua.UI", "TextMeshProUGUIRuby")) {
        meta.rubyGetTargetTmp = Il2Cpp::FindMethod(rubyClass, "get_TargetTMP", 0);
        meta.rubyGetRubyTmp = Il2Cpp::FindMethod(rubyClass, "get_RubyTMP", 0);
    }
    if (Il2CppClass* uguiClass = Il2Cpp::FindClass("Unity.TextMeshPro.dll", "TMPro", "TextMeshProUGUI")) {
        meta.uguiSetAllDirty = Il2Cpp::FindMethod(uguiClass, "SetAllDirty", 0);
    }
}

bool HasVisibleOutline(void* label) noexcept {
    if (!label || !meta.getOutlineWidth || !Il2Cpp::MethodPointer(meta.getOutlineWidth)) {
        return false;
    }
    const float outlineWidth = Il2Cpp::CallInstance<float>(meta.getOutlineWidth, label);
    if (!(outlineWidth > 0.0f)) {
        return false;
    }
    if (!meta.getOutlineColor || !Il2Cpp::MethodPointer(meta.getOutlineColor)) {
        return true;
    }
    const Color32 color = Il2Cpp::CallInstance<Color32>(meta.getOutlineColor, label);
    return color.a != 0;
}

GakumasLocal::TextSpacing::ScopedSpacing LayoutSpacing(void* label) noexcept {
    using GakumasLocal::TextSpacing::Element;
    using GakumasLocal::TextSpacing::Role;
    using GakumasLocal::TextSpacing::ScopedSpacing;

    if (!label || !Config::IsEnabled() || !Config::TextSpacing() || meta.characterSpacingOffset == 0) {
        return ScopedSpacing{nullptr, 0.0f};
    }

    try {
        auto* slot = reinterpret_cast<float*>(static_cast<uint8_t*>(label) + meta.characterSpacingOffset);

        Role role = Role::Normal;
        {
            std::scoped_lock lock(labelsMutex);
            role = advLabels.Get(label);
        }
        if (role != Role::Normal) {
            return ScopedSpacing{slot, role == Role::HorizontalBody ? 6.0f : 12.0f};
        }

        if (meta.textProcessingArrayOffset == 0 || meta.textProcessingSizeOffset == 0) {
            return ScopedSpacing{nullptr, 0.0f};
        }

        int32_t length = 0;
        Il2CppArray* buffer = nullptr;
        std::memcpy(&length, static_cast<const uint8_t*>(label) + meta.textProcessingSizeOffset, sizeof(length));
        std::memcpy(&buffer, static_cast<const uint8_t*>(label) + meta.textProcessingArrayOffset, sizeof(buffer));

        if (!buffer || length <= 0 || static_cast<uintptr_t>(length) > buffer->maxLength) {
            return ScopedSpacing{nullptr, 0.0f};
        }

        const auto& api = Il2Cpp::GetApi();
        if (api.array_element_size && buffer->object.klass) {
            const int stride = api.array_element_size(buffer->object.klass);
            if (stride > 0 && static_cast<size_t>(stride) != sizeof(Element)) {
                return ScopedSpacing{nullptr, 0.0f};
            }
        }

        const auto* text = reinterpret_cast<const Element*>(buffer->vector);
        const size_t count = static_cast<size_t>(length);

        struct RunCacheEntry {
            const void* label = nullptr;
            const void* material = nullptr;
            int32_t frame = -1;
            size_t size = 0;
            Element data[48]{};
            float value = 0.0f;
        };
        static thread_local RunCacheEntry runCache[64]{};

        RunCacheEntry* cacheSlot = nullptr;
        void* sharedMaterial = nullptr;
        int32_t currentFrame = -1;
        const size_t bytes = count * sizeof(Element);

        if (count <= 48) {
            bool asciiOnly = true;
            for (size_t i = 0; i < count; ++i) {
                if (text[i].unicode > 127) {
                    asciiOnly = false;
                    break;
                }
            }
            if (asciiOnly) {
                return ScopedSpacing{nullptr, 0.0f};
            }

            if (meta.sharedMaterialOffset != 0 && meta.getFrameCount && Il2Cpp::MethodPointer(meta.getFrameCount)) {
                std::memcpy(
                    &sharedMaterial,
                    static_cast<const uint8_t*>(label) + meta.sharedMaterialOffset,
                    sizeof(sharedMaterial)
                );
                currentFrame = Il2Cpp::CallStatic<int32_t>(meta.getFrameCount);
                const uintptr_t key = reinterpret_cast<uintptr_t>(label) >> 4;
                RunCacheEntry& entry = runCache[(key ^ (key >> 6) ^ (key >> 12)) % 64];
                if (entry.label == label && entry.frame == currentFrame && entry.material == sharedMaterial
                    && entry.size == count && std::memcmp(text, entry.data, bytes) == 0) {
                    return ScopedSpacing{slot, entry.value};
                }
                cacheSlot = &entry;
            }
        }

        auto isTranslated = [label]() -> bool {
            if (!meta.getText || !Il2Cpp::MethodPointer(meta.getText)) {
                return false;
            }
            Il2CppString* value = Il2Cpp::CallInstance<Il2CppString*>(meta.getText, label);
            if (!value) {
                return false;
            }
            return State::Text().IsTranslated(Il2Cpp::ManagedStringToUtf8(value));
        };

        if (!GakumasLocal::TextSpacing::IsChinese(text, count, isTranslated)) {
            return ScopedSpacing{nullptr, 0.0f};
        }

        const float value = HasVisibleOutline(label) ? 8.0f : 0.0f;
        if (cacheSlot) {
            cacheSlot->label = label;
            cacheSlot->material = sharedMaterial;
            cacheSlot->frame = currentFrame;
            cacheSlot->size = count;
            std::memcpy(cacheSlot->data, text, bytes);
            cacheSlot->value = value;
        }
        return ScopedSpacing{slot, value};
    } catch (...) {
        return ScopedSpacing{nullptr, 0.0f};
    }
}

TextSize TMP_CalculatePreferredValues_Hook(
    void* self,
    float* fontSize,
    TextSize margin,
    bool autoSize,
    int32_t wrapMode,
    const MethodInfo* method
) {
    const auto spacing = LayoutSpacing(self);
    (void)spacing;
    return calcPreferredValuesOrig(self, fontSize, margin, autoSize, wrapMode, method);
}

void TextMeshProUGUI_GenerateTextMesh_Hook(void* self, const MethodInfo* method) {
    const auto spacing = LayoutSpacing(self);
    (void)spacing;
    uguiGenerateTextMeshOrig(self, method);
}

void TextMeshPro_GenerateTextMesh_Hook(void* self, const MethodInfo* method) {
    const auto spacing = LayoutSpacing(self);
    (void)spacing;
    tmpGenerateTextMeshOrig(self, method);
}

} // namespace

void OnAdvPlay(void* advEngine) noexcept {
    if (!advEngine) {
        return;
    }
    try {
        {
            std::scoped_lock lock(labelsMutex);
            advLabels.Stop(advEngine);
        }
        if (!Config::IsEnabled() || !Config::TextSpacing()) {
            return;
        }

        constexpr int32_t kHorizontal = 0; // Campus.ADV.ADVEngineType.Horizontal
        const bool isHorizontal = meta.advGetEngineType && Il2Cpp::MethodPointer(meta.advGetEngineType)
            && Il2Cpp::CallInstance<int32_t>(meta.advGetEngineType, advEngine) == kHorizontal;

        void* ui = (meta.advGetUI && Il2Cpp::MethodPointer(meta.advGetUI))
            ? Il2Cpp::CallInstance<void*>(meta.advGetUI, advEngine)
            : nullptr;
        void* container = (ui && meta.uiGetMessageContainer && Il2Cpp::MethodPointer(meta.uiGetMessageContainer))
            ? Il2Cpp::CallInstance<void*>(meta.uiGetMessageContainer, ui)
            : nullptr;
        if (!container) {
            return;
        }

        void* message = (meta.containerGetMessageText && Il2Cpp::MethodPointer(meta.containerGetMessageText))
            ? Il2Cpp::CallInstance<void*>(meta.containerGetMessageText, container)
            : nullptr;
        void* body = (message && meta.rubyGetTargetTmp && Il2Cpp::MethodPointer(meta.rubyGetTargetTmp))
            ? Il2Cpp::CallInstance<void*>(meta.rubyGetTargetTmp, message)
            : nullptr;
        void* ruby = (message && meta.rubyGetRubyTmp && Il2Cpp::MethodPointer(meta.rubyGetRubyTmp))
            ? Il2Cpp::CallInstance<void*>(meta.rubyGetRubyTmp, message)
            : nullptr;
        void* speaker = nullptr;
        if (meta.containerNameLabelOffset != 0) {
            std::memcpy(
                &speaker,
                static_cast<const uint8_t*>(container) + meta.containerNameLabelOffset,
                sizeof(speaker)
            );
        }
        if (!isHorizontal) {
            body = nullptr;
        }

        {
            std::scoped_lock lock(labelsMutex);
            advLabels.Start(advEngine, body, ruby, speaker);
        }

        if (meta.uguiSetAllDirty && Il2Cpp::MethodPointer(meta.uguiSetAllDirty)) {
            for (void* label : {body, ruby, speaker}) {
                if (label) {
                    Il2Cpp::CallInstance<void>(meta.uguiSetAllDirty, label);
                }
            }
        }
    } catch (...) {
    }
}

void OnAdvStop(void* advEngine) noexcept {
    if (!advEngine) {
        return;
    }
    std::scoped_lock lock(labelsMutex);
    advLabels.Stop(advEngine);
}

int InstallHooks() {
    Reset();
    ResolveMetadata();

    int installed = 0;
    const HookBridge::MethodHookSpec measureSpec{
        "TMPro.TMP_Text.CalculatePreferredValues",
        "Unity.TextMeshPro.dll",
        "TMPro",
        "TMP_Text",
        "CalculatePreferredValues",
        4,
        nullptr,
        reinterpret_cast<void*>(&TMP_CalculatePreferredValues_Hook),
        reinterpret_cast<void**>(&calcPreferredValuesOrig),
    };
    if (HookBridge::RegisterMethodHook(measureSpec) == GKM_PLUGIN_OK) {
        ++installed;
    }

    const HookBridge::MethodHookSpec uguiSpec{
        "TMPro.TextMeshProUGUI.GenerateTextMesh",
        "Unity.TextMeshPro.dll",
        "TMPro",
        "TextMeshProUGUI",
        "GenerateTextMesh",
        0,
        nullptr,
        reinterpret_cast<void*>(&TextMeshProUGUI_GenerateTextMesh_Hook),
        reinterpret_cast<void**>(&uguiGenerateTextMeshOrig),
    };
    if (HookBridge::RegisterMethodHook(uguiSpec) == GKM_PLUGIN_OK) {
        ++installed;
    }

    const HookBridge::MethodHookSpec tmpSpec{
        "TMPro.TextMeshPro.GenerateTextMesh",
        "Unity.TextMeshPro.dll",
        "TMPro",
        "TextMeshPro",
        "GenerateTextMesh",
        0,
        nullptr,
        reinterpret_cast<void*>(&TextMeshPro_GenerateTextMesh_Hook),
        reinterpret_cast<void**>(&tmpGenerateTextMeshOrig),
    };
    if (HookBridge::RegisterMethodHook(tmpSpec) == GKM_PLUGIN_OK) {
        ++installed;
    }

    return installed;
}

void Reset() noexcept {
    calcPreferredValuesOrig = nullptr;
    uguiGenerateTextMeshOrig = nullptr;
    tmpGenerateTextMeshOrig = nullptr;
    meta = {};
    std::scoped_lock lock(labelsMutex);
    advLabels = {};
}

} // namespace GkmLocalization::MirrorHooks::Spacing
