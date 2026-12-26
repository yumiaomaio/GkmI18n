/**
 * @file test_description_hooks.cpp
 * @brief L2 Fake-IL2CPP test suite for v3.6.5 DescriptionDmm hooks.
 *
 * Adapted from upstream utils/description_adapter_test.cpp onto FakeIl2CppFixture:
 * - mode=off / observe / apply
 * - SetDescription, CalculatePreferredHeight, GetReferenceList
 * - Broken rule isolation, metadata safety guards, idempotency, Config flags
 * - Source provenance, CopySegment/CloneSegment inheritance, GC weak-ref collection
 * - ProduceSkill.get_DescriptionList ICF x297 class-identity guard
 * - EventChoice / CardSelected / ExamExtensions.GetDescriptionText scoping
 * - List<T> and array materialization, zero GCHandle leaks
 */

#include "fake_il2cpp_runtime.hpp"

#include "mirror/engine/description_origins.hpp"
#include "mirror/engine/engine_log.hpp"
#include "mirror/hooks/description_hooks.hpp"
#include "shell/host/config.hpp"
#include "shell/il2cpp/managed.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <string>
#include <string_view>
#include <vector>

namespace {

using GkmLocalization::FakeIl2Cpp::FakeIl2CppFixture;
using GkmLocalization::FakeIl2Cpp::FakeRuntime;
using GkmLocalization::FakeIl2Cpp::MethodSpec;
using GkmLocalization::Il2Cpp::Il2CppArray;
using GkmLocalization::Il2Cpp::Il2CppClass;
using GkmLocalization::Il2Cpp::Il2CppException;
using GkmLocalization::Il2Cpp::Il2CppObject;
using GkmLocalization::Il2Cpp::Il2CppString;
using GkmLocalization::Il2Cpp::MethodInfo;
namespace Description = GkmLocalization::MirrorHooks::Description;
namespace Origins = GakumasLocal::DescriptionOrigins;

void CheckImpl(bool cond, const char* expr, int line) {
    if (!cond) {
        std::fprintf(stderr, "CHECK FAILED at line %d: %s\n", line, expr);
        std::exit(1);
    }
}

#define CHECK(expr) CheckImpl((expr), #expr, __LINE__)

using ShowFn = void (*)(void*, void*, void*, const MethodInfo*);
using HeightFn = float (*)(void*, float, void*, void*, const MethodInfo*);
using RefsFn = void* (*)(void*, bool, bool, bool, const MethodInfo*);
using CopyFn = void (*)(void*, void*, const MethodInfo*);
using CloneFn = void* (*)(void*, const MethodInfo*);
using ChoiceFn = void (*)(void*, void*, int32_t, const MethodInfo*);
using CardFn = void (*)(void*, void*, const MethodInfo*);
using FlattenFn = void* (*)(void*, const MethodInfo*);
using SkillHeightFn = float (*)(void*, void*, const MethodInfo*);
using SkillListFn = void* (*)(void*, const MethodInfo*);

struct TestContext {
    FakeRuntime* rt = nullptr;
    Il2CppClass* segmentClass = nullptr;
    Il2CppClass* listClass = nullptr;
    Il2CppClass* skillClass = nullptr;
    Il2CppClass* unrelatedClass = nullptr;
    Il2CppObject* expectedView = nullptr;
    Il2CppObject* expectedDict = nullptr;
    Il2CppObject* expectedRefs = nullptr;

    Il2CppObject* seenShow = nullptr;
    Il2CppObject* seenMeasure = nullptr;
    Il2CppObject* seenRefs = nullptr;
    Il2CppObject* seenFlatten = nullptr;
    Il2CppObject* seenSkillList = nullptr;
    int skillHits0 = 0;
    int skillHits1 = 0;

