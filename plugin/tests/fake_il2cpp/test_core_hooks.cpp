/**
 * @file test_core_hooks.cpp
 * @brief L2 Fake-IL2CPP tests covering mirror_state, text, master, font, spacing, and texture hooks.
 */

#include "fake_il2cpp_runtime.hpp"

#include "mirror/engine/description_origins.hpp"
#include "mirror/engine/text_spacing.hpp"
#include "mirror/hooks/font_hooks.hpp"
#include "mirror/hooks/master_hooks.hpp"
#include "mirror/hooks/mirror_state.hpp"
#include "mirror/hooks/spacing_hooks.hpp"
#include "mirror/hooks/text_hooks.hpp"
#include "mirror/hooks/texture_hooks.hpp"
#include "shell/host/config.hpp"
#include "shell/il2cpp/managed.hpp"

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace GkmLocalization;
using namespace GkmLocalization::FakeIl2Cpp;
using namespace GkmLocalization::MirrorHooks;
using Il2Cpp::Il2CppArray;
using Il2Cpp::Il2CppClass;
using Il2Cpp::Il2CppGcHandle;
using Il2Cpp::Il2CppObject;
using Il2Cpp::Il2CppString;
using Il2Cpp::MethodInfo;

#define CHECK(expr)                                                                                                    \
    do {                                                                                                               \
        if (!(expr)) {                                                                                                 \
            std::cerr << "CHECK failed at " << __FILE__ << ":" << __LINE__ << ": " << #expr << "\n";                  \
            std::exit(1);                                                                                              \
        }                                                                                                              \
    } while (false)

FakeRuntime* activeRt = nullptr;

void SetConfigFlag(const char* id, bool enabled) {
    GkmPluginValue val{};
    val.type = GKM_PLUGIN_SETTING_BOOLEAN;
    val.boolValue = enabled ? 1 : 0;
    CHECK(Config::SetSettingValue(id, &val) == GKM_PLUGIN_OK);
}

bool ApproxEq(float a, float b, float eps = 0.001f) {
    return std::fabs(a - b) <= eps;
}

// ============================================================================
// 1. Text Hooks Tests
// ============================================================================
namespace TextTestEnv {

std::string lastI18nKey;
std::string lastI18nVal;
std::string lastTmpText;
int tmpSetTextCallCount = 0;
std::string lastPopulateText;
std::string lastSetText2Text;
bool lastSetText2Sync = false;
int awakeCallCount = 0;
std::string lastUiText;
std::string lastSetCharArrayFallback;
std::string lastTextField;
std::string lastOctoFallbackName;
std::string lastOctoCallbackText;
int octoCallbackCount = 0;

void Reset() {
    lastI18nKey.clear();
    lastI18nVal.clear();
    lastTmpText.clear();
    tmpSetTextCallCount = 0;
    lastPopulateText.clear();
    lastSetText2Text.clear();
    lastSetText2Sync = false;
    awakeCallCount = 0;
    lastUiText.clear();
    lastSetCharArrayFallback.clear();
    lastTextField.clear();
    lastOctoFallbackName.clear();
    lastOctoCallbackText.clear();
    octoCallbackCount = 0;
}

void I18n_SetValue(void*, Il2CppString* key, Il2CppString* val, const MethodInfo*) {
    lastI18nKey = activeRt->ReadStringUtf8(key);
    lastI18nVal = activeRt->ReadStringUtf8(val);
}

Il2CppString* TMP_get_text(void* self, const MethodInfo*) {
    return activeRt->ReadField<Il2CppString*>(reinterpret_cast<Il2CppObject*>(self), "m_text");
}

void TMP_set_text(void* self, Il2CppString* val, const MethodInfo*) {
    ++tmpSetTextCallCount;
    lastTmpText = activeRt->ReadStringUtf8(val);
    activeRt->WriteField<Il2CppString*>(reinterpret_cast<Il2CppObject*>(self), "m_text", val);
}

void TMP_SetText_Folded(void*, Il2CppString* val, bool sync, const MethodInfo*) {
    lastSetText2Text = activeRt->ReadStringUtf8(val);
    lastSetText2Sync = sync;
}

void TMP_Populate(void*, Il2CppString* val, int32_t start, int32_t len, const MethodInfo*) {
    const std::string s = activeRt->ReadStringUtf8(val);
    if (start >= 0 && len >= 0 && static_cast<size_t>(start + len) <= s.size()) {
        lastPopulateText = s.substr(static_cast<size_t>(start), static_cast<size_t>(len));
    } else {
        lastPopulateText = s;
    }
}

void TMP_SetCharArray(void*, Il2CppArray* arr, int32_t start, int32_t count, const MethodInfo*) {
    if (!arr || start < 0 || count <= 0) {
        lastSetCharArrayFallback = "<invalid>";
        return;
    }
    const auto* chars = reinterpret_cast<const wchar_t*>(arr->vector) + start;
    lastSetCharArrayFallback = TextUtil::WideToUtf8(std::wstring_view(chars, static_cast<size_t>(count)));
}

void UGUI_Awake(void*, const MethodInfo*) {
    ++awakeCallCount;
}

void UIText_set_text(void*, Il2CppString* val, const MethodInfo*) {
    lastUiText = activeRt->ReadStringUtf8(val);
}

void TextField_set_value(void*, Il2CppString* val, const MethodInfo*) {
    lastTextField = activeRt->ReadStringUtf8(val);
}

void Octo_Load_Good(void*, Il2CppString* name, void*, void*, const MethodInfo*) {
    lastOctoFallbackName = activeRt->ReadStringUtf8(name);
}

void Octo_Load_OtherOverload(void*, void*, void*, const MethodInfo*) {
    CHECK(false && "Wrong Octo overload invoked!");
}

void Octo_OnComplete_Invoke(void*, Il2CppString* text, void*, const MethodInfo*) {
    ++octoCallbackCount;
    lastOctoCallbackText = activeRt->ReadStringUtf8(text);
}

void OnProgress_Invoke(void*, Il2CppString*, uint64_t, uint64_t, const MethodInfo*) {}

} // namespace TextTestEnv

void RegisterTextClasses(FakeRuntime& rt) {
    auto* i18nCls = rt.AddClass("quaunity-ui.Runtime.dll", "Qua.UI", "I18n");
    rt.AddMethod(i18nCls, MethodSpec{
        .name = "SetValue",
        .paramTypes = {"System.String", "System.String"},
        .methodPointer = reinterpret_cast<void*>(&TextTestEnv::I18n_SetValue),
    });

    auto* tmpCls = rt.AddClass("Unity.TextMeshPro.dll", "TMPro", "TMP_Text");
    rt.AddField(tmpCls, "m_text", "System.String", 0xE0);
    rt.AddMethod(tmpCls, MethodSpec{
        .name = "get_text",
        .returnType = "System.String",
        .methodPointer = reinterpret_cast<void*>(&TextTestEnv::TMP_get_text),
    });
    rt.AddMethod(tmpCls, MethodSpec{
        .name = "set_text",
        .paramTypes = {"System.String"},
        .methodPointer = reinterpret_cast<void*>(&TextTestEnv::TMP_set_text),
    });
    // ICF-folded 1-arg and 2-arg SetText share the exact same pointer!
    rt.AddMethod(tmpCls, MethodSpec{
        .name = "SetText",
        .paramTypes = {"System.String"},
        .methodPointer = reinterpret_cast<void*>(&TextTestEnv::TMP_SetText_Folded),
    });
    rt.AddMethod(tmpCls, MethodSpec{
        .name = "SetText",
        .paramTypes = {"System.String", "System.Boolean"},
        .methodPointer = reinterpret_cast<void*>(&TextTestEnv::TMP_SetText_Folded),
    });
    rt.AddMethod(tmpCls, MethodSpec{
        .name = "PopulateTextBackingArray",
        .paramTypes = {"System.String", "System.Int32", "System.Int32"},
        .methodPointer = reinterpret_cast<void*>(&TextTestEnv::TMP_Populate),
    });
    rt.AddMethod(tmpCls, MethodSpec{
        .name = "SetCharArray",
        .paramTypes = {"System.Char[]", "System.Int32", "System.Int32"},
        .methodPointer = reinterpret_cast<void*>(&TextTestEnv::TMP_SetCharArray),
    });

    auto* uguiCls = rt.AddClass("Unity.TextMeshPro.dll", "TMPro", "TextMeshProUGUI", tmpCls);
    rt.AddMethod(uguiCls, MethodSpec{
        .name = "Awake",
        .methodPointer = reinterpret_cast<void*>(&TextTestEnv::UGUI_Awake),
    });

    auto* uiTextCls = rt.AddClass("UnityEngine.UI.dll", "UnityEngine.UI", "Text");
    rt.AddMethod(uiTextCls, MethodSpec{
        .name = "set_text",
        .paramTypes = {"System.String"},
        .methodPointer = reinterpret_cast<void*>(&TextTestEnv::UIText_set_text),
    });

    auto* tfCls = rt.AddClass("UnityEngine.UIElementsModule.dll", "UnityEngine.UIElements", "TextField");
    rt.AddMethod(tfCls, MethodSpec{
        .name = "set_value",
        .paramTypes = {"System.String"},
        .methodPointer = reinterpret_cast<void*>(&TextTestEnv::TextField_set_value),
    });

    auto* octoCls = rt.AddClass("Octo.dll", "Octo.Loader", "OctoResourceLoader");
    rt.AddMethod(octoCls, MethodSpec{
        .name = "LoadFromCacheOrDownload",
        .paramTypes = {"System.Object", "System.Action<System.Object,Octo.LoadError>", "Octo.OnDownloadProgress"},
        .methodPointer = reinterpret_cast<void*>(&TextTestEnv::Octo_Load_OtherOverload),
    });
    rt.AddMethod(octoCls, MethodSpec{
        .name = "LoadFromCacheOrDownload",
        .paramTypes = {"System.String", "System.Action<System.String,Octo.LoadError>", "Octo.OnDownloadProgress"},
        .methodPointer = reinterpret_cast<void*>(&TextTestEnv::Octo_Load_Good),
    });

    auto* progCls = rt.AddClass("Octo.dll", "Octo", "OnDownloadProgress");
    rt.AddMethod(progCls, MethodSpec{
        .name = "Invoke",
        .paramTypes = {"System.String", "System.UInt64", "System.UInt64"},
        .methodPointer = reinterpret_cast<void*>(&TextTestEnv::OnProgress_Invoke),
    });

    auto* cbCls = rt.AddClass("mscorlib.dll", "System", "Action`2");
    rt.AddMethod(cbCls, MethodSpec{
        .name = "Invoke",
        .paramTypes = {"System.String", "Octo.LoadError"},
        .methodPointer = reinterpret_cast<void*>(&TextTestEnv::Octo_OnComplete_Invoke),
    });
}

