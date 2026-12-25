/**
 * @file text_hooks.cpp
 * @brief Mirror of upstream Hook.cpp text, i18n, UI, and Octo resource hooks.
 *
 * Key Mechanisms:
 * - ICF-Aware SetText Binding: Resolves both 1-arg and 2-arg TMP_Text.SetText overloads and
 *   installs only the 2-arg detour when both share the same address (20261217 ICF x2).
 * - Re-Entrancy Guard: Uses a thread_local flag to skip redundant lookups when Awake calls
 *   set_text or SetText calls PopulateTextBackingArray.
 * - Zero-Syscall Octo Misses: Queries ResourceIndex::ReadResourceText directly.
 */

#include "mirror/hooks/text_hooks.hpp"

#include "mirror/hooks/font_hooks.hpp"
#include "mirror/hooks/mirror_state.hpp"
#include "shell/host/config.hpp"
#include "shell/host/hook_bridge.hpp"
#include "shell/il2cpp/api.hpp"
#include "shell/il2cpp/managed.hpp"
#include "shell/host/runtime.hpp"

#include <array>
#include <cstdint>
#include <string>

namespace GkmLocalization::MirrorHooks::Text {
namespace {

using Il2Cpp::Il2CppArray;
using Il2Cpp::Il2CppChar;
using Il2Cpp::Il2CppClass;
using Il2Cpp::Il2CppString;
using Il2Cpp::MethodInfo;

using I18nSetValueFn = void (*)(void*, Il2CppString*, Il2CppString*, const MethodInfo*);
using TmpPopulateFn = void (*)(void*, Il2CppString*, int32_t, int32_t, const MethodInfo*);
using TmpSetTextFn = void (*)(void*, Il2CppString*, const MethodInfo*);
using TmpSetText1Fn = void (*)(void*, Il2CppString*, const MethodInfo*);
using TmpSetText2Fn = void (*)(void*, Il2CppString*, bool, const MethodInfo*);
using TmpAwakeFn = void (*)(void*, const MethodInfo*);
using UiTextSetTextFn = void (*)(void*, Il2CppString*, const MethodInfo*);
using TmpSetCharArrayFn = void (*)(void*, Il2CppArray*, int32_t, int32_t, const MethodInfo*);
using TextFieldSetValueFn = void (*)(void*, Il2CppString*, const MethodInfo*);
using OctoLoadFn = void (*)(void*, Il2CppString*, void*, void*, const MethodInfo*);

I18nSetValueFn i18nSetValueOrig = nullptr;
TmpPopulateFn tmpPopulateOrig = nullptr;
TmpSetTextFn tmpSetTextOrig = nullptr;
TmpSetText1Fn tmpSetText1Orig = nullptr;
TmpSetText2Fn tmpSetText2Orig = nullptr;
TmpAwakeFn tmpAwakeOrig = nullptr;
UiTextSetTextFn uiTextSetTextOrig = nullptr;
TmpSetCharArrayFn tmpSetCharArrayOrig = nullptr;
TextFieldSetValueFn textFieldSetValueOrig = nullptr;
OctoLoadFn octoLoadOrig = nullptr;

// LOCAL PATCH: Pre-resolved MethodInfo pointers eliminate lazy static lookups on hot paths.
const MethodInfo* tmpGetTextMethod = nullptr;
const MethodInfo* tmpSetTextMethod = nullptr;
const MethodInfo* stringSubstringMethod = nullptr;

// LOCAL PATCH: Thread-local re-entrancy guard avoids double UTF conversions and lookups
// when Awake calls set_text or SetText forwards to PopulateTextBackingArray.
thread_local bool inTextHook = false;

struct TextHookGuard {
    bool entered = false;

    TextHookGuard() noexcept {
        if (!inTextHook) {
            inTextHook = true;
            entered = true;
        }
    }

    ~TextHookGuard() noexcept {
        if (entered) {
            inTextHook = false;
        }
    }