    int plainType = 1;
    int tokenType = 2;
    int valueType = 3;
};

TestContext activeCtx;

Il2CppObject* CloneSegmentObject(FakeRuntime& rt, Il2CppObject* src) {
    Il2CppObject* dst = rt.NewObject(activeCtx.segmentClass);
    const std::string_view intFields[] = {
        "produceDescriptionType_", "examEffectType_", "examDescriptionType_",
        "produceCardGrowEffectType_", "produceCardCategory_",
        "produceCardMovePositionType_", "produceStepType_",
        "produceStepBusinessType_", "targetLevel_", "effectValue1_",
        "effectValue2_", "effectCount_", "turn_", "costValue_",
        "originProduceCardMoveEffectTriggerType_",
    };
    for (const auto name : intFields) {
        rt.WriteField<int32_t>(dst, name, rt.ReadField<int32_t>(src, name));
    }
    const std::string_view boolFields[] = {
        "isCost_", "isOnlyOutGame_", "changeColor_", "<IsCustomized>k__BackingField",
    };
    for (const auto name : boolFields) {
        rt.WriteField<bool>(dst, name, rt.ReadField<bool>(src, name));
    }
    const std::string_view ptrFields[] = {
        "text_", "targetId_", "produceDescriptionSwapId_",
        "originProduceExamTriggerId_", "originProduceExamEffectId_",
        "originProduceCardStatusEnchantId_", "originMoveProduceExamTriggerId_",
        "originMoveProduceExamEffectId_",
    };
    for (const auto name : ptrFields) {
        rt.WriteField<void*>(dst, name, rt.ReadField<void*>(src, name));
    }
    return dst;
}

void CopySegmentFields(FakeRuntime& rt, Il2CppObject* dst, Il2CppObject* src) {
    Il2CppObject* tmp = CloneSegmentObject(rt, src);
    const std::string_view intFields[] = {
        "produceDescriptionType_", "examEffectType_", "examDescriptionType_",
        "produceCardCategory_", "produceCardMovePositionType_", "produceStepType_",
        "costValue_",
    };
    for (const auto name : intFields) {
        rt.WriteField<int32_t>(dst, name, rt.ReadField<int32_t>(tmp, name));
    }
    const std::string_view ptrFields[] = {
        "text_", "targetId_", "produceDescriptionSwapId_",
        "originProduceExamTriggerId_", "originProduceExamEffectId_",
        "originProduceCardStatusEnchantId_",
    };
    for (const auto name : ptrFields) {
        rt.WriteField<void*>(dst, name, rt.ReadField<void*>(tmp, name));
    }
}

std::vector<Il2CppObject*> ReadSequence(FakeRuntime& rt, Il2CppObject* seq) {
    std::vector<Il2CppObject*> out;
    if (!seq) {
        return out;
    }
    if (seq->klass == rt.GetApiTable().array_class_get(activeCtx.segmentClass, 1)) {
        auto* arr = reinterpret_cast<Il2CppArray*>(seq);
        const auto span = GkmLocalization::Il2Cpp::GetArraySpan<Il2CppObject*>(arr);
        out.assign(span.begin(), span.end());
        return out;
    }
    auto* items = rt.ReadField<Il2CppArray*>(seq, "_items");
    const int32_t count = rt.ReadField<int32_t>(seq, "_size");
    if (items && count > 0) {
        const auto span = GkmLocalization::Il2Cpp::GetArraySpan<Il2CppObject*>(items);
        const size_t n = static_cast<size_t>(count) <= span.size() ? static_cast<size_t>(count) : span.size();
        out.assign(span.begin(), span.begin() + static_cast<ptrdiff_t>(n));
    }
    return out;
}

Il2CppObject* MakeSegment(
    FakeRuntime& rt,
    int32_t type,
    const char* text,
    int32_t effect = 0,
    int32_t exam = 0
) {
    Il2CppObject* seg = rt.NewObject(activeCtx.segmentClass);
    rt.WriteField<int32_t>(seg, "produceDescriptionType_", type);
    rt.WriteField<int32_t>(seg, "examEffectType_", effect);
    rt.WriteField<int32_t>(seg, "examDescriptionType_", exam);
    rt.WriteField<Il2CppString*>(seg, "text_", text ? rt.NewString(text) : nullptr);
    return seg;
}

void FakeShowOrig(void* view, void* src, void* dict, const MethodInfo*) {
    CHECK(view == activeCtx.expectedView);
    CHECK(dict == activeCtx.expectedDict);
    activeCtx.seenShow = static_cast<Il2CppObject*>(src);
}

float FakeHeightOrig(void* view, float width, void* src, void* dict, const MethodInfo*) {
    CHECK(view == activeCtx.expectedView);
    CHECK(dict == activeCtx.expectedDict);
    CHECK(width == 128.0f);
    activeCtx.seenMeasure = static_cast<Il2CppObject*>(src);
    return 57.0f;
}

void* FakeRefsOrig(void* src, bool child, bool exam, bool battle, const MethodInfo*) {
    CHECK(child && !exam && battle);
    activeCtx.seenRefs = static_cast<Il2CppObject*>(src);
    return activeCtx.expectedRefs;
}

void FakeCopyCtorOrig(void* self, void* other, const MethodInfo*) {
    CopySegmentFields(*activeCtx.rt, static_cast<Il2CppObject*>(self), static_cast<Il2CppObject*>(other));
}

void* FakeCloneOrig(void* self, const MethodInfo*) {
    return CloneSegmentObject(*activeCtx.rt, static_cast<Il2CppObject*>(self));
}

void* FakeFlattenOrig(void* segments, const MethodInfo*) {
    activeCtx.seenFlatten = static_cast<Il2CppObject*>(segments);
    return segments;
}

FlattenFn flattenDetourPtr = nullptr;
SkillListFn skillListDetourPtr = nullptr;

void FakeChoiceOrig(void*, void* view, int32_t, const MethodInfo* method) {
    CHECK(flattenDetourPtr != nullptr);
    (void)flattenDetourPtr(view, method);
}

void FakeCardOrig(void*, void* card, const MethodInfo* method) {
    CHECK(flattenDetourPtr != nullptr);
    (void)flattenDetourPtr(card, method);
}

void* FakeSuggestionOrig(void* model, int32_t, const MethodInfo*) {
    return model;
}

void* FakeSkillListOrig0(void* item, const MethodInfo*) {
    ++activeCtx.skillHits0;
    return activeCtx.rt->ReadField<void*>(static_cast<Il2CppObject*>(item), "descriptions_");
}

void* FakeSkillListOrig1(void* item, const MethodInfo*) {
    ++activeCtx.skillHits1;
    return activeCtx.rt->ReadField<void*>(static_cast<Il2CppObject*>(item), "descriptions_");
}

template <int I>
float FakeSkillHeightOrig(void*, void* model, const MethodInfo* method) {
    CHECK(skillListDetourPtr != nullptr);
    void* list = skillListDetourPtr(model, method);
    activeCtx.seenSkillList = static_cast<Il2CppObject*>(list);
    return 42.0f + static_cast<float>(I);
}

void BuildSchema(FakeRuntime& rt, bool arrayAssignableToReadOnly) {
    activeCtx = TestContext{};
    activeCtx.rt = &rt;

    rt.AddAssembly("Assembly-CSharp.dll");

    // Enums
    auto* descType = rt.AddEnum("Assembly-CSharp.dll", "Campus.Common.Proto.Client.Enums", "ProduceDescriptionType");
    rt.AddStaticField(descType, "Unknown", "System.Int32");
    rt.AddStaticField(descType, "PlainText", "System.Int32");
    rt.AddStaticField(descType, "Token", "System.Int32");
    rt.AddStaticField(descType, "Value", "System.Int32");
    rt.WriteStaticField<int32_t>(descType, "Unknown", 0);
    rt.WriteStaticField<int32_t>(descType, "PlainText", activeCtx.plainType);
    rt.WriteStaticField<int32_t>(descType, "Token", activeCtx.tokenType);
    rt.WriteStaticField<int32_t>(descType, "Value", activeCtx.valueType);

    auto* effectEnum = rt.AddEnum("Assembly-CSharp.dll", "Campus.Common.Proto.Client.Enums", "ProduceExamEffectType");
    rt.AddStaticField(effectEnum, "Unknown", "System.Int32");
    rt.AddStaticField(effectEnum, "Score", "System.Int32");
    rt.WriteStaticField<int32_t>(effectEnum, "Score", 1);

    auto* examEnum = rt.AddEnum("Assembly-CSharp.dll", "Campus.Common.Proto.Client.Enums", "ExamDescriptionType");
    rt.AddStaticField(examEnum, "Unknown", "System.Int32");
    rt.AddStaticField(examEnum, "Param", "System.Int32");
    rt.WriteStaticField<int32_t>(examEnum, "Param", 1);

    auto* catEnum = rt.AddEnum("Assembly-CSharp.dll", "Campus.Common.Proto.Client.Enums", "ProduceCardCategory");
    rt.AddStaticField(catEnum, "Example", "System.Int32");
    rt.WriteStaticField<int32_t>(catEnum, "Example", 1);

    rt.AddEnum("Assembly-CSharp.dll", "Campus.Common.Proto.Client.Enums", "ProduceCardMovePositionType");
    rt.AddEnum("Assembly-CSharp.dll", "Campus.Common.Proto.Client.Enums", "ProduceStepType");

    // ProduceDescriptionSegment
    auto* seg = rt.AddClass(
        "Assembly-CSharp.dll",
        "Campus.Common.Proto.Client.Common",
        "ProduceDescriptionSegment"
    );
    activeCtx.segmentClass = seg;
    rt.AddField(seg, "produceDescriptionType_", "System.Int32");
    rt.AddField(seg, "examEffectType_", "System.Int32");
    rt.AddField(seg, "examDescriptionType_", "System.Int32");
    rt.AddField(seg, "text_", "System.String");
    rt.AddField(seg, "targetId_", "System.String");
    rt.AddField(seg, "produceDescriptionSwapId_", "System.String");
    rt.AddField(seg, "isCost_", "System.Boolean");
    rt.AddField(seg, "isOnlyOutGame_", "System.Boolean");
    rt.AddField(seg, "changeColor_", "System.Boolean");
    rt.AddField(seg, "<IsCustomized>k__BackingField", "System.Boolean");
    rt.AddField(seg, "originProduceExamTriggerId_", "System.String");
    rt.AddField(seg, "originProduceExamEffectId_", "System.String");
    rt.AddField(seg, "originProduceCardStatusEnchantId_", "System.String");
    rt.AddField(seg, "originMoveProduceExamTriggerId_", "System.String");
    rt.AddField(seg, "originMoveProduceExamEffectId_", "System.String");
    rt.AddField(seg, "produceCardGrowEffectType_", "System.Int32");
    rt.AddField(seg, "produceCardCategory_", "System.Int32");
    rt.AddField(seg, "produceCardMovePositionType_", "System.Int32");
    rt.AddField(seg, "produceStepType_", "System.Int32");
    rt.AddField(seg, "produceStepBusinessType_", "System.Int32");
    rt.AddField(seg, "targetLevel_", "System.Int32");
    rt.AddField(seg, "effectValue1_", "System.Int32");
    rt.AddField(seg, "effectValue2_", "System.Int32");
    rt.AddField(seg, "effectCount_", "System.Int32");
    rt.AddField(seg, "turn_", "System.Int32");
    rt.AddField(seg, "costValue_", "System.Int32");
    rt.AddField(seg, "originProduceCardMoveEffectTriggerType_", "System.Int32");

    rt.AddMethod(seg, MethodSpec{
        .name = ".ctor",
        .returnType = "System.Void",
        .invokeHandler = [](Il2CppObject*, void**, Il2CppException**, const MethodInfo*) -> Il2CppObject* {
            return nullptr;
        },
    });
    rt.AddMethod(seg, MethodSpec{
        .name = ".ctor",
        .returnType = "System.Void",
        .paramTypes = {"Campus.Common.Proto.Client.Common.ProduceDescriptionSegment"},
        .methodPointer = reinterpret_cast<void*>(&FakeCopyCtorOrig),
        .invokeHandler = [&rt](Il2CppObject* self, void** params, Il2CppException**, const MethodInfo*) -> Il2CppObject* {
            CopySegmentFields(rt, self, static_cast<Il2CppObject*>(params[0]));
            return nullptr;
        },
    });
    rt.AddMethod(seg, MethodSpec{
        .name = "Clone",
        .returnType = "Campus.Common.Proto.Client.Common.ProduceDescriptionSegment",
        .methodPointer = reinterpret_cast<void*>(&FakeCloneOrig),
        .invokeHandler = [&rt](Il2CppObject* self, void**, Il2CppException**, const MethodInfo*) -> Il2CppObject* {
            return CloneSegmentObject(rt, self);
        },
    });
    rt.AddMethod(seg, MethodSpec{
        .name = "set_Text",
        .returnType = "System.Void",
        .paramTypes = {"System.String"},
        .invokeHandler = [&rt](Il2CppObject* self, void** params, Il2CppException**, const MethodInfo*) -> Il2CppObject* {
            rt.WriteField<void*>(self, "text_", params[0]);
            return nullptr;
        },
    });
    rt.AddMethod(seg, MethodSpec{
        .name = "set_ProduceDescriptionType",
        .returnType = "System.Void",
        .paramTypes = {"Campus.Common.Proto.Client.Enums.ProduceDescriptionType"},
        .invokeHandler = [&rt](Il2CppObject* self, void** params, Il2CppException**, const MethodInfo*) -> Il2CppObject* {
            rt.WriteField<int32_t>(self, "produceDescriptionType_", *static_cast<int32_t*>(params[0]));
            return nullptr;
        },
    });

    // System.Array GetValue/SetValue
    auto* sysArray = rt.ArrayClass();
    rt.AddMethod(sysArray, MethodSpec{
        .name = "GetValue",
        .returnType = "System.Object",
        .paramTypes = {"System.Int32"},
        .invokeHandler = [](Il2CppObject* self, void** params, Il2CppException**, const MethodInfo*) -> Il2CppObject* {
            auto* arr = reinterpret_cast<Il2CppArray*>(self);
            const int32_t idx = *static_cast<int32_t*>(params[0]);
            return static_cast<Il2CppObject*>(arr->vector[idx]);
        },
    });
    rt.AddMethod(sysArray, MethodSpec{
        .name = "SetValue",
        .returnType = "System.Void",
        .paramTypes = {"System.Object", "System.Int32"},
        .invokeHandler = [](Il2CppObject* self, void** params, Il2CppException**, const MethodInfo*) -> Il2CppObject* {
            auto* arr = reinterpret_cast<Il2CppArray*>(self);
            const int32_t idx = *static_cast<int32_t*>(params[1]);
            arr->vector[idx] = params[0];
            return nullptr;
        },
    });

    // IReadOnlyList<ProduceDescriptionSegment>
    auto* readOnly = rt.AddClass(
        "mscorlib.dll",
        "System.Collections.Generic",
        "IReadOnlyList`1<Campus.Common.Proto.Client.Common.ProduceDescriptionSegment>"
    );
    auto* segArrayClass = rt.GetApiTable().array_class_get(seg, 1u);
    if (arrayAssignableToReadOnly) {
        rt.AddInterface(segArrayClass, readOnly);
    }

    // List`1
    auto* listCls = rt.AddClass("mscorlib.dll", "System.Collections.Generic", "List`1");
    activeCtx.listClass = listCls;
    rt.AddField(listCls, "_items", "System.Object[]", 0x10);
    rt.AddField(listCls, "_size", "System.Int32", 0x18);
    rt.AddMethod(listCls, MethodSpec{
        .name = ".ctor",
        .returnType = "System.Void",
        .invokeHandler = [&rt, seg](Il2CppObject* self, void**, Il2CppException**, const MethodInfo*) -> Il2CppObject* {
            rt.WriteField<Il2CppArray*>(self, "_items", rt.NewArray(seg, 16));
            rt.WriteField<int32_t>(self, "_size", 0);
            return nullptr;
        },
    });
    rt.AddMethod(listCls, MethodSpec{
        .name = "get_Count",
        .returnType = "System.Int32",
        .invokeHandler = [&rt](Il2CppObject* self, void**, Il2CppException**, const MethodInfo*) -> Il2CppObject* {
            return rt.BoxValue<int32_t>(rt.Int32Class(), rt.ReadField<int32_t>(self, "_size"));
        },
    });
    rt.AddMethod(listCls, MethodSpec{
        .name = "get_Item",
        .returnType = "Campus.Common.Proto.Client.Common.ProduceDescriptionSegment",
        .paramTypes = {"System.Int32"},
        .invokeHandler = [&rt](Il2CppObject* self, void** params, Il2CppException**, const MethodInfo*) -> Il2CppObject* {
            auto* items = rt.ReadField<Il2CppArray*>(self, "_items");
            const int32_t idx = *static_cast<int32_t*>(params[0]);
            return static_cast<Il2CppObject*>(items->vector[idx]);
        },
    });
    rt.AddMethod(listCls, MethodSpec{
        .name = "Add",
        .returnType = "System.Void",
        .paramTypes = {"Campus.Common.Proto.Client.Common.ProduceDescriptionSegment"},
        .invokeHandler = [&rt](Il2CppObject* self, void** params, Il2CppException**, const MethodInfo*) -> Il2CppObject* {
            auto* items = rt.ReadField<Il2CppArray*>(self, "_items");
            const int32_t count = rt.ReadField<int32_t>(self, "_size");
            items->vector[count] = params[0];
            rt.WriteField<int32_t>(self, "_size", count + 1);
            return nullptr;
        },
    });

    const char* readOnlyTypeName = "System.Collections.Generic.IReadOnlyList`1<Campus.Common.Proto.Client.Common.ProduceDescriptionSegment>";
    const char* dictTypeName = "System.Collections.Generic.Dictionary`2<Campus.Common.Proto.Client.Enums.ExamDescriptionType, System.String>";
    rt.GetOrCreateType(readOnlyTypeName, readOnly);

    // ProduceDescriptionView & ProduceDescriptionUtility
    auto* viewCls = rt.AddClass("Assembly-CSharp.dll", "Campus.Common", "ProduceDescriptionView");
    rt.AddMethod(viewCls, MethodSpec{
        .name = "SetDescription",
        .returnType = "System.Void",
        .paramTypes = {readOnlyTypeName, dictTypeName},
        .methodPointer = reinterpret_cast<void*>(&FakeShowOrig),
    });
    rt.AddMethod(viewCls, MethodSpec{
        .name = "CalculatePreferredHeight",
        .returnType = "System.Single",
        .paramTypes = {"System.Single", readOnlyTypeName, dictTypeName},
        .methodPointer = reinterpret_cast<void*>(&FakeHeightOrig),
    });

    auto* utilCls = rt.AddClass("Assembly-CSharp.dll", "Campus.Common", "ProduceDescriptionUtility");
    rt.AddMethod(utilCls, MethodSpec{
        .name = "GetReferenceList",
        .returnType = "System.Collections.Generic.List`1<ProduceDescriptionReferenceData>",
        .paramTypes = {readOnlyTypeName, "System.Boolean", "System.Boolean", "System.Boolean"},
        .methodPointer = reinterpret_cast<void*>(&FakeRefsOrig),
        .isStatic = true,
    });

    // Source provenance & skill hooks
    auto* examExt = rt.AddClass("Assembly-CSharp.dll", "Campus.InGame", "ExamExtensions");
    rt.AddMethod(examExt, MethodSpec{
        .name = "GetDescriptionText",
        .returnType = "System.String",
        .paramTypes = {"System.Collections.Generic.IEnumerable`1<ProduceDescriptionSegment>"},
        .methodPointer = reinterpret_cast<void*>(&FakeFlattenOrig),
        .isStatic = true,
    });

    auto* choiceCls = rt.AddClass("Assembly-CSharp.dll", "Campus.InGame.Schedule", "ScheduleEventScreenPresenter");
    rt.AddMethod(choiceCls, MethodSpec{
        .name = "OnProduceChoicesViewSelected",
        .returnType = "System.Void",
        .paramTypes = {"Campus.InGame.Schedule.ProduceChoicesView", "System.Int32"},
        .methodPointer = reinterpret_cast<void*>(&FakeChoiceOrig),
    });

    auto* suggModel = rt.AddClass("Assembly-CSharp.dll", "Campus.InGame.Schedule", "ScheduleEventModel");
    rt.AddMethod(suggModel, MethodSpec{
        .name = "GetSuggestion",
        .returnType = "Campus.Common.Proto.Client.Master.ProduceStepEventSuggestion",
        .paramTypes = {"System.Int32"},
        .methodPointer = reinterpret_cast<void*>(&FakeSuggestionOrig),
    });

    auto* cardView = rt.AddClass("Assembly-CSharp.dll", "Campus.OutGame.Remake", "MemoryRemakeBattlePrepareScreenView");
    rt.AddMethod(cardView, MethodSpec{
        .name = "SetSelectedCard",
        .returnType = "System.Void",
        .paramTypes = {"Campus.OutGame.ProduceCardData"},
        .methodPointer = reinterpret_cast<void*>(&FakeCardOrig),
    });

    auto* skillCls = rt.AddClass("Assembly-CSharp.dll", "Campus.Common.Proto.Client.Master", "ProduceSkill");
    activeCtx.skillClass = skillCls;
    rt.AddField(skillCls, "descriptions_", "System.Object");
    rt.AddMethod(skillCls, MethodSpec{
        .name = "get_DescriptionList",
        .returnType = readOnlyTypeName,
        .methodPointer = reinterpret_cast<void*>(&FakeSkillListOrig0),
    });

    auto* unrelatedCls = rt.AddClass("Assembly-CSharp.dll", "Campus.Common.Proto.Client.Master", "UnrelatedIcfType");
    activeCtx.unrelatedClass = unrelatedCls;
    rt.AddField(unrelatedCls, "descriptions_", "System.Object");

    auto* supSkill = rt.AddClass("Assembly-CSharp.dll", "Campus.OutGame", "SupportCardSkillDetailInfo");
    rt.AddMethod(supSkill, MethodSpec{
        .name = "get_DescriptionList",
        .returnType = readOnlyTypeName,
        .methodPointer = reinterpret_cast<void*>(&FakeSkillListOrig1),
    });

    void* const heightPtrs[3] = {
        reinterpret_cast<void*>(&FakeSkillHeightOrig<0>),
        reinterpret_cast<void*>(&FakeSkillHeightOrig<1>),
        reinterpret_cast<void*>(&FakeSkillHeightOrig<2>),
    };
    const char* heightViews[][2] = {
        {"ProduceSelectInfoSkillListIdolCardProduceSkillView", "ProduceSelectInfoSkillListIdolCardProduceSkillItemModel"},
        {"ProduceSelectInfoSkillListMemoryView", "ProduceSelectInfoSkillListMemoryItemModel"},
        {"ProduceSelectInfoSkillListSupportCardView", "ProduceSelectInfoSkillListSupportCardItemModel"},
    };
    for (int i = 0; i < 3; ++i) {
        auto* cls = rt.AddClass("Assembly-CSharp.dll", "Campus.OutGame", heightViews[i][0]);
        rt.AddMethod(cls, MethodSpec{
            .name = "CalculateDescriptionAreaHeight",
            .returnType = "System.Single",
            .paramTypes = {heightViews[i][1]},
            .methodPointer = heightPtrs[i],
        });
    }

    activeCtx.expectedView = rt.NewObject(viewCls);
    activeCtx.expectedDict = rt.NewObject(rt.ObjectClass());
    activeCtx.expectedRefs = rt.NewObject(rt.ObjectClass());
}

void TestModeOff() {
    FakeIl2CppFixture fx("desc_off");
    BuildSchema(fx.Il2Cpp(), true);
    fx.WriteLocalFile("descriptionOrder.json", R"({"mode":"off","rules":[]})");

    CHECK(!Description::LoadConfig(fx.LocalFilesDir()));
    CHECK(Description::InstallHooks() == 0);
    CHECK(fx.Il2Cpp().GetLiveHandleCount() == 0);
    Description::Reset();
    std::printf("PASS description mode=off\n");
}

void TestObserveAndApplyWithListAndArray() {
    for (const bool useArray : {false, true}) {
        FakeIl2CppFixture fx(useArray ? "desc_array" : "desc_list");
        BuildSchema(fx.Il2Cpp(), useArray);
        auto& rt = fx.Il2Cpp();

        fx.WriteLocalFile("descriptionOrder.json", R"({
            "mode": "observe",
            "trace": false,
            "rules": [
                {"name": "broken", "match": [{"type": "Token"}], "emit": ["missing"]},
                {"name": "example",
                 "match": [{"type": "Token"}, {"type": "PlainText", "text": "A"}, {"type": "Value"}],
                 "emit": ["X", 0, {"replace": 1, "text": "B"}, 2]}
            ]
        })");

        CHECK(Description::LoadConfig(fx.LocalFilesDir()));
        const int count = Description::InstallHooks();
        CHECK(count == 3); // Generic rules only: SetDescription, CalculatePreferredHeight, GetReferenceList
        CHECK(fx.Host().GetDuplicateHookCount() == 0);

        auto showDetour = fx.Host().GetDetour<ShowFn>("ProduceDescriptionView.SetDescription");
        auto heightDetour = fx.Host().GetDetour<HeightFn>("ProduceDescriptionView.CalculatePreferredHeight");
        auto refsDetour = fx.Host().GetDetour<RefsFn>("ProduceDescriptionUtility.GetReferenceList");
        CHECK(showDetour && heightDetour && refsDetour);

        Il2CppObject* tok = MakeSegment(rt, activeCtx.tokenType, "T");
        Il2CppObject* plain = MakeSegment(rt, activeCtx.plainType, "A");
        Il2CppObject* val = MakeSegment(rt, activeCtx.valueType, "");
        Il2CppObject* originId = reinterpret_cast<Il2CppObject*>(rt.NewString("ORIG_1"));
        rt.WriteField<void*>(plain, "originProduceExamTriggerId_", originId);

        Il2CppObject* segs[3] = {tok, plain, val};
        Il2CppObject* list = rt.NewList<Il2CppObject*>(activeCtx.listClass, activeCtx.segmentClass, segs);

        // Observe mode passes original pointer untouched.
        showDetour(activeCtx.expectedView, list, activeCtx.expectedDict, nullptr);
        CHECK(heightDetour(activeCtx.expectedView, 128.0f, list, activeCtx.expectedDict, nullptr) == 57.0f);
        CHECK(refsDetour(list, true, false, true, nullptr) == activeCtx.expectedRefs);
        CHECK(activeCtx.seenShow == list);
        CHECK(activeCtx.seenMeasure == list);
        CHECK(activeCtx.seenRefs == list);
        CHECK(rt.GetLiveHandleCount() == 0);

        // Reconfigure as apply mode.
        Description::Reset();
        fx.Host().ClearHooks();
        fx.WriteLocalFile("descriptionOrder.json", R"({
            "mode": "apply",
            "rules": [
                {"name": "example",
                 "match": [{"type": "Token"}, {"type": "PlainText", "text": "A"}, {"type": "Value"}],
                 "emit": ["X", 0, {"replace": 1, "text": "B"}, 2]}
            ]
        })");
        CHECK(Description::LoadConfig(fx.LocalFilesDir()));
        CHECK(Description::InstallHooks() == 3);