void TestTextHooks() {
    FakeIl2CppFixture fx("core_text_hooks");
    auto& rt = fx.Il2Cpp();
    auto& host = fx.Host();
    activeRt = &rt;
    TextTestEnv::Reset();

    fx.WriteLocalFile("localization.json", R"({"ui.ok":"确认"})");
    fx.WriteLocalFile("generic.json", R"({"テスト":"测试","こんにちは":"你好","[__split__]前半":"前段","[__split__]後半":"后段"})");
    fx.WriteLocalFile("generic.split.json", R"({"前半":"前段","後半":"后段"})");
    fx.WriteLocalFile("genericTrans/demo.fmt.json", R"({"スコア:{0}":"得分:{0}"})");
    fx.WriteLocalFile("resource/story_01.txt", "translated adv script");

    State::LoadAllDictionaries(fx.TempDir(), fx.LocalFilesDir());
    RegisterTextClasses(rt);

    const int count = Text::InstallHooks();
    CHECK(count == 9);
    CHECK(host.GetDuplicateHookCount() == 0);
    // ICF check: only 2-arg SetText installed, NOT 1-arg, and OnDownloadProgress skipped!
    CHECK(host.HasHook("TMPro.TMP_Text.SetText(string,bool)"));
    CHECK(!host.HasHook("TMPro.TMP_Text.SetText(string)"));
    CHECK(!host.HasHook("Octo.OnDownloadProgress.Invoke"));

    auto* uguiCls = rt.FindClass("Unity.TextMeshPro.dll", "TMPro", "TextMeshProUGUI");
    auto* label = rt.NewObject(uguiCls);

    // i18n hit
    using I18nFn = void (*)(void*, Il2CppString*, Il2CppString*, const MethodInfo*);
    auto i18nDetour = host.GetDetour<I18nFn>("Qua.UI.I18n.SetValue");
    CHECK(i18nDetour != nullptr);
    i18nDetour(nullptr, rt.NewString("ui.ok"), rt.NewString("OK"), nullptr);
    CHECK(TextTestEnv::lastI18nVal == "确认");

    // TMP_Text.set_text: generic exact + split + fmt
    using SetTextFn = void (*)(void*, Il2CppString*, const MethodInfo*);
    auto setTextDetour = host.GetDetour<SetTextFn>("TMPro.TMP_Text.set_text");
    setTextDetour(label, rt.NewString("こんにちは"), nullptr);
    CHECK(TextTestEnv::lastTmpText == "你好");

    setTextDetour(label, rt.NewString("<color=#fff>前半</color>後半"), nullptr);
    CHECK(TextTestEnv::lastTmpText == "<color=#fff>前段</color>后段");

    setTextDetour(label, rt.NewString("スコア:123"), nullptr);
    CHECK(TextTestEnv::lastTmpText == "得分:123");

    // TMP_Text.SetText(string, bool)
    using SetText2Fn = void (*)(void*, Il2CppString*, bool, const MethodInfo*);
    auto setText2Detour = host.GetDetour<SetText2Fn>("TMPro.TMP_Text.SetText(string,bool)");
    setText2Detour(label, rt.NewString("テスト"), true, nullptr);
    CHECK(TextTestEnv::lastSetText2Text == "测试");
    CHECK(TextTestEnv::lastSetText2Sync == true);

    // Awake re-entrancy guard: writes translated text directly via cached set_text once.
    rt.WriteField<Il2CppString*>(label, "m_text", rt.NewString("テスト"));
    TextTestEnv::tmpSetTextCallCount = 0;
    using AwakeFn = void (*)(void*, const MethodInfo*);
    auto awakeDetour = host.GetDetour<AwakeFn>("TMPro.TextMeshProUGUI.Awake");
    awakeDetour(label, nullptr);
    CHECK(TextTestEnv::lastTmpText == "测试");
    CHECK(TextTestEnv::tmpSetTextCallCount == 1);
    CHECK(TextTestEnv::awakeCallCount == 1);

    // SetCharArray with set_text hook installed
    using SetCharArrayFn = void (*)(void*, Il2CppArray*, int32_t, int32_t, const MethodInfo*);
    auto setCharDetour = host.GetDetour<SetCharArrayFn>("TMPro.TMP_Text.SetCharArray");
    const std::u16string u16 = u"テスト";
    auto* charArr = rt.NewArrayFrom<char16_t>(rt.Int32Class(), std::span<const char16_t>(u16.data(), u16.size()));
    TextTestEnv::lastTmpText.clear();
    setCharDetour(label, charArr, 0, static_cast<int32_t>(u16.size()), nullptr);
    CHECK(TextTestEnv::lastTmpText == "测试");

    // OctoResourceLoader: hit, miss, traversal blocked
    auto* cbCls = rt.FindClass("mscorlib.dll", "System", "Action`2");
    auto* cbObj = rt.NewObject(cbCls);
    using OctoFn = void (*)(void*, Il2CppString*, void*, void*, const MethodInfo*);
    auto octoDetour = host.GetDetour<OctoFn>("Octo.Loader.OctoResourceLoader.LoadFromCacheOrDownload");

    octoDetour(nullptr, rt.NewString("story_01.txt"), cbObj, nullptr, nullptr);
    CHECK(TextTestEnv::octoCallbackCount == 1);
    CHECK(TextTestEnv::lastOctoCallbackText == "translated adv script");

    octoDetour(nullptr, rt.NewString("missing.txt"), cbObj, nullptr, nullptr);
    CHECK(TextTestEnv::octoCallbackCount == 1);
    CHECK(TextTestEnv::lastOctoFallbackName == "missing.txt");

    for (const char* bad : {"../story_01.txt", "/story_01.txt", "C:/story_01.txt", R"(sub\..\story_01.txt)"}) {
        octoDetour(nullptr, rt.NewString(bad), cbObj, nullptr, nullptr);
        CHECK(TextTestEnv::octoCallbackCount == 1);
        CHECK(TextTestEnv::lastOctoFallbackName == bad);
    }

    // Config flag off bypasses Octo translation
    SetConfigFlag("adv_resource_translation", false);
    TextTestEnv::lastOctoFallbackName.clear();
    octoDetour(nullptr, rt.NewString("story_01.txt"), cbObj, nullptr, nullptr);
    CHECK(TextTestEnv::octoCallbackCount == 1);
    CHECK(TextTestEnv::lastOctoFallbackName == "story_01.txt");
    SetConfigFlag("adv_resource_translation", true);

    Text::Reset();
    State::ClearAll();
    activeRt = nullptr;
    std::cout << "[PASS] TestTextHooks\n";
}

// Standalone test for SetCharArray when set_text hook is NOT installed.
void TestSetCharArrayWithoutSetTextHook() {
    FakeIl2CppFixture fx("core_setchararray_fallback");
    auto& rt = fx.Il2Cpp();
    auto& host = fx.Host();
    activeRt = &rt;
    TextTestEnv::Reset();

    fx.WriteLocalFile("localization.json", R"({"ui.dummy":"占位"})");
    fx.WriteLocalFile("generic.json", R"({"テスト":"测试"})");
    State::LoadAllDictionaries(fx.TempDir(), fx.LocalFilesDir());

    auto* tmpCls = rt.AddClass("Unity.TextMeshPro.dll", "TMPro", "TMP_Text");
    rt.AddField(tmpCls, "m_text", "System.String", 0xE0);
    rt.AddMethod(tmpCls, MethodSpec{
        .name = "set_text",
        .paramTypes = {"System.String"},
        .methodPointer = reinterpret_cast<void*>(&TextTestEnv::TMP_set_text),
    });
    rt.AddMethod(tmpCls, MethodSpec{
        .name = "SetCharArray",
        .paramTypes = {"System.Char[]", "System.Int32", "System.Int32"},
        .methodPointer = reinterpret_cast<void*>(&TextTestEnv::TMP_SetCharArray),
    });
    // Temporarily rename set_text hook target? Instead install hooks without set_text hookable:
    // Actually Text::InstallHooks() resolves set_text; give a separate mock where set_text hook returns duplicate.
    auto* setTextMtd = Il2Cpp::FindMethod(tmpCls, "set_text", 1);
    void* dummyOrig = nullptr;
    // Pre-occupy set_text target address so hook registration fails for set_text, while SetCharArray succeeds!
    CHECK(host.GetHost().registerHook(host.GetHost().context, "preoccupy", Il2Cpp::MethodPointer(setTextMtd),
                                      reinterpret_cast<void*>(&TextTestEnv::UGUI_Awake), &dummyOrig) == GKM_PLUGIN_OK);

    const int installed = Text::InstallHooks();
    CHECK(installed == 1); // Only SetCharArray installed!

    auto* label = rt.NewObject(tmpCls);
    using SetCharArrayFn = void (*)(void*, Il2CppArray*, int32_t, int32_t, const MethodInfo*);
    auto setCharDetour = host.GetDetour<SetCharArrayFn>("TMPro.TMP_Text.SetCharArray");
    const std::u16string u16 = u"テスト";
    auto* charArr = rt.NewArrayFrom<char16_t>(rt.Int32Class(), std::span<const char16_t>(u16.data(), u16.size()));
    setCharDetour(label, charArr, 0, static_cast<int32_t>(u16.size()), nullptr);
    CHECK(TextTestEnv::lastTmpText == "测试");

    Text::Reset();
    State::ClearAll();
    activeRt = nullptr;
    std::cout << "[PASS] TestSetCharArrayWithoutSetTextHook\n";
}