    TextHookGuard(const TextHookGuard&) = delete;
    TextHookGuard& operator=(const TextHookGuard&) = delete;
};

void I18nSetValue_Hook(void* self, Il2CppString* key, Il2CppString* value, const MethodInfo* method) {
    if (!i18nSetValueOrig) {
        return;
    }
    try {
        // LOCAL PATCH: Lock-free Config bitmask check.
        if (!Config::IsEnabled() || !key) {
            i18nSetValueOrig(self, key, value, method);
            return;
        }
        const std::string keyUtf8 = Il2Cpp::ManagedStringToUtf8(key);
        std::string local;
        if (State::Text().GetI18n(keyUtf8, &local)) {
            if (Il2CppString* localized = Il2Cpp::NewStringUtf8(local)) {
                i18nSetValueOrig(self, key, localized, method);
                return;
            }
        }
    } catch (...) {
    }
    i18nSetValueOrig(self, key, value, method);
}

void TMP_Text_PopulateTextBackingArray_Hook(
    void* self,
    Il2CppString* text,
    int32_t start,
    int32_t length,
    const MethodInfo* method
) {
    if (!tmpPopulateOrig) {
        return;
    }
    try {
        if (!Config::IsEnabled() || !text || inTextHook) {
            tmpPopulateOrig(self, text, start, length, method);
            return;
        }
        TextHookGuard guard;
        if (start < 0 || length < 0 || start > text->length || length > text->length - start) {
            tmpPopulateOrig(self, text, start, length, method);
            return;
        }

        std::string origText;
        if (stringSubstringMethod && Il2Cpp::MethodPointer(stringSubstringMethod)) {
            Il2CppString* sub = Il2Cpp::CallInstance<Il2CppString*>(stringSubstringMethod, text, start, length);
            if (!sub) {
                tmpPopulateOrig(self, text, start, length, method);
                return;
            }
            origText = Il2Cpp::ManagedStringToUtf8(sub);
        } else {
            const std::u16string_view view = Il2Cpp::ManagedStringView(text);
            if (static_cast<size_t>(start) + static_cast<size_t>(length) <= view.size()) {
                const auto slice = view.substr(static_cast<size_t>(start), static_cast<size_t>(length));
                static_assert(sizeof(Il2CppChar) == sizeof(wchar_t));
                origText = TextUtil::WideToUtf8(
                    std::wstring_view(reinterpret_cast<const wchar_t*>(slice.data()), slice.size())
                );
            }
        }

        std::string transText;
        if (!origText.empty() && State::Text().GetGenericText(origText, &transText)) {
            if (Il2CppString* newText = Il2Cpp::NewStringUtf8(transText)) {
                Font::UpdateFont(self);
                tmpPopulateOrig(self, newText, 0, newText->length, method);
                return;
            }
        }
        tmpPopulateOrig(self, text, start, length, method);
        Font::UpdateFont(self);
        return;
    } catch (...) {
    }
    tmpPopulateOrig(self, text, start, length, method);
}

void TMP_Text_set_text_Hook(void* self, Il2CppString* value, const MethodInfo* method) {
    if (!tmpSetTextOrig) {
        return;
    }
    try {
        if (!Config::IsEnabled() || !value || inTextHook) {
            tmpSetTextOrig(self, value, method);
            return;
        }
        TextHookGuard guard;
        const std::string origText = Il2Cpp::ManagedStringToUtf8(value);
        std::string transText;
        if (!origText.empty() && State::Text().GetGenericText(origText, &transText)) {
            if (Il2CppString* newText = Il2Cpp::NewStringUtf8(transText)) {
                Font::UpdateFont(self);
                tmpSetTextOrig(self, newText, method);
                return;
            }
        }
        tmpSetTextOrig(self, value, method);
        Font::UpdateFont(self);
        return;
    } catch (...) {
    }
    tmpSetTextOrig(self, value, method);
}

void TMP_Text_SetText_1_Hook(void* self, Il2CppString* sourceText, const MethodInfo* method) {
    if (!tmpSetText1Orig) {
        return;
    }
    try {
        if (!Config::IsEnabled() || !sourceText || inTextHook) {
            tmpSetText1Orig(self, sourceText, method);
            return;
        }
        TextHookGuard guard;
        const std::string origText = Il2Cpp::ManagedStringToUtf8(sourceText);
        std::string transText;
        if (!origText.empty() && State::Text().GetGenericText(origText, &transText)) {
            if (Il2CppString* newText = Il2Cpp::NewStringUtf8(transText)) {
                Font::UpdateFont(self);
                tmpSetText1Orig(self, newText, method);
                return;
            }
        }
        tmpSetText1Orig(self, sourceText, method);
        Font::UpdateFont(self);
        return;
    } catch (...) {
    }
    tmpSetText1Orig(self, sourceText, method);
}

void TMP_Text_SetText_2_Hook(
    void* self,
    Il2CppString* sourceText,
    bool syncTextInputBox,
    const MethodInfo* method
) {
    if (!tmpSetText2Orig) {
        return;
    }
    try {
        if (!Config::IsEnabled() || !sourceText || inTextHook) {
            tmpSetText2Orig(self, sourceText, syncTextInputBox, method);
            return;
        }
        TextHookGuard guard;
        const std::string origText = Il2Cpp::ManagedStringToUtf8(sourceText);
        std::string transText;
        if (!origText.empty() && State::Text().GetGenericText(origText, &transText)) {
            if (Il2CppString* newText = Il2Cpp::NewStringUtf8(transText)) {
                Font::UpdateFont(self);
                tmpSetText2Orig(self, newText, syncTextInputBox, method);
                return;
            }
        }
        tmpSetText2Orig(self, sourceText, syncTextInputBox, method);
        Font::UpdateFont(self);
        return;
    } catch (...) {
    }
    tmpSetText2Orig(self, sourceText, syncTextInputBox, method);
}

void TextMeshProUGUI_Awake_Hook(void* self, const MethodInfo* method) {
    if (!tmpAwakeOrig) {
        return;
    }
    try {
        if (Config::IsEnabled() && !inTextHook && self) {
            TextHookGuard guard;
            if (tmpGetTextMethod && tmpSetTextMethod && Il2Cpp::MethodPointer(tmpGetTextMethod)) {
                Il2CppString* currText = Il2Cpp::CallInstance<Il2CppString*>(tmpGetTextMethod, self);
                if (currText) {
                    const std::string origText = Il2Cpp::ManagedStringToUtf8(currText);
                    std::string transText;
                    if (!origText.empty() && State::Text().GetGenericText(origText, &transText)) {
                        if (Il2CppString* newText = Il2Cpp::NewStringUtf8(transText)) {
                            if (tmpSetTextOrig) {
                                tmpSetTextOrig(self, newText, tmpSetTextMethod);
                            } else if (Il2Cpp::MethodPointer(tmpSetTextMethod)) {
                                Il2Cpp::CallInstance<void>(tmpSetTextMethod, self, newText);
                            }
                        }
                    }
                }
            }
            Font::UpdateFont(self);
        }
    } catch (...) {
    }
    tmpAwakeOrig(self, method);
}

void UIText_set_text_Hook(void* self, Il2CppString* value, const MethodInfo* method) {
    if (!uiTextSetTextOrig) {
        return;
    }
    try {
        if (!Config::IsEnabled() || !value || inTextHook) {
            uiTextSetTextOrig(self, value, method);
            return;
        }
        TextHookGuard guard;
        const std::string origText = Il2Cpp::ManagedStringToUtf8(value);
        std::string transText;
        if (!origText.empty() && State::Text().GetGenericText(origText, &transText)) {
            if (Il2CppString* newText = Il2Cpp::NewStringUtf8(transText)) {
                uiTextSetTextOrig(self, newText, method);
                return;
            }
        }
    } catch (...) {
    }
    uiTextSetTextOrig(self, value, method);
}

void TMP_Text_SetCharArray_Hook(
    void* self,
    Il2CppArray* charArray,
    int32_t start,
    int32_t count,
    const MethodInfo* method
) {
    if (!tmpSetCharArrayOrig) {
        return;
    }
    try {
        if (Config::IsEnabled() && !inTextHook && charArray && start >= 0 && count > 0) {
            const uintptr_t uStart = static_cast<uintptr_t>(start);
            const uintptr_t uCount = static_cast<uintptr_t>(count);
            if (uStart <= charArray->maxLength && uCount <= charArray->maxLength - uStart) {
                const auto* chars = reinterpret_cast<const wchar_t*>(charArray->vector) + uStart;
                const std::string origText = TextUtil::WideToUtf8(std::wstring_view(chars, uCount));
                std::string transText;
                if (!origText.empty() && State::Text().GetGenericText(origText, &transText)) {
                    if (Il2CppString* newText = Il2Cpp::NewStringUtf8(transText)) {
                        TextHookGuard guard;
                        // LOCAL PATCH: Never call null tmpSetTextOrig with null MethodInfo*.
                        // Use cached set_text original or CallInstance fallback; otherwise pass through.
                        if (tmpSetTextOrig && tmpSetTextMethod) {
                            Font::UpdateFont(self);
                            tmpSetTextOrig(self, newText, tmpSetTextMethod);
                            return;
                        }
                        if (tmpSetTextMethod && Il2Cpp::MethodPointer(tmpSetTextMethod)) {
                            Font::UpdateFont(self);
                            Il2Cpp::CallInstance<void>(tmpSetTextMethod, self, newText);
                            return;
                        }
                    }
                }
            }
        }
    } catch (...) {
    }
    tmpSetCharArrayOrig(self, charArray, start, count, method);
}

void TextField_set_value_Hook(void* self, Il2CppString* value, const MethodInfo* method) {
    if (!textFieldSetValueOrig) {
        return;
    }
    try {
        if (!Config::IsEnabled() || !value || inTextHook) {
            textFieldSetValueOrig(self, value, method);
            return;
        }
        TextHookGuard guard;
        const std::string origText = Il2Cpp::ManagedStringToUtf8(value);
        std::string transText;
        if (!origText.empty() && State::Text().GetGenericText(origText, &transText)) {
            if (Il2CppString* newText = Il2Cpp::NewStringUtf8(transText)) {
                textFieldSetValueOrig(self, newText, method);
                return;
            }
        }
    } catch (...) {
    }
    textFieldSetValueOrig(self, value, method);
}

bool IsSafeResourceRequest(std::string_view name) noexcept {
    if (name.empty()) {
        return false;
    }
    if (name.front() == '/' || name.front() == '\\') {
        return false;
    }
    if (name.find(':') != std::string_view::npos) {
        return false;
    }
    size_t start = 0;
    while (start <= name.size()) {
        const size_t sep = name.find_first_of("/\\", start);
        const std::string_view part = (sep == std::string_view::npos)
            ? name.substr(start)
            : name.substr(start, sep - start);
        if (part == "..") {
            return false;
        }
        if (sep == std::string_view::npos) {
            break;
        }
        start = sep + 1;
    }
    return true;
}

void OctoResourceLoader_LoadFromCacheOrDownload_Hook(
    void* self,
    Il2CppString* resourceName,
    void* onComplete,
    void* onProgress,
    const MethodInfo* method
) {
    if (!octoLoadOrig) {
        return;
    }
    try {
        // LOCAL PATCH: Lock-free Config bitmask checks and zero-syscall ResourceIndex lookup
        // (rejects '..', ':', leading '/' and '\\' before normalization).
        if (Config::IsEnabled() && Config::AdvResourceTranslation() && resourceName && onComplete) {
            const std::string name = Il2Cpp::ManagedStringToUtf8(resourceName);
            std::string translated;
            if (IsSafeResourceRequest(name) && State::Resources().ReadResourceText(name, &translated)) {
                const Il2Cpp::Il2CppApi& api = Il2Cpp::GetApi();
                auto* delegateObj = reinterpret_cast<Il2Cpp::Il2CppObject*>(onComplete);
                Il2CppClass* klass = api.object_get_class
                    ? api.object_get_class(delegateObj)
                    : delegateObj->klass;
                const MethodInfo* invoke = (klass && api.class_get_method_from_name)
                    ? api.class_get_method_from_name(klass, "Invoke", 2)
                    : Il2Cpp::FindMethod(klass, "Invoke", 2);
                if (invoke && Il2Cpp::MethodPointer(invoke)) {
                    if (Il2CppString* text = Il2Cpp::NewStringUtf8(translated)) {
                        Il2Cpp::CallInstance<void>(invoke, onComplete, text, static_cast<void*>(nullptr));
                        return;
                    }
                }
            }
        }
    } catch (...) {
    }
    octoLoadOrig(self, resourceName, onComplete, onProgress, method);
}

bool RegisterSpec(const HookBridge::MethodHookSpec& spec) {
    return HookBridge::RegisterMethodHook(spec) == GKM_PLUGIN_OK;
}

} // namespace

int InstallHooks() {
    Reset();
    int installed = 0;

    // Pre-resolve TMP and String methods before installing hooks.
    if (Il2CppClass* tmpClass = Il2Cpp::FindClass("Unity.TextMeshPro.dll", "TMPro", "TMP_Text")) {
        tmpGetTextMethod = Il2Cpp::FindMethod(tmpClass, "get_text", 0);
        static constexpr std::array<const char*, 1> kStringArg{"System.String"};
        tmpSetTextMethod = Il2Cpp::FindMethod(tmpClass, "set_text", 1, kStringArg);
        if (!tmpSetTextMethod) {
            tmpSetTextMethod = Il2Cpp::FindMethod(tmpClass, "set_text", 1);
        }
    }
    if (Il2CppClass* strClass = Il2Cpp::FindClass("mscorlib.dll", "System", "String")) {
        static constexpr std::array<const char*, 2> kIntIntArgs{"System.Int32", "System.Int32"};
        stringSubstringMethod = Il2Cpp::FindMethod(strClass, "Substring", 2, kIntIntArgs);
    }

    static constexpr const char* kI18nArgs[] = {"System.String", "System.String"};
    if (RegisterSpec({
            "Qua.UI.I18n.SetValue",
            "quaunity-ui.Runtime.dll",
            "Qua.UI",
            "I18n",
            "SetValue",
            2,
            kI18nArgs,
            reinterpret_cast<void*>(&I18nSetValue_Hook),
            reinterpret_cast<void**>(&i18nSetValueOrig),
        })) {
        ++installed;
    }

    static constexpr const char* kStringArg[] = {"System.String"};
    if (RegisterSpec({
            "TMPro.TMP_Text.set_text",
            "Unity.TextMeshPro.dll",
            "TMPro",
            "TMP_Text",
            "set_text",
            1,
            kStringArg,
            reinterpret_cast<void*>(&TMP_Text_set_text_Hook),
            reinterpret_cast<void**>(&tmpSetTextOrig),
        })) {
        ++installed;
    }

    // LOCAL PATCH: ICF-aware TMP_Text.SetText registration (20261217 folds 1-arg & 2-arg).
    static constexpr std::array<const char*, 1> kSetText1Args{"System.String"};
    static constexpr std::array<const char*, 2> kSetText2Args{"System.String", "System.Boolean"};
    const MethodInfo* setText1Method = Il2Cpp::FindMethod(
        "Unity.TextMeshPro.dll", "TMPro", "TMP_Text", "SetText", 1, kSetText1Args
    );
    const MethodInfo* setText2Method = Il2Cpp::FindMethod(
        "Unity.TextMeshPro.dll", "TMPro", "TMP_Text", "SetText", 2, kSetText2Args
    );
    void* setText1Ptr = Il2Cpp::MethodPointer(setText1Method);
    void* setText2Ptr = Il2Cpp::MethodPointer(setText2Method);

    if (setText1Ptr && setText2Ptr && setText1Ptr == setText2Ptr) {
        Runtime::Log(
            GKM_PLUGIN_LOG_INFO,
            "TMP_Text.SetText(string) and SetText(string, bool) share ICF address {}; installing 2-arg detour only.",
            setText2Ptr
        );
        if (HookBridge::RegisterTargetHook(
                "TMPro.TMP_Text.SetText(string,bool)",
                setText2Ptr,
                reinterpret_cast<void*>(&TMP_Text_SetText_2_Hook),
                reinterpret_cast<void**>(&tmpSetText2Orig)
            ) == GKM_PLUGIN_OK) {
            ++installed;
        }
    } else {
        if (setText1Ptr && HookBridge::RegisterTargetHook(
                "TMPro.TMP_Text.SetText(string)",
                setText1Ptr,
                reinterpret_cast<void*>(&TMP_Text_SetText_1_Hook),
                reinterpret_cast<void**>(&tmpSetText1Orig)
            ) == GKM_PLUGIN_OK) {
            ++installed;
        }
        if (setText2Ptr && HookBridge::RegisterTargetHook(
                "TMPro.TMP_Text.SetText(string,bool)",
                setText2Ptr,
                reinterpret_cast<void*>(&TMP_Text_SetText_2_Hook),
                reinterpret_cast<void**>(&tmpSetText2Orig)
            ) == GKM_PLUGIN_OK) {
            ++installed;
        }
    }

    static constexpr const char* kPopulateArgs[] = {"System.String", "System.Int32", "System.Int32"};
    if (RegisterSpec({
            "TMPro.TMP_Text.PopulateTextBackingArray",
            "Unity.TextMeshPro.dll",
            "TMPro",
            "TMP_Text",
            "PopulateTextBackingArray",
            3,
            kPopulateArgs,
            reinterpret_cast<void*>(&TMP_Text_PopulateTextBackingArray_Hook),
            reinterpret_cast<void**>(&tmpPopulateOrig),
        })) {
        ++installed;
    }

    static constexpr const char* kSetCharArrayArgs[] = {"System.Char[]", "System.Int32", "System.Int32"};
    if (RegisterSpec({
            "TMPro.TMP_Text.SetCharArray",
            "Unity.TextMeshPro.dll",
            "TMPro",
            "TMP_Text",
            "SetCharArray",
            3,
            kSetCharArrayArgs,
            reinterpret_cast<void*>(&TMP_Text_SetCharArray_Hook),
            reinterpret_cast<void**>(&tmpSetCharArrayOrig),
        })) {
        ++installed;
    }

    if (RegisterSpec({
            "TMPro.TextMeshProUGUI.Awake",
            "Unity.TextMeshPro.dll",
            "TMPro",
            "TextMeshProUGUI",
            "Awake",
            0,
            nullptr,
            reinterpret_cast<void*>(&TextMeshProUGUI_Awake_Hook),
            reinterpret_cast<void**>(&tmpAwakeOrig),
        })) {
        ++installed;
    }

    // Optional legacy UnityEngine.UI.Text.set_text hook.
    if (RegisterSpec({
            "UnityEngine.UI.Text.set_text",
            "UnityEngine.UI.dll",
            "UnityEngine.UI",
            "Text",
            "set_text",
            1,
            kStringArg,
            reinterpret_cast<void*>(&UIText_set_text_Hook),
            reinterpret_cast<void**>(&uiTextSetTextOrig),
        })) {
        ++installed;
    } else {
        Runtime::LogRaw(GKM_PLUGIN_LOG_DEBUG, "Optional UnityEngine.UI.Text.set_text hook skipped.");
    }

    if (RegisterSpec({
            "UnityEngine.UIElements.TextField.set_value",
            "UnityEngine.UIElementsModule.dll",
            "UnityEngine.UIElements",
            "TextField",
            "set_value",
            1,
            kStringArg,
            reinterpret_cast<void*>(&TextField_set_value_Hook),
            reinterpret_cast<void**>(&textFieldSetValueOrig),
        })) {
        ++installed;
    }

    static constexpr const char* kOctoArgs[] = {
        "System.String",
        "System.Action<System.String,Octo.LoadError>",
        "Octo.OnDownloadProgress",
    };
    if (RegisterSpec({
            "Octo.Loader.OctoResourceLoader.LoadFromCacheOrDownload",
            "Octo.dll",
            "Octo.Loader",
            "OctoResourceLoader",
            "LoadFromCacheOrDownload",
            3,
            kOctoArgs,
            reinterpret_cast<void*>(&OctoResourceLoader_LoadFromCacheOrDownload_Hook),
            reinterpret_cast<void**>(&octoLoadOrig),
        })) {
        ++installed;
    }

    // Intentionally skip Octo.OnDownloadProgress.Invoke (ICF x62 across System.Action<T1,T2,T3>.Invoke).
    return installed;
}

void Reset() noexcept {
    i18nSetValueOrig = nullptr;
    tmpPopulateOrig = nullptr;
    tmpSetTextOrig = nullptr;
    tmpSetText1Orig = nullptr;
    tmpSetText2Orig = nullptr;
    tmpAwakeOrig = nullptr;
    uiTextSetTextOrig = nullptr;
    tmpSetCharArrayOrig = nullptr;
    textFieldSetValueOrig = nullptr;
    octoLoadOrig = nullptr;
    tmpGetTextMethod = nullptr;
    tmpSetTextMethod = nullptr;
    stringSubstringMethod = nullptr;
    inTextHook = false;
}

} // namespace GkmLocalization::MirrorHooks::Text