        showDetour = fx.Host().GetDetour<ShowFn>("ProduceDescriptionView.SetDescription");
        heightDetour = fx.Host().GetDetour<HeightFn>("ProduceDescriptionView.CalculatePreferredHeight");
        refsDetour = fx.Host().GetDetour<RefsFn>("ProduceDescriptionUtility.GetReferenceList");

        // Config disable toggles must bypass reordering.
        GkmLocalization::Config::ResetToDefaults();
        {
            GkmPluginValue offVal{};
            offVal.type = GKM_PLUGIN_SETTING_BOOLEAN;
            offVal.boolValue = 0;
            CHECK(GkmLocalization::Config::SetSettingValue("description_ordering", &offVal) == GKM_PLUGIN_OK);
        }
        showDetour(activeCtx.expectedView, list, activeCtx.expectedDict, nullptr);
        CHECK(activeCtx.seenShow == list);

        GkmLocalization::Config::ResetToDefaults();

        // Metadata safety guard: changeColor_ blocks reordering.
        rt.WriteField<bool>(plain, "changeColor_", true);
        showDetour(activeCtx.expectedView, list, activeCtx.expectedDict, nullptr);
        CHECK(activeCtx.seenShow == list);
        rt.WriteField<bool>(plain, "changeColor_", false);