// ============================================================================
// 2. Master Hooks Tests
// ============================================================================
namespace MasterTestEnv {

struct ReadOnlySpanByte {
    const uint8_t* data;
    int32_t length;
};

int mergeFromCalls = 0;

void MergeFromWrong(void*, void*, bool, void*, const MethodInfo*) {
    CHECK(false && "Wrong MergeFrom overload hooked instead of ReadOnlySpan<byte>!");
}

void MergeFrom(void*, ReadOnlySpanByte, bool, void*, const MethodInfo*) {
    ++mergeFromCalls;
}

int32_t Master_get_Category(void* self, const MethodInfo*) {
    return activeRt->ReadField<int32_t>(reinterpret_cast<Il2CppObject*>(self), "category_");
}
Il2CppString* Master_get_Id(void* self, const MethodInfo*) {
    return activeRt->ReadField<Il2CppString*>(reinterpret_cast<Il2CppObject*>(self), "id_");
}
Il2CppString* Master_get_Name(void* self, const MethodInfo*) {
    return activeRt->ReadField<Il2CppString*>(reinterpret_cast<Il2CppObject*>(self), "name_");
}
void Master_set_Name(void* self, Il2CppString* v, const MethodInfo*) {
    activeRt->WriteField<Il2CppString*>(reinterpret_cast<Il2CppObject*>(self), "name_", v);
}
void* Master_get_Tags(void* self, const MethodInfo*) {
    return activeRt->ReadField<void*>(reinterpret_cast<Il2CppObject*>(self), "tags_");
}
void Master_set_Tags(void* self, void* v, const MethodInfo*) {
    activeRt->WriteField<void*>(reinterpret_cast<Il2CppObject*>(self), "tags_", v);
}
void* Master_get_Detail(void* self, const MethodInfo*) {
    return activeRt->ReadField<void*>(reinterpret_cast<Il2CppObject*>(self), "detail_");
}
void* Master_get_Descriptions(void* self, const MethodInfo*) {
    return activeRt->ReadField<void*>(reinterpret_cast<Il2CppObject*>(self), "descriptions_");
}

Il2CppString* Obj_get_Text(void* self, const MethodInfo*) {
    return activeRt->ReadField<Il2CppString*>(reinterpret_cast<Il2CppObject*>(self), "text_");
}
void Obj_set_Text(void* self, Il2CppString* v, const MethodInfo*) {
    activeRt->WriteField<Il2CppString*>(reinterpret_cast<Il2CppObject*>(self), "text_", v);
}

int32_t List_get_Count(void* self, const MethodInfo*) {
    return activeRt->ReadField<int32_t>(reinterpret_cast<Il2CppObject*>(self), "_size");
}
void* List_get_Item(void* self, int32_t idx, const MethodInfo*) {
    auto* arr = activeRt->ReadField<Il2CppArray*>(reinterpret_cast<Il2CppObject*>(self), "_items");
    return arr->vector[idx];
}
void List_Add(void* self, void* item, const MethodInfo*) {
    auto* obj = reinterpret_cast<Il2CppObject*>(self);
    auto* arr = activeRt->ReadField<Il2CppArray*>(obj, "_items");
    int32_t size = activeRt->ReadField<int32_t>(obj, "_size");
    if (!arr || static_cast<uintptr_t>(size) >= arr->maxLength) {
        auto* grown = activeRt->NewArray(activeRt->ObjectClass(), static_cast<size_t>(size + 4));
        if (arr && size > 0) {
            std::memcpy(grown->vector, arr->vector, static_cast<size_t>(size) * sizeof(void*));
        }
        arr = grown;
        activeRt->WriteField<Il2CppArray*>(obj, "_items", arr);
    }
    arr->vector[size] = item;
    activeRt->WriteField<int32_t>(obj, "_size", size + 1);
}
void List_ctor(void* self, const MethodInfo*) {
    auto* obj = reinterpret_cast<Il2CppObject*>(self);
    activeRt->WriteField<Il2CppArray*>(obj, "_items", activeRt->NewArray(activeRt->ObjectClass(), 4));
    activeRt->WriteField<int32_t>(obj, "_size", 0);
}

uintptr_t WeakNew(void* obj, bool) {
    return activeRt->GetApiTable().gchandle_new_weakref(reinterpret_cast<Il2CppObject*>(obj), false);
}
void* WeakTarget(uintptr_t handle) {
    return activeRt->GetApiTable().gchandle_get_target(handle);
}
void WeakRelease(uintptr_t handle) {
    activeRt->GetApiTable().gchandle_free(handle);
}

} // namespace MasterTestEnv

