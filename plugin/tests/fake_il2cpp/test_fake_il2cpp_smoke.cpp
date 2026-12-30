/**
 * @file test_fake_il2cpp_smoke.cpp
 * @brief Smoke tests verifying all Fake-IL2CPP runtime primitives, FakeHost, and FakeIl2CppFixture.
 */

#include "fake_il2cpp_runtime.hpp"

#include "shell/host/config.hpp"
#include "shell/host/hook_bridge.hpp"
#include "shell/il2cpp/api.hpp"
#include "shell/il2cpp/managed.hpp"
#include "shell/host/runtime.hpp"

#include <array>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

#define CHECK(expr)                                                                                                    \
    do {                                                                                                               \
        if (!(expr)) {                                                                                                 \
            std::cerr << "CHECK failed at " << __FILE__ << ":" << __LINE__ << ": " << #expr << "\n";                  \
            std::exit(1);                                                                                              \
        }                                                                                                              \
    } while (false)

namespace {

using namespace GkmLocalization;
using namespace GkmLocalization::FakeIl2Cpp;
using namespace GkmLocalization::Il2Cpp;

int TargetAdd(void*, int value, const MethodInfo*) {
    return value + 100;
}

using AddFn = int (*)(void*, int, const MethodInfo*);
AddFn originalAddFn = nullptr;

int DetourAdd(void* self, int value, const MethodInfo* method) {
    const int base = originalAddFn ? originalAddFn(self, value, method) : 0;
    return base + 7;
}

int FakeIcallGetMagic() {
    return 42;
}

void TestMetadataAndHierarchy() {
    FakeIl2CppFixture fx("meta");
    auto& rt = fx.Il2Cpp();
    const auto& api = GetApi();

    CHECK(IsReady());
    CHECK(api.domain_get() != nullptr);

    Il2CppClass* iface = rt.AddClass("Assembly-CSharp.dll", "Campus.Test", "IReadable");
    Il2CppClass* baseClass = rt.AddClass("Assembly-CSharp.dll", "Campus.Test", "BaseItem");
    Il2CppClass* derivedClass = rt.AddClass("Assembly-CSharp", "Campus.Test", "DerivedItem", baseClass);
    Il2CppClass* nestedClass = rt.AddClass("Assembly-CSharp.dll", "Campus.Test", "Inner");
    Il2CppClass* enumClass = rt.AddEnum("Assembly-CSharp.dll", "Campus.Test", "ItemKind");

    rt.AddInterface(baseClass, iface);
    rt.AddNestedClass(derivedClass, nestedClass);

    CHECK(FindImage("Assembly-CSharp.dll") == FindImage("Assembly-CSharp"));
    CHECK(api.domain_assembly_open(api.domain_get(), "Assembly-CSharp.dll") != nullptr);
    CHECK(api.image_get_class_count(FindImage("Assembly-CSharp")) >= 5);
    CHECK(api.image_get_class(FindImage("Assembly-CSharp"), 0) != nullptr);

    CHECK(api.class_get_parent(derivedClass) == baseClass);
    CHECK(api.class_is_enum(enumClass));
    CHECK(api.class_is_valuetype(enumClass));
    CHECK(!api.class_is_enum(derivedClass));
    CHECK(api.class_is_assignable_from(baseClass, derivedClass));
    CHECK(api.class_is_assignable_from(iface, derivedClass));
    CHECK(api.class_is_assignable_from(rt.ObjectClass(), derivedClass));
    CHECK(!api.class_is_assignable_from(derivedClass, baseClass));

    void* nestedIter = nullptr;
    CHECK(api.class_get_nested_types(derivedClass, &nestedIter) == nestedClass);
    CHECK(api.class_get_nested_types(derivedClass, &nestedIter) == nullptr);

    void* ifaceIter = nullptr;
    CHECK(api.class_get_interfaces(baseClass, &ifaceIter) == iface);
    CHECK(api.class_get_interfaces(baseClass, &ifaceIter) == nullptr);

    const Il2CppType* derivedType = api.class_get_type(derivedClass);
    CHECK(derivedType != nullptr);
    CHECK(api.class_from_type(derivedType) == derivedClass);

    Il2CppObject* sysTypeObj = api.type_get_object(derivedType);
    CHECK(sysTypeObj != nullptr);
    CHECK(api.class_from_system_type(sysTypeObj) == derivedClass);

    bool sawDerived = false;
    api.class_for_each(
        [](Il2CppClass* klass, void* userData) {
            auto* flag = static_cast<bool*>(userData);
            if (std::string_view(GetApi().class_get_name(klass)) == "DerivedItem") {
                *flag = true;
            }
        },
        &sawDerived
    );
    CHECK(sawDerived);

    // class_init callback & counter
    bool initCalled = false;
    rt.SetClassInitHandler(derivedClass, [&](Il2CppClass* k) {
        CHECK(k == derivedClass);
        initCalled = true;
    });
    api.runtime_class_init(derivedClass);
    CHECK(initCalled);
    CHECK(rt.GetClassInitCount(derivedClass) == 1);

    // icall resolution
    rt.RegisterIcall("Campus.Test::GetMagic", reinterpret_cast<Il2CppMethodPointer>(&FakeIcallGetMagic));
    auto icall = reinterpret_cast<int (*)()>(api.resolve_icall("Campus.Test::GetMagic"));
    CHECK(icall != nullptr && icall() == 42);
    CHECK(api.resolve_icall("Campus.Test::Missing") == nullptr);
}

void TestFieldsAndVirtualMethodsAndInvoke() {
    FakeIl2CppFixture fx("fields_invoke");
    auto& rt = fx.Il2Cpp();
    const auto& api = GetApi();

    Il2CppClass* baseClass = rt.AddClass("Test.dll", "Demo", "BaseWidget");
    Il2CppClass* subClass = rt.AddClass("Test.dll", "Demo", "SubWidget", baseClass);

    FieldInfo* labelField = rt.AddField(baseClass, "m_text", "System.String", 0xE0);
    FieldInfo* countField = rt.AddField(baseClass, "m_count", "System.Int32");
    FieldInfo* staticField = rt.AddStaticField(baseClass, "s_globalScale", "System.Single");

    CHECK(FieldOffset(baseClass, "m_text") == 0xE0);
    CHECK(FieldOffset(subClass, "m_text") == 0xE0);
    CHECK(std::string_view(api.field_get_name(labelField)) == "m_text");
    CHECK((api.field_get_flags(staticField) & kFieldAttributeStatic) != 0);

    float scale = 1.5f;
    api.field_static_set_value(staticField, &scale);
    float readScale = 0.0f;
    api.field_static_get_value(staticField, &readScale);
    CHECK(readScale == 1.5f);
    CHECK(rt.ReadStaticField<float>(baseClass, "s_globalScale") == 1.5f);

    const MethodInfo* baseCompute = rt.AddMethod(baseClass, MethodSpec{
        .name = "Compute",
        .returnType = "System.Int32",
        .paramTypes = {"System.Int32"},
        .paramNames = {"delta"},
        .methodPointer = reinterpret_cast<void*>(&TargetAdd),
        .flags = kMethodAttributeVirtual,
        .isGeneric = false,
        .invokeHandler = [&](Il2CppObject* self, void** params, Il2CppException**, const MethodInfo*) -> Il2CppObject* {
            const int cur = rt.ReadField<int32_t>(self, "m_count");
            const int delta = *static_cast<int*>(params[0]);
            const int result = cur + delta;
            return rt.BoxValue<int32_t>(rt.Int32Class(), result);
        },
    });

    const MethodInfo* subCompute = rt.AddMethod(subClass, MethodSpec{
        .name = "Compute",
        .returnType = "System.Int32",
        .paramTypes = {"System.Int32"},
        .paramNames = {"delta"},
        .flags = kMethodAttributeVirtual,
        .isGeneric = true,
        .invokeHandler = [&](Il2CppObject* self, void** params, Il2CppException**, const MethodInfo*) -> Il2CppObject* {
            const int cur = rt.ReadField<int32_t>(self, "m_count");
            const int delta = *static_cast<int*>(params[0]);
            const int result = cur + delta * 10;
            return rt.BoxValue<int32_t>(rt.Int32Class(), result);
        },
    });

    CHECK(api.class_get_method_from_name(subClass, "Compute", 1) == subCompute);
    CHECK(api.method_is_generic(subCompute));
    CHECK(!api.method_is_generic(baseCompute));
    CHECK(std::string_view(api.method_get_param_name(subCompute, 0)) == "delta");

    const std::array<const char*, 1> argTypes{"System.Int32"};
    CHECK(FindMethod("Test.dll", "Demo", "BaseWidget", "Compute", 1, argTypes) == baseCompute);
    CHECK(rt.GetOutstandingTypeNameAllocs() == 0);
    CHECK(rt.GetFreeCallCount() == 1);

    Il2CppObject* subObj = api.object_new(subClass);
    CHECK(subObj != nullptr);
    CHECK(api.object_get_class(subObj) == subClass);

    const MethodInfo* resolvedVirt = api.object_get_virtual_method(subObj, baseCompute);
    CHECK(resolvedVirt == subCompute);

    Il2CppString* text = NewStringUtf8("こんにちは");
    void* textSlot = reinterpret_cast<uint8_t*>(subObj) + api.field_get_offset(labelField);
    api.gc_wbarrier_set_field(subObj, static_cast<void**>(textSlot), text);
    CHECK(rt.GetWriteBarrierCount() == 1);
    CHECK(ManagedStringToUtf8(rt.ReadField<Il2CppString*>(subObj, "m_text")) == "こんにちは");

    int32_t initialCount = 5;
    rt.SetFieldValueRaw(subObj, countField, &initialCount);
    int32_t readCount = 0;
    api.field_get_value(subObj, countField, &readCount);
    CHECK(readCount == 5);
    int32_t updatedCount = 9;
    CHECK(api.field_set_value != nullptr);
    api.field_set_value(subObj, countField, &updatedCount);
    CHECK(rt.ReadField<int32_t>(subObj, "m_count") == 9);
    api.field_set_value(subObj, countField, &initialCount);
    CHECK(rt.ReadField<int32_t>(subObj, "m_count") == 5);

    int deltaArg = 3;
    void* invokeParams[1]{&deltaArg};
    Il2CppException* exc = nullptr;
    Il2CppObject* retObj = api.runtime_invoke(resolvedVirt, subObj, invokeParams, &exc);
    CHECK(exc == nullptr);
    CHECK(retObj != nullptr);
    CHECK(*static_cast<int32_t*>(api.object_unbox(retObj)) == 35);
    CHECK(rt.UnboxValue<int32_t>(retObj) == 35);
}

void TestStringsArraysListsAndGcHandles() {
    FakeIl2CppFixture fx("heap_gc");
    auto& rt = fx.Il2Cpp();
    const auto& api = GetApi();

    Il2CppString* s1 = api.string_new("Hello, 世界");
    CHECK(api.string_length(s1) == 9);
    CHECK(api.string_chars(s1) != nullptr);
    CHECK(rt.ReadStringUtf8(s1) == "Hello, 世界");
    CHECK(api.object_get_class(reinterpret_cast<Il2CppObject*>(s1)) == rt.StringClass());

    Il2CppString* s2 = api.string_new_len("ABCDEF", 3);
    CHECK(ManagedStringToUtf8(s2) == "ABC");

    Il2CppClass* intArrClass = api.array_class_get(rt.Int32Class(), 1);
    CHECK(intArrClass != nullptr);
    CHECK(api.array_element_size(intArrClass) == 4);

    Il2CppArray* arr = api.array_new(rt.Int32Class(), 3);
    CHECK(arr != nullptr);
    CHECK(api.array_length(arr) == 3);
    auto span = GetArraySpan<int32_t>(arr);
    span[0] = 11;
    span[1] = 22;
    span[2] = 33;
    CHECK(GetArraySpan<int32_t>(arr)[2] == 33);

    Il2CppClass* listClass = rt.AddClass("mscorlib.dll", "System.Collections.Generic", "List`1");
    const std::array<int32_t, 3> items{10, 20, 30};
    Il2CppObject* listObj = rt.NewList<int32_t>(listClass, rt.Int32Class(), items);
    auto listSpan = GetListSpan<int32_t>(listObj);
    CHECK(listSpan.size() == 3);
    CHECK(listSpan[0] == 10 && listSpan[1] == 20 && listSpan[2] == 30);

    // Value type boxing / unboxing
    struct Vec2 {
        float x;
        float y;
    };
    Il2CppClass* vec2Class = rt.AddValueType("UnityEngine.CoreModule.dll", "UnityEngine", "Vector2", sizeof(Vec2), 4);
    uint32_t align = 0;
    CHECK(api.class_value_size(vec2Class, &align) == sizeof(Vec2));
    CHECK(align == 4);
    Vec2 v{3.5f, -1.25f};
    Il2CppObject* boxedVec = api.value_box(vec2Class, &v);
    auto* unboxedVec = static_cast<Vec2*>(api.object_unbox(boxedVec));
    CHECK(unboxedVec->x == 3.5f && unboxedVec->y == -1.25f);

    // Strong / Weak GC handles & native lifetime
    Il2CppClass* unityObjClass = rt.AddClass("UnityEngine.CoreModule.dll", "UnityEngine", "Object");
    rt.AddField(unityObjClass, "m_CachedPtr", "System.IntPtr", 0x10);
    Il2CppObject* target = rt.NewObject(unityObjClass);
    rt.SetNativeAlive(target, true);
    CHECK(rt.IsNativeAlive(target));
    CHECK(rt.ReadField<uintptr_t>(target, "m_CachedPtr") != 0);

    const Il2CppGcHandle strongH = api.gchandle_new(target, false);
    const Il2CppGcHandle weakH = api.gchandle_new_weakref(target, false);
    CHECK(strongH != 0 && weakH != 0 && strongH != weakH);
    CHECK(api.gchandle_get_target(strongH) == target);
    CHECK(api.gchandle_get_target(weakH) == target);
    CHECK(rt.GetLiveHandleCount() == 2);

    rt.SimulateCollectWeak();
    CHECK(api.gchandle_get_target(strongH) == target);
    CHECK(api.gchandle_get_target(weakH) == nullptr);

    rt.SetNativeAlive(target, false);
    CHECK(!rt.IsNativeAlive(target));
    CHECK(rt.ReadField<uintptr_t>(target, "m_CachedPtr") == 0);

    api.gchandle_free(strongH);
    api.gchandle_free(weakH);
    CHECK(rt.GetLiveHandleCount() == 0);
    CHECK(rt.GetFreedHandleCount() == 2);
}

void TestFakeHostAndFixture() {
    FakeIl2CppFixture fx("host_fx");
    auto& rt = fx.Il2Cpp();
    auto& host = fx.Host();

    fx.WriteLocalFile("sample.json", "{\"ok\":true}");
    CHECK(std::filesystem::exists(fx.LocalFilesDir() / "sample.json"));

    Runtime::Log(GKM_PLUGIN_LOG_INFO, "hello fake {}", 123);
    Runtime::LogRaw(GKM_PLUGIN_LOG_WARN, "watch out");
    CHECK(host.HasLogContaining("hello fake 123", GKM_PLUGIN_LOG_INFO));
    CHECK(host.FilterLogs(GKM_PLUGIN_LOG_WARN).size() == 1);

    Runtime::Notify("Title", "Body", "OK", "Warn");
    Runtime::Toast("tag", "Saved", GKM_PLUGIN_TONE_SUCCESS, 2000);
    CHECK(host.GetNotifications().size() == 1);
    CHECK(host.GetNotifications()[0].warning == "Warn");
    CHECK(host.GetToasts().size() == 1);
    CHECK(host.GetToasts()[0].tone == GKM_PLUGIN_TONE_SUCCESS);

    int confirmState = 0;
    Runtime::Confirm(
        "Update",
        "Apply?",
        "",
        "Yes",
        "No",
        [](void* p) { *static_cast<int*>(p) = 1; },
        [](void* p) { *static_cast<int*>(p) = -1; },
        &confirmState
    );
    CHECK(host.TriggerLastConfirm());
    CHECK(confirmState == 1);
    CHECK(!host.TriggerLastDismiss());

    int dismissState = 0;
    Runtime::Confirm(
        "Update2",
        "Apply2?",
        "",
        "Yes",
        "No",
        [](void* p) { *static_cast<int*>(p) = 1; },
        [](void* p) { *static_cast<int*>(p) = -1; },
        &dismissState
    );
    CHECK(host.TriggerLastDismiss());
    CHECK(dismissState == -1);

    // Hook registration + duplicate detection + direct detour call
    Il2CppClass* klass = rt.AddClass("Demo.dll", "Demo", "Calc");
    rt.AddMethod(klass, MethodSpec{
        .name = "Add",
        .returnType = "System.Int32",
        .paramTypes = {"System.Int32"},
        .methodPointer = reinterpret_cast<void*>(&TargetAdd),
    });

    originalAddFn = nullptr;
    const HookBridge::MethodHookSpec spec1{
        .name = "Calc.Add",
        .assembly = "Demo.dll",
        .namespaze = "Demo",
        .className = "Calc",
        .methodName = "Add",
        .argCount = 1,
        .argTypes = nullptr,
        .detour = reinterpret_cast<void*>(&DetourAdd),
        .originalOut = reinterpret_cast<void**>(&originalAddFn),
    };
    CHECK(HookBridge::RegisterMethodHook(spec1) == GKM_PLUGIN_OK);
    CHECK(host.HasHook("Calc.Add"));
    CHECK(originalAddFn != nullptr);

    void* dupOrig = nullptr;
    const HookBridge::MethodHookSpec specDup{
        .name = "Calc.AddDup",
        .assembly = "Demo.dll",
        .namespaze = "Demo",
        .className = "Calc",
        .methodName = "Add",
        .argCount = 1,
        .argTypes = nullptr,
        .detour = reinterpret_cast<void*>(&DetourAdd),
        .originalOut = &dupOrig,
    };
    CHECK(HookBridge::RegisterMethodHook(specDup) == GKM_PLUGIN_DUPLICATE);
    CHECK(host.GetDuplicateHookCount() == 1);
    CHECK(host.HasLogContaining("ICF folding", GKM_PLUGIN_LOG_WARN));

    auto detourFn = host.GetDetour<AddFn>("Calc.Add");
    CHECK(detourFn != nullptr);
    CHECK(detourFn(nullptr, 5, nullptr) == 112);
}

} // namespace

int main() {
    TestMetadataAndHierarchy();
    TestFieldsAndVirtualMethodsAndInvoke();
    TestStringsArraysListsAndGcHandles();
    TestFakeHostAndFixture();
    CHECK(!IsReady());
    std::cout << "loc_fake_il2cpp_smoke PASS\n";
    return 0;
}