        // Apply mode reorders cleanly.
        showDetour(activeCtx.expectedView, list, activeCtx.expectedDict, nullptr);
        CHECK(heightDetour(activeCtx.expectedView, 128.0f, list, activeCtx.expectedDict, nullptr) == 57.0f);
        CHECK(refsDetour(list, true, false, true, nullptr) == activeCtx.expectedRefs);
        CHECK(rt.GetLiveHandleCount() == 0);

        for (Il2CppObject* out : {activeCtx.seenShow, activeCtx.seenMeasure, activeCtx.seenRefs}) {
            CHECK(out != nullptr && out != list);
            const auto outParts = ReadSequence(rt, out);
            CHECK(outParts.size() == 4);
            CHECK(outParts[1] == tok);
            CHECK(outParts[3] == val);
            CHECK(rt.ReadField<int32_t>(outParts[0], "produceDescriptionType_") == activeCtx.plainType);
            CHECK(rt.ReadField<void*>(outParts[0], "originProduceExamTriggerId_") == nullptr);
            CHECK(rt.ReadStringUtf8(rt.ReadField<Il2CppString*>(outParts[0], "text_")) == "X");
            CHECK(outParts[2] != plain);
            CHECK(rt.ReadField<void*>(outParts[2], "originProduceExamTriggerId_") == originId);
            CHECK(rt.ReadStringUtf8(rt.ReadField<Il2CppString*>(outParts[2], "text_")) == "B");

            // Idempotency: running hook again on already reordered output does not change it.
            showDetour(activeCtx.expectedView, out, activeCtx.expectedDict, nullptr);
            CHECK(activeCtx.seenShow == out);
        }
        // Source object remains unmutated.
        CHECK(rt.ReadStringUtf8(rt.ReadField<Il2CppString*>(plain, "text_")) == "A");
        CHECK(rt.GetLiveHandleCount() == 0);