void TestMasterHooks() {
    FakeIl2CppFixture fx("core_master_hooks");
    auto& rt = fx.Il2Cpp();
    auto& host = fx.Host();
    activeRt = &rt;
    MasterTestEnv::mergeFromCalls = 0;

    fx.WriteLocalFile("masterTrans/ProduceCard.json", R"({
        "rules": {
            "primaryKeys": ["category", "id"]
        },
        "data": [
            {
                "category": "CardCategory_Active",
                "id": "card_01",
                "name": "translated card",
                "tags": ["tagA", "tagB"],
                "detail": { "text": "nested desc" },
                "descriptions": [
                    { "text": "seg zero" },
                    { "text": "seg one" }
                ]
            }
        ]
    })");

    State::LoadAllDictionaries(fx.TempDir(), fx.LocalFilesDir());
    CHECK(State::Master().TableCount() == 1);

    // Register all 5 4-arg MessageExtensions.MergeFrom overloads with byte[] FIRST
    // and ReadOnlySpan<System.Byte> LAST to guard against ambiguous wildcard selection.
    auto* meCls = rt.AddClass("Google.Protobuf.dll", "Google.Protobuf", "MessageExtensions");
    rt.AddMethod(meCls, MethodSpec{
        .name = "MergeFrom",
        .paramTypes = {
            "Google.Protobuf.IMessage",
            "System.Byte[]",
            "System.Boolean",
            "Google.Protobuf.ExtensionRegistry",
        },
        .methodPointer = reinterpret_cast<void*>(&MasterTestEnv::MergeFromWrong),
        .isStatic = true,
    });
    rt.AddMethod(meCls, MethodSpec{
        .name = "MergeFrom",
        .paramTypes = {
            "Google.Protobuf.IMessage",
            "Google.Protobuf.ByteString",
            "System.Boolean",
            "Google.Protobuf.ExtensionRegistry",
        },
        .methodPointer = reinterpret_cast<void*>(&MasterTestEnv::MergeFromWrong),
        .isStatic = true,
    });
    rt.AddMethod(meCls, MethodSpec{
        .name = "MergeFrom",
        .paramTypes = {
            "Google.Protobuf.IMessage",
            "System.IO.Stream",
            "System.Boolean",
            "Google.Protobuf.ExtensionRegistry",
        },
        .methodPointer = reinterpret_cast<void*>(&MasterTestEnv::MergeFromWrong),
        .isStatic = true,
    });
    rt.AddMethod(meCls, MethodSpec{
        .name = "MergeFrom",
        .paramTypes = {
            "Google.Protobuf.IMessage",
            "System.Buffers.ReadOnlySequence<System.Byte>",
            "System.Boolean",
            "Google.Protobuf.ExtensionRegistry",
        },
        .methodPointer = reinterpret_cast<void*>(&MasterTestEnv::MergeFromWrong),
        .isStatic = true,
    });
    rt.AddMethod(meCls, MethodSpec{
        .name = "MergeFrom",
        .paramTypes = {
            "Google.Protobuf.IMessage",
            "System.ReadOnlySpan<System.Byte>",
            "System.Boolean",
            "Google.Protobuf.ExtensionRegistry",
        },
        .methodPointer = reinterpret_cast<void*>(&MasterTestEnv::MergeFrom),
        .isStatic = true,
    });

    auto* enumCls = rt.AddEnum("Assembly-CSharp.dll", "Campus.Common.Proto.Client.Enums", "CardCategory");
    auto* fActive = rt.AddStaticField(enumCls, "Active", "Campus.Common.Proto.Client.Enums.CardCategory", sizeof(int32_t));
    int32_t activeVal = 2;
    rt.SetStaticFieldValueRaw(fActive, &activeVal, sizeof(activeVal));

    auto* segCls = rt.AddClass("Assembly-CSharp.dll", "Campus.Common.Proto.Client.Common", "ProduceDescriptionSegment");
    rt.AddField(segCls, "text_", "System.String");
    rt.AddMethod(segCls, MethodSpec{.name = "get_Text", .returnType = "System.String",
                                    .methodPointer = reinterpret_cast<void*>(&MasterTestEnv::Obj_get_Text)});
    rt.AddMethod(segCls, MethodSpec{.name = "set_Text", .paramTypes = {"System.String"},
                                    .methodPointer = reinterpret_cast<void*>(&MasterTestEnv::Obj_set_Text)});

    auto* detailCls = rt.AddClass("Assembly-CSharp.dll", "Campus.Common.Proto.Client.Common", "DetailObj");
    rt.AddField(detailCls, "text_", "System.String");
    rt.AddMethod(detailCls, MethodSpec{.name = "get_Text", .returnType = "System.String",
                                       .methodPointer = reinterpret_cast<void*>(&MasterTestEnv::Obj_get_Text)});
    rt.AddMethod(detailCls, MethodSpec{.name = "set_Text", .paramTypes = {"System.String"},
                                       .methodPointer = reinterpret_cast<void*>(&MasterTestEnv::Obj_set_Text)});

    auto* listCls = rt.AddClass("mscorlib.dll", "System.Collections.Generic", "List`1");
    rt.AddMethod(listCls, MethodSpec{.name = ".ctor",
                                     .methodPointer = reinterpret_cast<void*>(&MasterTestEnv::List_ctor)});
    rt.AddMethod(listCls, MethodSpec{.name = "get_Count", .returnType = "System.Int32",
                                     .methodPointer = reinterpret_cast<void*>(&MasterTestEnv::List_get_Count)});
    rt.AddMethod(listCls, MethodSpec{.name = "get_Item", .returnType = "System.Object",
                                     .paramTypes = {"System.Int32"},
                                     .methodPointer = reinterpret_cast<void*>(&MasterTestEnv::List_get_Item)});
    rt.AddMethod(listCls, MethodSpec{.name = "Add", .paramTypes = {"System.Object"},
                                     .methodPointer = reinterpret_cast<void*>(&MasterTestEnv::List_Add)});

    // Distinct RepeatedField`1 class to verify SetStringListField preserves protobuf collection type.
    auto* repeatedCls = rt.AddClass("Google.Protobuf.dll", "Google.Protobuf.Collections", "RepeatedField`1");
    rt.AddMethod(repeatedCls, MethodSpec{.name = ".ctor",
                                         .methodPointer = reinterpret_cast<void*>(&MasterTestEnv::List_ctor)});
    rt.AddMethod(repeatedCls, MethodSpec{.name = "get_Count", .returnType = "System.Int32",
                                         .methodPointer = reinterpret_cast<void*>(&MasterTestEnv::List_get_Count)});
    rt.AddMethod(repeatedCls, MethodSpec{.name = "get_Item", .returnType = "System.Object",
                                         .paramTypes = {"System.Int32"},
                                         .methodPointer = reinterpret_cast<void*>(&MasterTestEnv::List_get_Item)});
    rt.AddMethod(repeatedCls, MethodSpec{.name = "Add", .paramTypes = {"System.Object"},
                                         .methodPointer = reinterpret_cast<void*>(&MasterTestEnv::List_Add)});

    auto* cardCls = rt.AddClass("Assembly-CSharp.dll", "Campus.Common.Proto.Client.Master", "ProduceCard");
    rt.AddField(cardCls, "category_", "Campus.Common.Proto.Client.Enums.CardCategory");
    rt.AddField(cardCls, "id_", "System.String");
    rt.AddField(cardCls, "name_", "System.String");
    rt.AddField(cardCls, "tags_", "System.Object");
    rt.AddField(cardCls, "detail_", "System.Object");
    rt.AddField(cardCls, "descriptions_", "System.Object");
    rt.AddMethod(cardCls, MethodSpec{.name = "get_Category",
                                     .returnType = "Campus.Common.Proto.Client.Enums.CardCategory",
                                     .methodPointer = reinterpret_cast<void*>(&MasterTestEnv::Master_get_Category)});
    rt.AddMethod(cardCls, MethodSpec{.name = "get_Id", .returnType = "System.String",
                                     .methodPointer = reinterpret_cast<void*>(&MasterTestEnv::Master_get_Id)});
    rt.AddMethod(cardCls, MethodSpec{.name = "get_Name", .returnType = "System.String",
                                     .methodPointer = reinterpret_cast<void*>(&MasterTestEnv::Master_get_Name)});
    rt.AddMethod(cardCls, MethodSpec{.name = "set_Name", .paramTypes = {"System.String"},
                                     .methodPointer = reinterpret_cast<void*>(&MasterTestEnv::Master_set_Name)});
    rt.AddMethod(cardCls, MethodSpec{.name = "get_Tags", .returnType = "System.Object",
                                     .methodPointer = reinterpret_cast<void*>(&MasterTestEnv::Master_get_Tags)});
    rt.AddMethod(cardCls, MethodSpec{.name = "set_Tags", .paramTypes = {"System.Object"},
                                     .methodPointer = reinterpret_cast<void*>(&MasterTestEnv::Master_set_Tags)});
    rt.AddMethod(cardCls, MethodSpec{.name = "get_Detail", .returnType = "System.Object",
                                     .methodPointer = reinterpret_cast<void*>(&MasterTestEnv::Master_get_Detail)});
    rt.AddMethod(cardCls, MethodSpec{.name = "get_Descriptions", .returnType = "System.Object",
                                     .methodPointer = reinterpret_cast<void*>(&MasterTestEnv::Master_get_Descriptions)});

    // Configure DescriptionOrigins for this master row.
    GakumasLocal::DescriptionOrigins::Configure(
        {"ProduceCard|CardCategory_Active|card_01|descriptions"},
        GakumasLocal::DescriptionOrigins::RuntimeOps{
            &MasterTestEnv::WeakNew,
            &MasterTestEnv::WeakTarget,
            &MasterTestEnv::WeakRelease,
            nullptr,
        }
    );

    auto* card = rt.NewObject(cardCls);
    rt.WriteField<int32_t>(card, "category_", activeVal);
    rt.WriteField<Il2CppString*>(card, "id_", rt.NewString("card_01"));
    rt.WriteField<Il2CppString*>(card, "name_", rt.NewString("jp name"));
    auto* initTags = rt.NewList<Il2CppString*>(repeatedCls, rt.StringClass(), {});
    rt.WriteField<Il2CppObject*>(card, "tags_", initTags);
    auto* detail = rt.NewObject(detailCls);
    rt.WriteField<Il2CppString*>(detail, "text_", rt.NewString("jp detail"));
    rt.WriteField<Il2CppObject*>(card, "detail_", detail);
    auto* seg0 = rt.NewObject(segCls);
    auto* seg1 = rt.NewObject(segCls);
    Il2CppObject* segPtrs[2] = {seg0, seg1};
    auto* descList = rt.NewList<Il2CppObject*>(listCls, segCls, segPtrs);
    rt.WriteField<Il2CppObject*>(card, "descriptions_", descList);

    CHECK(Master::InstallHooks() == 1);
    using MergeFn = void (*)(void*, MasterTestEnv::ReadOnlySpanByte, bool, void*, const MethodInfo*);
    auto mergeDetour = host.GetDetour<MergeFn>("Google.Protobuf.MessageExtensions.MergeFrom");
    CHECK(mergeDetour != nullptr);
    const auto meRec = host.FindHookByName("Google.Protobuf.MessageExtensions.MergeFrom");
    CHECK(meRec.has_value() && meRec->target == reinterpret_cast<void*>(&MasterTestEnv::MergeFrom));
    CHECK(!host.HasLogContaining("Ambiguous IL2CPP method lookup", GKM_PLUGIN_LOG_WARN));
    const uint8_t dummyBytes[4] = {1, 2, 3, 4};
    mergeDetour(card, MasterTestEnv::ReadOnlySpanByte{dummyBytes, 4}, true, nullptr, nullptr);
    CHECK(MasterTestEnv::mergeFromCalls == 1);

    CHECK(rt.ReadStringUtf8(rt.ReadField<Il2CppString*>(card, "name_")) == "translated card");
    CHECK(rt.ReadStringUtf8(rt.ReadField<Il2CppString*>(detail, "text_")) == "nested desc");
    CHECK(rt.ReadStringUtf8(rt.ReadField<Il2CppString*>(seg0, "text_")) == "seg zero");
    CHECK(rt.ReadStringUtf8(rt.ReadField<Il2CppString*>(seg1, "text_")) == "seg one");

    auto* newTags = rt.ReadField<Il2CppObject*>(card, "tags_");
    CHECK(newTags != nullptr && newTags != initTags);
    CHECK(newTags->klass == repeatedCls);
    CHECK(MasterTestEnv::List_get_Count(newTags, nullptr) == 2);
    CHECK(rt.ReadStringUtf8(reinterpret_cast<Il2CppString*>(MasterTestEnv::List_get_Item(newTags, 0, nullptr))) == "tagA");
    CHECK(rt.ReadStringUtf8(reinterpret_cast<Il2CppString*>(MasterTestEnv::List_get_Item(newTags, 1, nullptr))) == "tagB");

    // Verify DescriptionOrigins recorded both segments with exact owner & indices.
    const auto sources = GakumasLocal::DescriptionOrigins::Resolve({seg0, seg1});
    CHECK(sources.size() == 2);
    CHECK(sources[0].owner == "ProduceCard|CardCategory_Active|card_01|descriptions");
    CHECK(sources[0].index == 0);
    CHECK(sources[1].owner == "ProduceCard|CardCategory_Active|card_01|descriptions");
    CHECK(sources[1].index == 1);

    // Direct RegisterDescriptionList check.
    Master::RegisterDescriptionList(card, "ProduceCard", "descriptions", descList);

    GakumasLocal::DescriptionOrigins::Reset();
    Master::Reset();
    State::ClearAll();
    activeRt = nullptr;
    std::cout << "[PASS] TestMasterHooks\n";
}

// ============================================================================
// 3. Font Hooks Tests
// ============================================================================
namespace FontTestEnv {

int loadBundleCalls = 0;
int clearDataCalls = 0;
int propChangedCalls = 0;
int applyCalls = 0;
std::vector<bool> uploadModes;
Il2CppObject* bundleObj = nullptr;
Il2CppObject* reqObj = nullptr;
Il2CppObject* replaceFontObj = nullptr;
Il2CppObject* atlasTexObj = nullptr;
Il2CppObject* glyphListObj = nullptr;
bool failBundleLoad = false;

void Reset() {
    loadBundleCalls = 0;
    clearDataCalls = 0;
    propChangedCalls = 0;
    applyCalls = 0;
    uploadModes.clear();
    failBundleLoad = false;
}

bool Obj_IsNativeObjectAlive(void* obj, const MethodInfo*) {
    return obj && activeRt->IsNativeAlive(reinterpret_cast<Il2CppObject*>(obj));
}
int32_t Obj_GetInstanceID(void* obj, const MethodInfo*) {
    return activeRt->ReadField<int32_t>(reinterpret_cast<Il2CppObject*>(obj), "instanceId");
}
Il2CppString* Obj_get_name(void* obj, const MethodInfo*) {
    return activeRt->ReadField<Il2CppString*>(reinterpret_cast<Il2CppObject*>(obj), "name");
}

void* Bundle_LoadFromFileAsync(Il2CppString*, const MethodInfo*) {
    ++loadBundleCalls;
    return failBundleLoad ? nullptr : reqObj;
}
void* Req_get_assetBundle(void*, const MethodInfo*) {
    return bundleObj;
}
Il2CppArray* Bundle_GetAllAssetNames(void*, const MethodInfo*) {
    Il2CppString* s = activeRt->NewString("assets/fonts/gkamszhfontmix.otf");
    Il2CppString* arr[1] = {s};
    return activeRt->NewArrayFrom<Il2CppString*>(activeRt->StringClass(), arr);
}
void* Bundle_LoadAsset_Internal(void*, Il2CppString*, void*, const MethodInfo*) {
    return replaceFontObj;
}

void* TMP_get_font(void* self, const MethodInfo*) {
    return activeRt->ReadField<void*>(reinterpret_cast<Il2CppObject*>(self), "font");
}
void TMP_set_font(void* self, void* f, const MethodInfo*) {
    activeRt->WriteField<void*>(reinterpret_cast<Il2CppObject*>(self), "font", f);
}
void FontAsset_set_sourceFontFile(void* self, void* f, const MethodInfo*) {
    activeRt->WriteField<void*>(reinterpret_cast<Il2CppObject*>(self), "sourceFont", f);
}
void FontAsset_set_popMode(void* self, int32_t m, const MethodInfo*) {
    activeRt->WriteField<int32_t>(reinterpret_cast<Il2CppObject*>(self), "popMode", m);
}
void FontAsset_set_multiAtlas(void* self, bool v, const MethodInfo*) {
    activeRt->WriteField<bool>(reinterpret_cast<Il2CppObject*>(self), "multiAtlas", v);
}
void FontAsset_ClearFontAssetData(void*, bool, const MethodInfo*) {
    ++clearDataCalls;
}
int32_t FontAsset_get_atlasWidth(void* self, const MethodInfo*) {
    return activeRt->ReadField<int32_t>(reinterpret_cast<Il2CppObject*>(self), "atlasW");
}
void FontAsset_set_atlasWidth(void* self, int32_t w, const MethodInfo*) {
    activeRt->WriteField<int32_t>(reinterpret_cast<Il2CppObject*>(self), "atlasW", w);
}
void FontAsset_set_atlasHeight(void* self, int32_t h, const MethodInfo*) {
    activeRt->WriteField<int32_t>(reinterpret_cast<Il2CppObject*>(self), "atlasH", h);
}
int32_t FontAsset_get_atlasTextureCount(void*, const MethodInfo*) {
    return 1;
}
Il2CppArray* FontAsset_get_atlasTextures(void*, const MethodInfo*) {
    Il2CppObject* arr[1] = {atlasTexObj};
    return activeRt->NewArrayFrom<Il2CppObject*>(activeRt->ObjectClass(), arr);
}
void* FontAsset_get_glyphTable(void*, const MethodInfo*) {
    return glyphListObj;
}
void EventMgr_OnChanged(bool, void*, const MethodInfo*) {
    ++propChangedCalls;
}
void FontEngine_SetUploadMode(bool mode, const MethodInfo*) {
    uploadModes.push_back(mode);
}
void Tex_Apply(void*, bool, bool, const MethodInfo*) {
    ++applyCalls;
}

using TryAddFn = bool (*)(void*, uint32_t, void**, const MethodInfo*);
TryAddFn tryAddDetourRef = nullptr;
void* rebuildAssetRef = nullptr;

void UpdateManager_DoRebuilds(void*, const MethodInfo*) {
    void* ch = nullptr;
    CHECK(tryAddDetourRef(rebuildAssetRef, 0x4E2D, &ch, nullptr) == true);
}

bool FontAsset_TryAddChar(void*, uint32_t, void**, const MethodInfo*) {
    const int32_t size = activeRt->ReadField<int32_t>(glyphListObj, "_size");
    activeRt->WriteField<int32_t>(glyphListObj, "_size", size + 1);
    return true;
}

} // namespace FontTestEnv