        Description::Reset();
    }
    std::printf("PASS description observe/apply/config/safety/idempotency (List & Array)\n");
}

void TestSourcesInheritanceAndIcfGuard() {
    FakeIl2CppFixture fx("desc_sources");
    BuildSchema(fx.Il2Cpp(), true);
    auto& rt = fx.Il2Cpp();

    fx.WriteLocalFile("descriptionOrder.json", R"({
        "mode": "apply",
        "sourceRequired": true,
        "rules": [
            {"name": "one",
             "match": [
                 {"type": "Token", "source": {"table": "Card", "key": ["id", "0"], "field": "body", "start": 1}},
                 {"type": "PlainText", "text": "A"},
                 {"type": "Value"}
             ],
             "emit": ["X", 0, {"replace": 1, "text": "B"}, 2]}
        ]
    })");

    // Regression check: InstallHooks() must return 0 before LoadConfig() runs,
    // and queue hooks once descriptionOrder.json has been loaded synchronously.
    CHECK(Description::InstallHooks() == 0);
    CHECK(Description::LoadConfig(fx.LocalFilesDir()));
    const int hooks = Description::InstallHooks();
    CHECK(hooks == 14); // 3 core + 6 source/caller + 2 skill getters + 3 skill heights
    CHECK(fx.Host().GetDuplicateHookCount() == 0);

    auto showDetour = fx.Host().GetDetour<ShowFn>("ProduceDescriptionView.SetDescription");
    auto copyDetour = fx.Host().GetDetour<CopyFn>("ProduceDescriptionSegment..ctor(copy)");
    auto cloneDetour = fx.Host().GetDetour<CloneFn>("ProduceDescriptionSegment.Clone");
    auto choiceDetour = fx.Host().GetDetour<ChoiceFn>("ScheduleEventScreenPresenter.OnProduceChoicesViewSelected");
    auto cardDetour = fx.Host().GetDetour<CardFn>("MemoryRemakeBattlePrepareScreenView.SetSelectedCard");
    flattenDetourPtr = fx.Host().GetDetour<FlattenFn>("ExamExtensions.GetDescriptionText");
    skillListDetourPtr = fx.Host().GetDetour<SkillListFn>("ProduceSkill.get_DescriptionList");
    auto skillHeightDetour = fx.Host().GetDetour<SkillHeightFn>(
        "ProduceSelectInfoSkillListIdolCardProduceSkillView.CalculateDescriptionAreaHeight"
    );
    CHECK(showDetour && copyDetour && cloneDetour && choiceDetour && cardDetour &&
          flattenDetourPtr && skillListDetourPtr && skillHeightDetour);

    Il2CppObject* tok = MakeSegment(rt, activeCtx.tokenType, "T");
    Il2CppObject* plain = MakeSegment(rt, activeCtx.plainType, "A");
    Il2CppObject* val = MakeSegment(rt, activeCtx.valueType, "");
    Il2CppObject* segs[3] = {tok, plain, val};
    Il2CppObject* list = rt.NewList<Il2CppObject*>(activeCtx.listClass, activeCtx.segmentClass, segs);

    // Without provenance registration, source-required rule must not apply.
    showDetour(activeCtx.expectedView, list, activeCtx.expectedDict, nullptr);
    CHECK(activeCtx.seenShow == list);

    // Register provenance for Card|id|0|body.
    const std::string owner = "Card|id|0|body";
    Origins::Register(
        owner,
        {nullptr, tok, plain, val},
        {nullptr, rt.ReadField<void*>(tok, "text_"), rt.ReadField<void*>(plain, "text_"), rt.ReadField<void*>(val, "text_")}
    );

    showDetour(activeCtx.expectedView, list, activeCtx.expectedDict, nullptr);
    CHECK(activeCtx.seenShow != list);

    // CopySegment inheritance with a brand-new string object.
    Il2CppObject* copiedPlain = rt.NewObject(activeCtx.segmentClass);
    copyDetour(copiedPlain, plain, nullptr);
    rt.WriteField<Il2CppString*>(copiedPlain, "text_", rt.NewString("A"));
    Il2CppObject* copiedSegs[3] = {tok, copiedPlain, val};
    Il2CppObject* copiedList = rt.NewList<Il2CppObject*>(activeCtx.listClass, activeCtx.segmentClass, copiedSegs);
    showDetour(activeCtx.expectedView, copiedList, activeCtx.expectedDict, nullptr);
    CHECK(activeCtx.seenShow != copiedList);

    // CloneSegment inheritance.
    auto* clonedPlain = static_cast<Il2CppObject*>(cloneDetour(copiedPlain, nullptr));
    rt.WriteField<Il2CppString*>(clonedPlain, "text_", rt.NewString("A"));
    Il2CppObject* clonedSegs[3] = {tok, clonedPlain, val};
    Il2CppObject* clonedList = rt.NewList<Il2CppObject*>(activeCtx.listClass, activeCtx.segmentClass, clonedSegs);
    showDetour(activeCtx.expectedView, clonedList, activeCtx.expectedDict, nullptr);
    CHECK(activeCtx.seenShow != clonedList);

    // Unscoped Flatten leaves text untouched; ChoiceSelected / CardSelected project it.
    CHECK(flattenDetourPtr(list, nullptr) == list);
    choiceDetour(nullptr, list, 0, nullptr);
    CHECK(activeCtx.seenFlatten != list);
    cardDetour(nullptr, list, nullptr);
    CHECK(activeCtx.seenFlatten != list);

    // ProduceSkill.get_DescriptionList ICF x297 guard test:
    Il2CppObject* skillObj = rt.NewObject(activeCtx.skillClass);
    rt.WriteField<void*>(skillObj, "descriptions_", list);
    // Unscoped getter call passes through untouched.
    CHECK(skillListDetourPtr(skillObj, nullptr) == list);
    // Scoped call with real ProduceSkill reorders.
    CHECK(skillHeightDetour(activeCtx.expectedView, skillObj, nullptr) == 42.0f);
    CHECK(activeCtx.seenSkillList != list);
    // Scoped call with unrelated ICF-folded class MUST pass through untouched!
    Il2CppObject* unrelatedObj = rt.NewObject(activeCtx.unrelatedClass);
    rt.WriteField<void*>(unrelatedObj, "descriptions_", list);
    CHECK(skillHeightDetour(activeCtx.expectedView, unrelatedObj, nullptr) == 42.0f);
    CHECK(activeCtx.seenSkillList == list);

    // Weak GC collection drops provenance for copiedPlain.
    rt.SimulateCollectWeakForObject(copiedPlain);
    showDetour(activeCtx.expectedView, copiedList, activeCtx.expectedDict, nullptr);
    CHECK(activeCtx.seenShow == copiedList);

    // Hot-reload via LoadConfig() while hooks are installed must preserve active ordering.
    CHECK(Description::LoadConfig(fx.LocalFilesDir()));
    Origins::Register(
        owner,
        {nullptr, tok, plain, val},
        {nullptr, rt.ReadField<void*>(tok, "text_"), rt.ReadField<void*>(plain, "text_"), rt.ReadField<void*>(val, "text_")}
    );
    showDetour(activeCtx.expectedView, list, activeCtx.expectedDict, nullptr);
    CHECK(activeCtx.seenShow != list);

    // Reset releases all weak handles cleanly.
    Description::Reset();
    CHECK(rt.GetLiveHandleCount() == 0);
    std::printf("PASS description provenance, copy/clone, caller scopes, ICF x297 guard, reload, GC\n");
}

} // namespace

int main() {
    GakumasLocal::EngineLog::SetSink([](int level, std::string_view msg) {
        if (level >= 2) {
            std::fprintf(stderr, "[EngineLog %d] %.*s\n", level, static_cast<int>(msg.size()), msg.data());
        }
    });
    TestModeOff();
    TestObserveAndApplyWithListAndArray();
    TestSourcesInheritanceAndIcfGuard();
    std::printf("ALL loc_fake_description_hooks TESTS PASSED\n");
    return 0;
}