void TestFontHooks() {
    FakeIl2CppFixture fx("core_font_hooks");
    auto& rt = fx.Il2Cpp();
    auto& host = fx.Host();
    activeRt = &rt;
    FontTestEnv::Reset();

    auto* objCls = rt.AddClass("UnityEngine.CoreModule.dll", "UnityEngine", "Object");
    rt.AddField(objCls, "instanceId", "System.Int32");
    rt.AddField(objCls, "name", "System.String");
    rt.AddMethod(objCls, MethodSpec{.name = "IsNativeObjectAlive", .returnType = "System.Boolean",
                                    .paramTypes = {"UnityEngine.Object"},
                                    .methodPointer = reinterpret_cast<void*>(&FontTestEnv::Obj_IsNativeObjectAlive),
                                    .isStatic = true});
    rt.AddMethod(objCls, MethodSpec{.name = "GetInstanceID", .returnType = "System.Int32",
                                    .methodPointer = reinterpret_cast<void*>(&FontTestEnv::Obj_GetInstanceID)});
    rt.AddMethod(objCls, MethodSpec{.name = "get_name", .returnType = "System.String",
                                    .methodPointer = reinterpret_cast<void*>(&FontTestEnv::Obj_get_name)});

    auto* texCls = rt.AddClass("UnityEngine.CoreModule.dll", "UnityEngine", "Texture2D", objCls);
    rt.AddMethod(texCls, MethodSpec{.name = "Apply", .paramTypes = {"System.Boolean", "System.Boolean"},
                                    .methodPointer = reinterpret_cast<void*>(&FontTestEnv::Tex_Apply)});

    auto* bundleCls = rt.AddClass("UnityEngine.AssetBundleModule.dll", "UnityEngine", "AssetBundle", objCls);
    rt.AddMethod(bundleCls, MethodSpec{.name = "LoadFromFileAsync",
                                       .paramTypes = {"System.String"},
                                       .methodPointer = reinterpret_cast<void*>(&FontTestEnv::Bundle_LoadFromFileAsync),
                                       .isStatic = true});
    rt.AddMethod(bundleCls, MethodSpec{.name = "GetAllAssetNames",
                                       .methodPointer = reinterpret_cast<void*>(&FontTestEnv::Bundle_GetAllAssetNames)});
    rt.AddMethod(bundleCls, MethodSpec{.name = "LoadAsset_Internal",
                                       .paramTypes = {"System.String", "System.Type"},
                                       .methodPointer = reinterpret_cast<void*>(&FontTestEnv::Bundle_LoadAsset_Internal)});

    auto* reqCls = rt.AddClass("UnityEngine.AssetBundleModule.dll", "UnityEngine", "AssetBundleCreateRequest");
    rt.AddMethod(reqCls, MethodSpec{.name = "get_assetBundle",
                                    .methodPointer = reinterpret_cast<void*>(&FontTestEnv::Req_get_assetBundle)});

    auto* fontCls = rt.AddClass("UnityEngine.TextRenderingModule.dll", "UnityEngine", "Font", objCls);
    auto* tmpCls = rt.AddClass("Unity.TextMeshPro.dll", "TMPro", "TMP_Text", objCls);
    rt.AddField(tmpCls, "font", "System.Object");
    rt.AddMethod(tmpCls, MethodSpec{.name = "get_font",
                                    .methodPointer = reinterpret_cast<void*>(&FontTestEnv::TMP_get_font)});
    rt.AddMethod(tmpCls, MethodSpec{.name = "set_font", .paramTypes = {"System.Object"},
                                    .methodPointer = reinterpret_cast<void*>(&FontTestEnv::TMP_set_font)});

    auto* faCls = rt.AddClass("Unity.TextMeshPro.dll", "TMPro", "TMP_FontAsset", objCls);
    rt.AddField(faCls, "sourceFont", "System.Object");
    rt.AddField(faCls, "popMode", "System.Int32");
    rt.AddField(faCls, "multiAtlas", "System.Boolean");
    rt.AddField(faCls, "atlasW", "System.Int32");
    rt.AddField(faCls, "atlasH", "System.Int32");
    rt.AddMethod(faCls, MethodSpec{.name = "set_sourceFontFile", .paramTypes = {"System.Object"},
                                   .methodPointer = reinterpret_cast<void*>(&FontTestEnv::FontAsset_set_sourceFontFile)});
    rt.AddMethod(faCls, MethodSpec{.name = "set_atlasPopulationMode", .paramTypes = {"TMPro.AtlasPopulationMode"},
                                   .methodPointer = reinterpret_cast<void*>(&FontTestEnv::FontAsset_set_popMode)});
    rt.AddMethod(faCls, MethodSpec{.name = "set_isMultiAtlasTexturesEnabled", .paramTypes = {"System.Boolean"},
                                   .methodPointer = reinterpret_cast<void*>(&FontTestEnv::FontAsset_set_multiAtlas)});
    rt.AddMethod(faCls, MethodSpec{.name = "ClearFontAssetData", .paramTypes = {"System.Boolean"},
                                   .methodPointer = reinterpret_cast<void*>(&FontTestEnv::FontAsset_ClearFontAssetData)});
    rt.AddMethod(faCls, MethodSpec{.name = "get_atlasWidth", .returnType = "System.Int32",
                                   .methodPointer = reinterpret_cast<void*>(&FontTestEnv::FontAsset_get_atlasWidth)});
    rt.AddMethod(faCls, MethodSpec{.name = "set_atlasWidth", .paramTypes = {"System.Int32"},
                                   .methodPointer = reinterpret_cast<void*>(&FontTestEnv::FontAsset_set_atlasWidth)});
    rt.AddMethod(faCls, MethodSpec{.name = "set_atlasHeight", .paramTypes = {"System.Int32"},
                                   .methodPointer = reinterpret_cast<void*>(&FontTestEnv::FontAsset_set_atlasHeight)});
    rt.AddMethod(faCls, MethodSpec{.name = "get_atlasTextureCount", .returnType = "System.Int32",
                                   .methodPointer = reinterpret_cast<void*>(&FontTestEnv::FontAsset_get_atlasTextureCount)});
    rt.AddMethod(faCls, MethodSpec{.name = "get_atlasTextures",
                                   .methodPointer = reinterpret_cast<void*>(&FontTestEnv::FontAsset_get_atlasTextures)});
    rt.AddMethod(faCls, MethodSpec{.name = "get_glyphTable",
                                   .methodPointer = reinterpret_cast<void*>(&FontTestEnv::FontAsset_get_glyphTable)});
    rt.AddMethod(faCls, MethodSpec{.name = "TryAddCharacterInternal", .returnType = "System.Boolean",
                                   .paramTypes = {"System.UInt32", "TMPro.TMP_Character&"},
                                   .methodPointer = reinterpret_cast<void*>(&FontTestEnv::FontAsset_TryAddChar)});

    auto* emCls = rt.AddClass("Unity.TextMeshPro.dll", "TMPro", "TMPro_EventManager");
    rt.AddMethod(emCls, MethodSpec{.name = "ON_FONT_PROPERTY_CHANGED",
                                   .paramTypes = {"System.Boolean", "UnityEngine.Object"},
                                   .methodPointer = reinterpret_cast<void*>(&FontTestEnv::EventMgr_OnChanged),
                                   .isStatic = true});

    auto* feCls = rt.AddClass("UnityEngine.TextCoreFontEngineModule.dll", "UnityEngine.TextCore.LowLevel", "FontEngine");
    rt.AddMethod(feCls, MethodSpec{.name = "SetTextureUploadMode",
                                   .paramTypes = {"System.Boolean"},
                                   .methodPointer = reinterpret_cast<void*>(&FontTestEnv::FontEngine_SetUploadMode),
                                   .isStatic = true});

    auto* umCls = rt.AddClass("Unity.TextMeshPro.dll", "TMPro", "TMP_UpdateManager");
    rt.AddMethod(umCls, MethodSpec{.name = "DoRebuilds",
                                   .methodPointer = reinterpret_cast<void*>(&FontTestEnv::UpdateManager_DoRebuilds)});

    auto* listCls = rt.AddClass("mscorlib.dll", "System.Collections.Generic", "List`1");
    FontTestEnv::bundleObj = rt.NewObject(bundleCls);
    FontTestEnv::reqObj = rt.NewObject(reqCls);
    FontTestEnv::replaceFontObj = rt.NewObject(fontCls);
    rt.WriteField<int32_t>(FontTestEnv::replaceFontObj, "instanceId", 777);
    rt.SetNativeAlive(FontTestEnv::replaceFontObj, true);
    FontTestEnv::atlasTexObj = rt.NewObject(texCls);
    rt.WriteField<int32_t>(FontTestEnv::atlasTexObj, "instanceId", 888);
    rt.SetNativeAlive(FontTestEnv::atlasTexObj, true);
    FontTestEnv::glyphListObj = rt.NewList<void*>(listCls, rt.ObjectClass(), {});

    Font::SetLocalFilesDir(fx.LocalFilesDir());
    CHECK(Font::InstallHooks() == 2);

    // 1. Corrupt/missing bundle backoff
    auto* normalAsset = rt.NewObject(faCls);
    rt.WriteField<int32_t>(normalAsset, "instanceId", 100);
    rt.WriteField<Il2CppString*>(normalAsset, "name", rt.NewString("CampusMainSDF"));
    rt.WriteField<int32_t>(normalAsset, "atlasW", 2048);
    rt.WriteField<int32_t>(normalAsset, "atlasH", 2048);

    auto* label = rt.NewObject(tmpCls);
    rt.WriteField<void*>(label, "font", normalAsset);

    Font::UpdateFont(label);
    Font::UpdateFont(label);
    CHECK(FontTestEnv::loadBundleCalls == 0); // Missing file skipped cleanly without spamming!

    // Write bundle file & simulate LoadFromFileAsync failure -> retries once after ResetBackoff().
    fx.WriteLocalFile("gakumasassets", "corrupt");
    Font::ResetBackoff();
    FontTestEnv::failBundleLoad = true;
    Font::UpdateFont(label);
    Font::UpdateFont(label);
    CHECK(FontTestEnv::loadBundleCalls == 1);

    // 2. Numeric font campusalphanumeric skipped
    Font::ResetBackoff();
    FontTestEnv::failBundleLoad = false;
    auto* numericAsset = rt.NewObject(faCls);
    rt.WriteField<int32_t>(numericAsset, "instanceId", 200);
    rt.WriteField<Il2CppString*>(numericAsset, "name", rt.NewString("CampusAlphanumericSDF"));
    rt.WriteField<int32_t>(numericAsset, "atlasW", 1024);
    auto* numLabel = rt.NewObject(tmpCls);
    rt.WriteField<void*>(numLabel, "font", numericAsset);
    Font::UpdateFont(numLabel);
    CHECK(rt.ReadField<void*>(numLabel, "font") == numericAsset);
    CHECK(rt.ReadField<void*>(numericAsset, "sourceFont") == nullptr);
    CHECK(FontTestEnv::clearDataCalls == 0);

    // 3. Normal font upgraded to 4096 multi-atlas dynamic font
    Font::UpdateFont(label);
    CHECK(rt.ReadField<void*>(normalAsset, "sourceFont") == FontTestEnv::replaceFontObj);
    CHECK(rt.ReadField<int32_t>(normalAsset, "popMode") == 1);
    CHECK(rt.ReadField<bool>(normalAsset, "multiAtlas") == true);
    CHECK(rt.ReadField<int32_t>(normalAsset, "atlasW") == 4096);
    CHECK(rt.ReadField<int32_t>(normalAsset, "atlasH") == 4096);
    CHECK(FontTestEnv::clearDataCalls == 1);
    CHECK(FontTestEnv::propChangedCalls == 1);

    // 4. AtlasBatch DoRebuilds -> TryAddCharacterInternal -> SetTextureUploadMode(false->true) -> Apply
    FontTestEnv::rebuildAssetRef = normalAsset;
    FontTestEnv::tryAddDetourRef = host.GetDetour<FontTestEnv::TryAddFn>("TMPro.TMP_FontAsset.TryAddCharacterInternal");
    using DoRebuildsFn = void (*)(void*, const MethodInfo*);
    auto rebuildDetour = host.GetDetour<DoRebuildsFn>("TMPro.TMP_UpdateManager.DoRebuilds");
    rebuildDetour(nullptr, nullptr);
    CHECK(FontTestEnv::uploadModes.size() == 2);
    CHECK(FontTestEnv::uploadModes[0] == false);
    CHECK(FontTestEnv::uploadModes[1] == true);
    CHECK(FontTestEnv::applyCalls == 1);

    Font::Reset();
    activeRt = nullptr;
    std::cout << "[PASS] TestFontHooks\n";
}

// ============================================================================
// 4. Spacing Hooks Tests
// ============================================================================
namespace SpacingTestEnv {

struct TextSize { float x; float y; };
struct Color32 { uint8_t r, g, b, a; };

float observedSpacing = -999.0f;
int32_t frameCounter = 1;
int32_t engineType = 0;
void* uiObj = nullptr;
void* containerObj = nullptr;
void* msgObj = nullptr;
void* bodyObj = nullptr;
void* rubyObj = nullptr;
void* speakerObj = nullptr;

float TMP_get_outlineWidth(void* self, const MethodInfo*) {
    return activeRt->ReadField<float>(reinterpret_cast<Il2CppObject*>(self), "outlineW");
}
Color32 TMP_get_outlineColor(void* self, const MethodInfo*) {
    Color32 c{0, 0, 0, activeRt->ReadField<uint8_t>(reinterpret_cast<Il2CppObject*>(self), "outlineA")};
    return c;
}
Il2CppString* TMP_get_text(void* self, const MethodInfo*) {
    return activeRt->ReadField<Il2CppString*>(reinterpret_cast<Il2CppObject*>(self), "text");
}
int32_t Time_get_frameCount(const MethodInfo*) {
    return frameCounter++;
}
int32_t ADV_get_EngineType(void*, const MethodInfo*) { return engineType; }
void* ADV_get_UI(void*, const MethodInfo*) { return uiObj; }
void* UI_get_MessageContainer(void*, const MethodInfo*) { return containerObj; }
void* Container_get_MessageText(void*, const MethodInfo*) { return msgObj; }
void* Ruby_get_TargetTMP(void*, const MethodInfo*) { return bodyObj; }
void* Ruby_get_RubyTMP(void*, const MethodInfo*) { return rubyObj; }
void UGUI_SetAllDirty(void*, const MethodInfo*) {}

TextSize TMP_CalcPreferred(void* self, float*, TextSize margin, bool, int32_t, const MethodInfo*) {
    observedSpacing = activeRt->ReadField<float>(reinterpret_cast<Il2CppObject*>(self), "m_characterSpacing");
    return margin;
}
int uguiGenCalls = 0;
int tmpGenCalls = 0;

void UGUI_Generate(void* self, const MethodInfo*) {
    ++uguiGenCalls;
    observedSpacing = activeRt->ReadField<float>(reinterpret_cast<Il2CppObject*>(self), "m_characterSpacing");
}
void TMP_Generate(void* self, const MethodInfo*) {
    ++tmpGenCalls;
    observedSpacing = activeRt->ReadField<float>(reinterpret_cast<Il2CppObject*>(self), "m_characterSpacing");
}

} // namespace SpacingTestEnv

void TestSpacingHooks() {
    FakeIl2CppFixture fx("core_spacing_hooks");
    auto& rt = fx.Il2Cpp();
    auto& host = fx.Host();
    activeRt = &rt;

    auto* elemCls = rt.AddValueType("Unity.TextMeshPro.dll", "TMPro", "TextProcessingElement",
                                    static_cast<int32_t>(sizeof(GakumasLocal::TextSpacing::Element)), 4);
    auto* tmpCls = rt.AddClass("Unity.TextMeshPro.dll", "TMPro", "TMP_Text");
    rt.AddField(tmpCls, "m_characterSpacing", "System.Single", 0x2D8, sizeof(float));
    rt.AddField(tmpCls, "m_TextProcessingArray", "System.Object", 0x490);
    rt.AddField(tmpCls, "m_InternalTextProcessingArraySize", "System.Int32", 0x498, sizeof(int32_t));
    rt.AddField(tmpCls, "m_sharedMaterial", "System.Object", 0x118);
    rt.AddField(tmpCls, "outlineW", "System.Single");
    rt.AddField(tmpCls, "outlineA", "System.Byte");
    rt.AddField(tmpCls, "text", "System.String");
    rt.AddMethod(tmpCls, MethodSpec{.name = "get_text", .returnType = "System.String",
                                    .methodPointer = reinterpret_cast<void*>(&SpacingTestEnv::TMP_get_text)});
    rt.AddMethod(tmpCls, MethodSpec{.name = "get_outlineWidth", .returnType = "System.Single",
                                    .methodPointer = reinterpret_cast<void*>(&SpacingTestEnv::TMP_get_outlineWidth)});
    rt.AddMethod(tmpCls, MethodSpec{.name = "get_outlineColor",
                                    .methodPointer = reinterpret_cast<void*>(&SpacingTestEnv::TMP_get_outlineColor)});
    rt.AddMethod(tmpCls, MethodSpec{.name = "CalculatePreferredValues",
                                    .paramTypes = {"System.Single&", "UnityEngine.Vector2", "System.Boolean", "TMPro.TextWrappingModes"},
                                    .methodPointer = reinterpret_cast<void*>(&SpacingTestEnv::TMP_CalcPreferred)});

    auto* uguiCls = rt.AddClass("Unity.TextMeshPro.dll", "TMPro", "TextMeshProUGUI", tmpCls);
    rt.AddMethod(uguiCls, MethodSpec{.name = "GenerateTextMesh",
                                     .methodPointer = reinterpret_cast<void*>(&SpacingTestEnv::UGUI_Generate)});
    rt.AddMethod(uguiCls, MethodSpec{.name = "SetAllDirty",
                                     .methodPointer = reinterpret_cast<void*>(&SpacingTestEnv::UGUI_SetAllDirty)});

    auto* worldCls = rt.AddClass("Unity.TextMeshPro.dll", "TMPro", "TextMeshPro", tmpCls);
    rt.AddMethod(worldCls, MethodSpec{.name = "GenerateTextMesh",
                                      .methodPointer = reinterpret_cast<void*>(&SpacingTestEnv::TMP_Generate)});

    auto* timeCls = rt.AddClass("UnityEngine.CoreModule.dll", "UnityEngine", "Time");
    rt.AddMethod(timeCls, MethodSpec{.name = "get_frameCount", .returnType = "System.Int32",
                                     .methodPointer = reinterpret_cast<void*>(&SpacingTestEnv::Time_get_frameCount),
                                     .isStatic = true});

    auto* advCls = rt.AddClass("ADV.Runtime.dll", "Campus.ADV", "ADVEngine");
    rt.AddMethod(advCls, MethodSpec{.name = "get_EngineType", .returnType = "System.Int32",
                                    .methodPointer = reinterpret_cast<void*>(&SpacingTestEnv::ADV_get_EngineType)});
    rt.AddMethod(advCls, MethodSpec{.name = "get_UI",
                                    .methodPointer = reinterpret_cast<void*>(&SpacingTestEnv::ADV_get_UI)});

    auto* uiCls = rt.AddClass("ADV.Runtime.dll", "Campus.ADV", "UIManager");
    rt.AddMethod(uiCls, MethodSpec{.name = "get_MessageContainer",
                                   .methodPointer = reinterpret_cast<void*>(&SpacingTestEnv::UI_get_MessageContainer)});

    auto* contCls = rt.AddClass("ADV.Runtime.dll", "Campus.ADV", "MessageContainer");
    rt.AddField(contCls, "_nameLabel", "System.Object", 0x58);
    rt.AddMethod(contCls, MethodSpec{.name = "get_MessageText",
                                     .methodPointer = reinterpret_cast<void*>(&SpacingTestEnv::Container_get_MessageText)});

    auto* rubyCls = rt.AddClass("quaunity-ui.Runtime.dll", "Qua.UI", "TextMeshProUGUIRuby");
    rt.AddMethod(rubyCls, MethodSpec{.name = "get_TargetTMP",
                                     .methodPointer = reinterpret_cast<void*>(&SpacingTestEnv::Ruby_get_TargetTMP)});
    rt.AddMethod(rubyCls, MethodSpec{.name = "get_RubyTMP",
                                     .methodPointer = reinterpret_cast<void*>(&SpacingTestEnv::Ruby_get_RubyTMP)});

    CHECK(Spacing::InstallHooks() == 3);
    CHECK(!host.HasHook("Campus.ADV.ADVEngine.OnPlay"));

    auto* adv = rt.NewObject(advCls);
    SpacingTestEnv::uiObj = rt.NewObject(uiCls);
    SpacingTestEnv::containerObj = rt.NewObject(contCls);
    SpacingTestEnv::msgObj = rt.NewObject(rubyCls);
    SpacingTestEnv::bodyObj = rt.NewObject(uguiCls);
    SpacingTestEnv::rubyObj = rt.NewObject(uguiCls);
    SpacingTestEnv::speakerObj = rt.NewObject(uguiCls);
    rt.WriteField<void*>(reinterpret_cast<Il2CppObject*>(SpacingTestEnv::containerObj), "_nameLabel",
                         SpacingTestEnv::speakerObj);
    rt.WriteField<float>(reinterpret_cast<Il2CppObject*>(SpacingTestEnv::bodyObj), "m_characterSpacing", 2.0f);
    rt.WriteField<float>(reinterpret_cast<Il2CppObject*>(SpacingTestEnv::rubyObj), "m_characterSpacing", 1.0f);

    using CalcFn = SpacingTestEnv::TextSize (*)(void*, float*, SpacingTestEnv::TextSize, bool, int32_t, const MethodInfo*);
    using GenFn = void (*)(void*, const MethodInfo*);
    auto calcDetour = host.GetDetour<CalcFn>("TMPro.TMP_Text.CalculatePreferredValues");
    auto uguiDetour = host.GetDetour<GenFn>("TMPro.TextMeshProUGUI.GenerateTextMesh");

    // Horizontal ADV: body=6, ruby=12, restored after return!
    SpacingTestEnv::engineType = 0;
    Spacing::OnAdvPlay(adv);
    uguiDetour(SpacingTestEnv::bodyObj, nullptr);
    CHECK(ApproxEq(SpacingTestEnv::observedSpacing, 6.0f));
    CHECK(ApproxEq(rt.ReadField<float>(reinterpret_cast<Il2CppObject*>(SpacingTestEnv::bodyObj), "m_characterSpacing"), 2.0f));

    float fs = 24.0f;
    calcDetour(SpacingTestEnv::rubyObj, &fs, {100, 50}, false, 0, nullptr);
    CHECK(ApproxEq(SpacingTestEnv::observedSpacing, 12.0f));
    CHECK(ApproxEq(rt.ReadField<float>(reinterpret_cast<Il2CppObject*>(SpacingTestEnv::rubyObj), "m_characterSpacing"), 1.0f));

    Spacing::OnAdvStop(adv);

    // Non-ADV CJK labels: outlined=8, non-outlined=0, numeric unchanged.
    auto makeLabel = [&](std::u16string_view chars, float origSpacing, float outW, uint8_t outA) {
        auto* lbl = rt.NewObject(uguiCls);
        std::vector<GakumasLocal::TextSpacing::Element> elems;
        for (char16_t ch : chars) {
            elems.push_back({0, static_cast<uint32_t>(ch), 0, 1});
        }
        auto* arr = rt.NewArrayFrom<GakumasLocal::TextSpacing::Element>(elemCls, elems);
        rt.WriteField<float>(lbl, "m_characterSpacing", origSpacing);
        rt.WriteField<Il2CppArray*>(lbl, "m_TextProcessingArray", arr);
        rt.WriteField<int32_t>(lbl, "m_InternalTextProcessingArraySize", static_cast<int32_t>(elems.size()));
        rt.WriteField<float>(lbl, "outlineW", outW);
        rt.WriteField<uint8_t>(lbl, "outlineA", outA);
        return lbl;
    };

    auto* outlinedCjk = makeLabel(u"测试文本", 3.0f, 0.2f, 255);
    uguiDetour(outlinedCjk, nullptr);
    CHECK(ApproxEq(SpacingTestEnv::observedSpacing, 8.0f));
    CHECK(ApproxEq(rt.ReadField<float>(outlinedCjk, "m_characterSpacing"), 3.0f));

    auto* flatCjk = makeLabel(u"测试文本", 3.0f, 0.0f, 0);
    uguiDetour(flatCjk, nullptr);
    CHECK(ApproxEq(SpacingTestEnv::observedSpacing, 0.0f));
    CHECK(ApproxEq(rt.ReadField<float>(flatCjk, "m_characterSpacing"), 3.0f));

    auto* numericLbl = makeLabel(u"12345", 4.5f, 0.5f, 255);
    uguiDetour(numericLbl, nullptr);
    CHECK(ApproxEq(SpacingTestEnv::observedSpacing, 4.5f));

    Spacing::Reset();
    activeRt = nullptr;
    std::cout << "[PASS] TestSpacingHooks\n";
}

// ============================================================================
// 5. Texture Hooks Tests
// ============================================================================
namespace TexTestEnv {

int readAllBytesCalls = 0;
int loadImageCalls = 0;
int getNameCalls = 0;
void* lastSetTexture = nullptr;

void Reset() {
    readAllBytesCalls = 0;
    loadImageCalls = 0;
    getNameCalls = 0;
    lastSetTexture = nullptr;
}

Il2CppString* Obj_get_name(void* self, const MethodInfo*) {
    ++getNameCalls;
    return activeRt->ReadField<Il2CppString*>(reinterpret_cast<Il2CppObject*>(self), "name");
}
void Obj_set_hideFlags(void*, int32_t, const MethodInfo*) {}
bool Obj_IsNativeObjectAlive(void* obj, const MethodInfo*) {
    return obj && activeRt->IsNativeAlive(reinterpret_cast<Il2CppObject*>(obj));
}
void Tex_ctor(void* self, int32_t, int32_t, const MethodInfo*) {
    activeRt->SetNativeAlive(reinterpret_cast<Il2CppObject*>(self), true);
}
Il2CppArray* File_ReadAllBytes(Il2CppString*, const MethodInfo*) {
    ++readAllBytesCalls;
    uint8_t png[4] = {0x89, 0x50, 0x4E, 0x47};
    return activeRt->NewArrayFrom<uint8_t>(activeRt->Int32Class(), png);
}
bool Image_LoadImage(void*, Il2CppArray*, bool, const MethodInfo*) {
    ++loadImageCalls;
    return true;
}
void CanvasRenderer_SetTexture(void*, void* tex, const MethodInfo*) {
    lastSetTexture = tex;
}

} // namespace TexTestEnv

void TestTextureHooks() {
    FakeIl2CppFixture fx("core_texture_hooks");
    auto& rt = fx.Il2Cpp();
    auto& host = fx.Host();
    activeRt = &rt;
    TexTestEnv::Reset();

    // Use fallback <localFilesDir>/texture2d layout!
    std::filesystem::create_directories(fx.LocalFilesDir() / "texture2d" / "others");
    fx.WriteLocalFile("texture2d/image/img_title.png", "png");
    fx.WriteLocalFile("texture2d/atlas/sactx-0-1024x1024-ui_common.png", "png");

    auto* objCls = rt.AddClass("UnityEngine.CoreModule.dll", "UnityEngine", "Object");
    rt.AddField(objCls, "name", "System.String");
    rt.AddMethod(objCls, MethodSpec{.name = "get_name", .returnType = "System.String",
                                    .methodPointer = reinterpret_cast<void*>(&TexTestEnv::Obj_get_name)});
    rt.AddMethod(objCls, MethodSpec{.name = "set_hideFlags", .paramTypes = {"System.Int32"},
                                    .methodPointer = reinterpret_cast<void*>(&TexTestEnv::Obj_set_hideFlags)});
    rt.AddMethod(objCls, MethodSpec{.name = "IsNativeObjectAlive", .returnType = "System.Boolean",
                                    .paramTypes = {"UnityEngine.Object"},
                                    .methodPointer = reinterpret_cast<void*>(&TexTestEnv::Obj_IsNativeObjectAlive),
                                    .isStatic = true});

    auto* texCls = rt.AddClass("UnityEngine.CoreModule.dll", "UnityEngine", "Texture2D", objCls);
    rt.AddMethod(texCls, MethodSpec{.name = ".ctor", .paramTypes = {"System.Int32", "System.Int32"},
                                    .methodPointer = reinterpret_cast<void*>(&TexTestEnv::Tex_ctor)});

    auto* fileCls = rt.AddClass("mscorlib.dll", "System.IO", "File");
    rt.AddMethod(fileCls, MethodSpec{.name = "ReadAllBytes",
                                     .paramTypes = {"System.String"},
                                     .methodPointer = reinterpret_cast<void*>(&TexTestEnv::File_ReadAllBytes),
                                     .isStatic = true});

    auto* imgConvCls = rt.AddClass("UnityEngine.ImageConversionModule.dll", "UnityEngine", "ImageConversion");
    rt.AddMethod(imgConvCls, MethodSpec{.name = "LoadImage", .returnType = "System.Boolean",
                                        .paramTypes = {"UnityEngine.Texture2D", "System.Byte[]", "System.Boolean"},
                                        .methodPointer = reinterpret_cast<void*>(&TexTestEnv::Image_LoadImage),
                                        .isStatic = true});

    auto* crCls = rt.AddClass("UnityEngine.UIModule.dll", "UnityEngine", "CanvasRenderer");
    rt.AddMethod(crCls, MethodSpec{.name = "SetTexture", .paramTypes = {"UnityEngine.Texture"},
                                   .methodPointer = reinterpret_cast<void*>(&TexTestEnv::CanvasRenderer_SetTexture)});

    Texture::SetRootDirs(fx.TempDir(), fx.LocalFilesDir());
    CHECK(Texture::InstallHooks() == 1);

    using SetTexFn = void (*)(void*, void*, const MethodInfo*);
    auto setTexDetour = host.GetDetour<SetTexFn>("UnityEngine.CanvasRenderer.SetTexture");

    auto makeTex = [&](const char* name) {
        auto* t = rt.NewObject(texCls);
        rt.WriteField<Il2CppString*>(t, "name", rt.NewString(name));
        rt.SetNativeAlive(t, true);
        return t;
    };

    // Hit + GCHandle reuse
    auto* titleTex = makeTex("img_title");
    setTexDetour(nullptr, titleTex, nullptr);
    void* replacement1 = TexTestEnv::lastSetTexture;
    CHECK(replacement1 != nullptr && replacement1 != titleTex);
    CHECK(TexTestEnv::loadImageCalls == 1);

    setTexDetour(nullptr, titleTex, nullptr);
    CHECK(TexTestEnv::lastSetTexture == replacement1);
    CHECK(TexTestEnv::loadImageCalls == 1); // Reused cached GCHandle!

    // Destroyed replacement reloads cleanly
    rt.SetNativeAlive(reinterpret_cast<Il2CppObject*>(replacement1), false);
    setTexDetour(nullptr, titleTex, nullptr);
    CHECK(TexTestEnv::lastSetTexture != nullptr && TexTestEnv::lastSetTexture != titleTex);
    CHECK(TexTestEnv::loadImageCalls == 2);

    // sactx portable name stripping
    auto* sactxTex = makeTex("sactx-0-1024x1024-BC7-ui_common-1a2b3c4d");
    setTexDetour(nullptr, sactxTex, nullptr);
    CHECK(TexTestEnv::lastSetTexture != nullptr && TexTestEnv::lastSetTexture != sactxTex);
    CHECK(TexTestEnv::loadImageCalls == 3);

    // Empty dir (others/) scanned once + negative cache hit:
    // Adding a file after initial miss must stay invisible until ClearCaches().
    auto* missTex = makeTex("nonexistent_other_tex");
    setTexDetour(nullptr, missTex, nullptr);
    CHECK(TexTestEnv::lastSetTexture == missTex);
    fx.WriteLocalFile("texture2d/others/nonexistent_other_tex.png", "png");
    setTexDetour(nullptr, missTex, nullptr);
    CHECK(TexTestEnv::lastSetTexture == missTex); // Cached miss + cached empty scan!
    // Another brand-new name placed inside previously empty others/ nested dir:
    fx.WriteLocalFile("texture2d/others/sub/empty_dir_probe.png", "png");
    auto* probeTex = makeTex("empty_dir_probe");
    setTexDetour(nullptr, probeTex, nullptr);
    CHECK(TexTestEnv::lastSetTexture == probeTex); // Empty dir was NOT re-scanned!
    CHECK(TexTestEnv::readAllBytesCalls == 3);

    Texture::ClearCaches();
    setTexDetour(nullptr, missTex, nullptr);
    CHECK(TexTestEnv::lastSetTexture != nullptr && TexTestEnv::lastSetTexture != missTex);
    setTexDetour(nullptr, probeTex, nullptr);
    CHECK(TexTestEnv::lastSetTexture != nullptr && TexTestEnv::lastSetTexture != probeTex);
    CHECK(TexTestEnv::loadImageCalls == 5);

    // RequestRefresh defers cache retirement to the next game-thread lookup.
    auto* lateTex = makeTex("img_late_added");
    setTexDetour(nullptr, lateTex, nullptr);
    CHECK(TexTestEnv::lastSetTexture == lateTex);
    fx.WriteLocalFile("texture2d/image/img_late_added.png", "png");
    setTexDetour(nullptr, lateTex, nullptr);
    CHECK(TexTestEnv::lastSetTexture == lateTex); // Still cached miss.
    Texture::RequestRefresh();
    setTexDetour(nullptr, lateTex, nullptr);
    CHECK(TexTestEnv::lastSetTexture != nullptr && TexTestEnv::lastSetTexture != lateTex);

    // Comic textures stay native while disabled and route to image/comic/{1ko,4ko}.
    fx.WriteLocalFile("texture2d/image/comic/1ko/img_general_comic_0001.png", "png");
    fx.WriteLocalFile("texture2d/image/comic/4ko/img_general_comic4_0001.png", "png");
    Texture::RequestRefresh();
    auto* comic1 = makeTex("img_general_comic_0001");
    setTexDetour(nullptr, comic1, nullptr);
    CHECK(TexTestEnv::lastSetTexture == comic1);
    GkmPluginValue comicOn{
        .type = GKM_PLUGIN_SETTING_BOOLEAN,
        .boolValue = 1,
        .intValue = 0,
        .floatValue = 0.0f,
    };
    CHECK(Config::SetSettingValue("enable_comic_textures", &comicOn) == GKM_PLUGIN_OK);
    setTexDetour(nullptr, comic1, nullptr);
    CHECK(TexTestEnv::lastSetTexture != nullptr && TexTestEnv::lastSetTexture != comic1);
    auto* comic4 = makeTex("img_general_comic4_0001");
    setTexDetour(nullptr, comic4, nullptr);
    CHECK(TexTestEnv::lastSetTexture != nullptr && TexTestEnv::lastSetTexture != comic4);
    GkmPluginValue comicOff{
        .type = GKM_PLUGIN_SETTING_BOOLEAN,
        .boolValue = 0,
        .intValue = 0,
        .floatValue = 0.0f,
    };
    CHECK(Config::SetSettingValue("enable_comic_textures", &comicOff) == GKM_PLUGIN_OK);
    setTexDetour(nullptr, comic1, nullptr);
    CHECK(TexTestEnv::lastSetTexture == comic1);

    Texture::Reset();
    activeRt = nullptr;
    std::cout << "[PASS] TestTextureHooks\n";
}

} // namespace

int main() {
    TestTextHooks();
    TestSetCharArrayWithoutSetTextHook();
    TestMasterHooks();
    TestFontHooks();
    TestSpacingHooks();
    TestTextureHooks();
    std::cout << "loc_fake_core_hooks ALL PASS\n";
    return 0;
}
