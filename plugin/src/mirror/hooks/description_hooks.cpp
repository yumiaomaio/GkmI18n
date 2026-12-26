// Mirror of upstream gkms-localify-dmm v3.6.5 DescriptionDmm.hpp.
// LOCAL PATCH: Uses injectable GkmLocalization::Il2Cpp::GetApi(), HookBridge,
//              Config atomic flags, EngineLog, and clearable Reset() state.

#include "mirror/hooks/description_hooks.hpp"

#include "mirror/engine/description_order.hpp"
#include "mirror/engine/description_origins.hpp"
#include "mirror/engine/description_phrases.hpp"
#include "mirror/engine/vfs.hpp"
#include "mirror/engine/engine_log.hpp"
#include "shell/host/config.hpp"
#include "shell/host/hook_bridge.hpp"
#include "shell/il2cpp/api.hpp"
#include "shell/il2cpp/managed.hpp"

#include <nlohmann/json.hpp>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <exception>
#include <fstream>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace GkmLocalization::MirrorHooks::Description {
namespace {

namespace order = GakumasLocal::DescriptionOrder;
namespace origins = GakumasLocal::DescriptionOrigins;
namespace engine_log = GakumasLocal::EngineLog;

using order::Kind;
using order::Phrases;
using order::Plan;
using order::Project;
using order::Rule;
using order::Segment;

using Il2Cpp::FieldInfo;
using Il2Cpp::Il2CppArray;
using Il2Cpp::Il2CppClass;
using Il2Cpp::Il2CppException;
using Il2Cpp::Il2CppGcHandle;
using Il2Cpp::Il2CppObject;
using Il2Cpp::Il2CppString;
using Il2Cpp::Il2CppType;
using Il2Cpp::MethodInfo;

using ShowFn = void (*)(void*, void*, void*, const MethodInfo*);
using HeightFn = float (*)(void*, float, void*, void*, const MethodInfo*);
using RefsFn = void* (*)(void*, bool, bool, bool, const MethodInfo*);
using StringShowFn = void (*)(void*, void*, const MethodInfo*);
using PreRenderFn = void (*)(void*, void*, const MethodInfo*);
using HoverFn = void (*)(void*, void*, const MethodInfo*);
using CopyFn = void (*)(void*, void*, const MethodInfo*);
using GetterFn = void* (*)(void*, const MethodInfo*);
using ChoiceFn = void (*)(void*, void*, int32_t, const MethodInfo*);
using SuggestionFn = void* (*)(void*, int32_t, const MethodInfo*);
using SkillHeightFn = float (*)(void*, void*, const MethodInfo*);

constexpr uint32_t kMethodAttrStatic = 0x10u;

struct Methods {
    Il2CppClass* segment = nullptr;
    Il2CppClass* array = nullptr;
    Il2CppClass* readOnly = nullptr;
    const MethodInfo* get = nullptr;
    const MethodInfo* put = nullptr;
    const MethodInfo* clone = nullptr;
    const MethodInfo* setText = nullptr;
    const MethodInfo* ctor = nullptr;
    const MethodInfo* setType = nullptr;
    int plain = 0;

    void Clear() noexcept {
        *this = Methods{};
    }
};

struct ConfigSnapshot {
    Phrases phrases;
    bool observeOnly = false;
    bool trace = false;
};

struct State {
    std::mutex configMutex;
    std::mutex snapshotMutex;
    bool configLoaded = false;
    bool hooksInstalled = false;
    std::atomic<bool> ready{false};
    std::atomic<SuggestionOriginCallback> registerSuggestionOrigin{nullptr};
    std::shared_ptr<const ConfigSnapshot> configSnapshot;
    Methods methods;

    ShowFn showOriginal = nullptr;
    HeightFn heightOriginal = nullptr;
    RefsFn refsOriginal = nullptr;
    StringShowFn stringOriginal = nullptr;
    PreRenderFn renderOriginal = nullptr;
    HoverFn hoverOriginal = nullptr;
    CopyFn copyOriginal = nullptr;
    GetterFn cloneOriginal = nullptr;
    ChoiceFn choiceOriginal = nullptr;
    SuggestionFn suggestionOriginal = nullptr;
    CopyFn selectedOriginal = nullptr;
    GetterFn flattenOriginal = nullptr;
    SkillHeightFn skillHeightOriginal[3]{};
    GetterFn skillOriginal[2]{};
    Il2CppClass* skillClass[2]{};

    std::atomic<unsigned> errors{0};
    std::atomic<uint32_t> ruleCount{0};
    std::atomic<unsigned> stringSamples{0};
    std::atomic<unsigned> renderSamples{0};
    std::atomic<unsigned> hoverSamples{0};
    std::atomic<unsigned> measureSamples{0};
    std::atomic<unsigned> refSamples{0};
    std::atomic<unsigned> skippedSamples{0};
    std::atomic<unsigned> samples[5][2]{};
};

State state;
thread_local bool preparing = false;

std::shared_ptr<const ConfigSnapshot> GetConfigSnapshot() {
    std::scoped_lock lock(state.snapshotMutex);
    return state.configSnapshot;
}

void SetConfigSnapshot(std::shared_ptr<const ConfigSnapshot> next) {
    std::scoped_lock lock(state.snapshotMutex);
    state.configSnapshot = std::move(next);
}

// LOCAL PATCH: RAII wrapper over Unity 6 pointer-sized Il2CppGcHandle via injectable Il2Cpp::GetApi().
class GcRef {
public:
    GcRef() = default;
    GcRef(const GcRef&) = delete;
    GcRef& operator=(const GcRef&) = delete;
    GcRef(GcRef&& other) noexcept : handle(std::exchange(other.handle, 0)) {}
    GcRef& operator=(GcRef&& other) noexcept {
        if (this != &other) {
            std::swap(handle, other.handle);
        }
        return *this;
    }
    ~GcRef() { Set(nullptr); }

    [[nodiscard]] void* Get() const noexcept {
        const auto& api = Il2Cpp::GetApi();
        return (handle && api.gchandle_get_target) ? api.gchandle_get_target(handle) : nullptr;
    }

    void Set(void* object = nullptr) noexcept {
        const auto& api = Il2Cpp::GetApi();
        if (object && handle && Get() == object) {
            return;
        }
        const Il2CppGcHandle next = (object && api.gchandle_new)
            ? api.gchandle_new(static_cast<Il2CppObject*>(object), false)
            : 0;
        if (handle && api.gchandle_free) {
            api.gchandle_free(handle);
        }
        handle = next;
    }

private:
    Il2CppGcHandle handle = 0;
};

template <typename T>
T* Required(T* obj) {
    if (!obj) {
        throw std::runtime_error("missing managed object");
    }
    return obj;
}

Il2CppClass* ObjectClass(void* obj) {
    auto* object = Required(static_cast<Il2CppObject*>(obj));
    const auto& api = Il2Cpp::GetApi();
    if (api.object_get_class) {
        return Required(api.object_get_class(object));
    }
    return Required(object->klass);
}

std::string TypeName(const Il2CppType* type) {
    const auto& api = Il2Cpp::GetApi();
    if (!api.type_get_name || !api.free_mem) {
        throw std::runtime_error("type_get_name or free_mem unavailable");
    }
    char* raw = api.type_get_name(Required(type));
    if (!raw) {
        throw std::runtime_error("missing type name");
    }
    std::string out(raw);
    api.free_mem(raw);
    return out;
}

Il2CppClass* FindClassRequired(const char* assembly, const char* ns, const char* name) {
    Il2CppClass* klass = Il2Cpp::FindClass(assembly, ns, name);
    if (!klass) {
        throw std::runtime_error(std::string("class missing: ") + ns + "." + name);
    }
    return klass;
}

const MethodInfo* FindMethodInHierarchy(Il2CppClass* klass, const char* name, int argCount) {
    const auto& api = Il2Cpp::GetApi();
    for (Il2CppClass* current = klass; current; current = api.class_get_parent ? api.class_get_parent(current) : nullptr) {
        if (const MethodInfo* method = Il2Cpp::FindMethod(current, name, argCount)) {
            return method;
        }
        if (api.class_get_method_from_name) {
            if (const MethodInfo* method = api.class_get_method_from_name(current, name, argCount)) {
                return method;
            }
        }
    }
    throw std::runtime_error(std::string("method missing: ") + name + "/" + std::to_string(argCount));
}

const MethodInfo* FindOverloadExact(
    Il2CppClass* klass,
    const char* name,
    std::initializer_list<const char*> paramTypes
) {
    const auto& api = Il2Cpp::GetApi();
    for (Il2CppClass* current = klass; current; current = api.class_get_parent ? api.class_get_parent(current) : nullptr) {
        void* iter = nullptr;
        while (const MethodInfo* method = api.class_get_methods(current, &iter)) {
            const char* mname = api.method_get_name(method);
            if (!mname || std::string_view(mname) != name) {
                continue;
            }
            if (api.method_get_param_count(method) != static_cast<uint32_t>(paramTypes.size())) {
                continue;
            }
            if (api.method_is_generic && api.method_is_generic(method)) {
                continue;
            }
            bool matches = true;
            uint32_t index = 0;
            for (const char* expected : paramTypes) {
                const Il2CppType* param = api.method_get_param(method, index++);
                const std::string actual = TypeName(param);
                if (actual != expected) {
                    matches = false;
                    break;
                }
            }
            if (matches) {
                return method;
            }
        }
    }
    throw std::runtime_error(std::string("overload missing: ") + name);
}

const Il2CppType* Param(const MethodInfo* method, uint32_t index) {
    const auto& api = Il2Cpp::GetApi();
    return Required(api.method_get_param(Required(method), index));
}

void CheckMethod(
    const MethodInfo* method,
    bool isStatic,
    const char* resultToken,
    std::initializer_list<const char*> args
) {
    const auto& api = Il2Cpp::GetApi();
    uint32_t implFlags = 0;
    const uint32_t flags = api.method_get_flags ? api.method_get_flags(Required(method), &implFlags) : 0;
    if (api.method_get_flags && (((flags & kMethodAttrStatic) != 0) != isStatic)) {
        throw std::runtime_error("unexpected calling convention");
    }
    if (api.method_get_return_type) {
        const std::string retName = TypeName(api.method_get_return_type(method));
        if (retName.find(resultToken) == std::string::npos) {
            throw std::runtime_error("unexpected return type: " + retName);
        }
    }
    uint32_t index = 0;
    for (const char* token : args) {
        const std::string actual = TypeName(Param(method, index++));
        if (actual.find(token) == std::string::npos ||
            (std::string_view(token) == "IReadOnlyList" && actual.find("ProduceDescriptionSegment") == std::string::npos) ||
            (std::string_view(token) == "Dictionary" && actual.find("ExamDescriptionType") == std::string::npos)) {
            throw std::runtime_error("unexpected argument: " + actual);
        }
    }
}

Il2CppObject* Invoke(const MethodInfo* method, void* obj, std::initializer_list<void*> params = {}) {
    const auto& api = Il2Cpp::GetApi();
    if (!api.runtime_invoke) {
        throw std::runtime_error("il2cpp_runtime_invoke unavailable");
    }
    Il2CppException* exception = nullptr;
    Il2CppObject* result = api.runtime_invoke(
        Required(method),
        obj,
        params.size() ? const_cast<void**>(params.begin()) : nullptr,
        &exception
    );
    if (exception) {
        auto* exObj = reinterpret_cast<Il2CppObject*>(exception);
        Il2CppClass* exClass = api.object_get_class ? api.object_get_class(exObj) : exObj->klass;
        const char* exNs = (exClass && api.class_get_namespace) ? api.class_get_namespace(exClass) : "";
        const char* exName = (exClass && api.class_get_name) ? api.class_get_name(exClass) : "Exception";
        throw std::runtime_error(std::string("managed exception: ") + (exNs ? exNs : "") + "." + (exName ? exName : "Exception"));
    }
    return result;
}

template <typename T>
T Unbox(Il2CppObject* obj) {
    const auto& api = Il2Cpp::GetApi();
    if (!api.object_unbox) {
        throw std::runtime_error("il2cpp_object_unbox unavailable");
    }
    return *static_cast<T*>(api.object_unbox(Required(obj)));
}

template <typename T>
T ReadField(void* obj, const char* fieldName) {
    if (!obj) {
        return T{};
    }
    const auto& api = Il2Cpp::GetApi();
    for (Il2CppClass* klass = ObjectClass(obj); klass; klass = api.class_get_parent ? api.class_get_parent(klass) : nullptr) {
        FieldInfo* field = api.class_get_field_from_name(klass, fieldName);
        if (!field) {
            continue;
        }
        T value{};
        if (api.field_get_value) {
            api.field_get_value(static_cast<Il2CppObject*>(obj), field, &value);
            return value;
        }
        if (api.field_get_offset) {
            const size_t offset = api.field_get_offset(field);
            std::memcpy(&value, static_cast<const uint8_t*>(obj) + offset, sizeof(T));
            return value;
        }
    }
    throw std::runtime_error(std::string("field missing: ") + fieldName);
}

int Constant(const char* typeName, const char* fieldName) {
    Il2CppClass* klass = FindClassRequired("Assembly-CSharp.dll", "Campus.Common.Proto.Client.Enums", typeName);
    const auto& api = Il2Cpp::GetApi();
    FieldInfo* field = api.class_get_field_from_name(klass, fieldName);
    if (!field) {
        throw std::runtime_error(std::string("enum missing: ") + typeName + "." + fieldName);
    }
    if (!api.field_static_get_value) {
        throw std::runtime_error("il2cpp_field_static_get_value unavailable");
    }
    int value = 0;
    api.field_static_get_value(field, &value);
    return value;
}

origins::RuntimeOps MakeOriginOps() {
    return origins::RuntimeOps{
        .weakNew = [](void* obj, bool trackResurrection) -> origins::Handle {
            const auto& api = Il2Cpp::GetApi();
            if (!obj || !api.gchandle_new_weakref) {
                return 0;
            }
            return api.gchandle_new_weakref(static_cast<Il2CppObject*>(obj), trackResurrection);
        },
        .weakTarget = [](origins::Handle handle) -> void* {
            const auto& api = Il2Cpp::GetApi();
            if (!handle || !api.gchandle_get_target) {
                return nullptr;
            }
            return api.gchandle_get_target(handle);
        },
        .weakRelease = [](origins::Handle handle) {
            const auto& api = Il2Cpp::GetApi();
            if (handle && api.gchandle_free) {
                api.gchandle_free(handle);
            }
        },
        .readTextField = [](void* obj) -> void* {
            return ReadField<void*>(obj, "text_");
        },
    };
}

void BindMethods(const MethodInfo* showMethod) {
    const auto& api = Il2Cpp::GetApi();
    auto& m = state.methods;
    m.segment = FindClassRequired("Assembly-CSharp.dll", "Campus.Common.Proto.Client.Common", "ProduceDescriptionSegment");
    if (!api.class_from_type || !api.array_class_get) {
        throw std::runtime_error("class_from_type or array_class_get unavailable");
    }
    m.readOnly = Required(api.class_from_type(Param(showMethod, 0)));
    m.array = Required(api.array_class_get(m.segment, 1u));
    Il2CppClass* arrayBase = FindClassRequired("mscorlib.dll", "System", "Array");
    m.get = FindOverloadExact(arrayBase, "GetValue", {"System.Int32"});
    m.put = FindOverloadExact(arrayBase, "SetValue", {"System.Object", "System.Int32"});
    m.clone = FindMethodInHierarchy(m.segment, "Clone", 0);
    m.setText = FindMethodInHierarchy(m.segment, "set_Text", 1);
    m.ctor = FindMethodInHierarchy(m.segment, ".ctor", 0);
    m.setType = FindMethodInHierarchy(m.segment, "set_ProduceDescriptionType", 1);
    m.plain = Constant("ProduceDescriptionType", "PlainText");
    if (!m.plain) {
        throw std::runtime_error("invalid plain text enum");
    }
}

std::string StringValue(void* str) {
    return str ? Il2Cpp::ManagedStringToUtf8(static_cast<const Il2CppString*>(str)) : std::string{};
}

void Root(GcRef& ref, void* obj) {
    ref.Set(Required(obj));
    Required(ref.Get());
}

void Warn(const char* where, const char* error) {
    if (state.errors.fetch_add(1, std::memory_order_relaxed) < 8) {
        engine_log::ErrorFmt("[Description] {}: {}; keeping original input", where, error);
    }
}

// A class implementing IReadOnlyList may have no Add/set_Item method.
// Access the source as read-only. Never use its capacity as a count.
struct Sequence {
    void* object = nullptr;
    Il2CppClass* klass = nullptr;
    const MethodInfo* item = nullptr;
    int count = 0;

    explicit Sequence(void* src) : object(src), klass(ObjectClass(src)) {
        const auto& api = Il2Cpp::GetApi();
        if (klass == state.methods.array) {
            count = api.array_length
                ? static_cast<int>(api.array_length(static_cast<Il2CppArray*>(src)))
                : static_cast<int>(static_cast<Il2CppArray*>(src)->maxLength);
            item = state.methods.get;
        } else {
            count = Unbox<int>(Invoke(FindMethodInHierarchy(klass, "get_Count", 0), src));
            item = FindMethodInHierarchy(klass, "get_Item", 1);
        }
    }

    void* At(int i) const {
        return Required(Invoke(item, object, {&i}));
    }
};

struct Snapshot {
    std::vector<void*> original;
    std::vector<Segment> parts;
    std::ostringstream log;

    // A visually plain segment can still carry a condition or effect.
    // Ignore unrelated text outside the phrase, including cost markers.
    bool PlainMetadataSafe(const Plan& plan, bool traceEnabled) {
        std::vector<unsigned> uses(parts.size());
        std::vector<bool> retained(parts.size());
        for (const auto& p : plan.output) {
            if (p.inserted) {
                continue;
            }
            ++uses.at(p.source);
            if (p.replacement.empty()) {
                retained.at(p.source) = true;
            }
        }
        for (size_t i = 0; i < parts.size(); ++i) {
            if (parts[i].kind != Kind::Plain || (retained[i] && uses[i] == 1)) {
                continue;
            }
            void* obj = original[i];
            auto reject = [&](const char* fieldName) {
                if (traceEnabled) {
                    log << " blocked[" << i << "]=" << fieldName;
                }
                return false;
            };
            // Protobuf Clone preserves these IDs. Never discard or duplicate
            // an origin, or transfer it to an unrelated, inserted prefix.
            if (uses[i] != 1) {
                for (const char* fieldName : {
                         "originProduceExamTriggerId_",
                         "originProduceExamEffectId_",
                         "originProduceCardStatusEnchantId_",
                     }) {
                    if (!StringValue(ReadField<void*>(obj, fieldName)).empty()) {
                        return reject(fieldName);
                    }
                }
            }
            for (const char* fieldName : {
                     "originMoveProduceExamTriggerId_",
                     "originMoveProduceExamEffectId_",
                 }) {
                if (!StringValue(ReadField<void*>(obj, fieldName)).empty()) {
                    return reject(fieldName);
                }
            }
            for (const char* fieldName : {
                     "produceCardGrowEffectType_",
                     "produceCardCategory_",
                     "produceCardMovePositionType_",
                     "produceStepType_",
                     "produceStepBusinessType_",
                     "targetLevel_",
                     "effectValue1_",
                     "effectValue2_",
                     "effectCount_",
                     "turn_",
                     "costValue_",
                     "originProduceCardMoveEffectTriggerType_",
                 }) {
                if (ReadField<int>(obj, fieldName)) {
                    return reject(fieldName);
                }
            }
        }
        return true;
    }

    bool Read(const Sequence& src, bool debug, bool readAttributes) {
        original.reserve(static_cast<size_t>(src.count));
        parts.reserve(static_cast<size_t>(src.count));
        for (int i = 0; i < src.count; ++i) {
            void* obj = src.At(i);
            if (ObjectClass(obj) != state.methods.segment) {
                throw std::runtime_error("unexpected segment type");
            }
            original.push_back(obj);
            const int type = ReadField<int>(obj, "produceDescriptionType_");
            Segment seg;
            seg.type = type;
            seg.effect = ReadField<int>(obj, "examEffectType_");
            seg.exam = ReadField<int>(obj, "examDescriptionType_");
            seg.target = StringValue(ReadField<void*>(obj, "targetId_"));
            if (readAttributes) {
                seg.category = ReadField<int>(obj, "produceCardCategory_");
                seg.position = ReadField<int>(obj, "produceCardMovePositionType_");
                seg.step = ReadField<int>(obj, "produceStepType_");
            }
            if (type == state.methods.plain || debug) {
                seg.text = StringValue(ReadField<void*>(obj, "text_"));
            }
            if (type == state.methods.plain) {
                seg.kind = Kind::Plain;
                seg.editable = !seg.effect && !seg.exam && seg.target.empty() &&
                    StringValue(ReadField<void*>(obj, "produceDescriptionSwapId_")).empty() &&
                    !ReadField<bool>(obj, "isCost_") &&
                    !ReadField<bool>(obj, "isOnlyOutGame_") &&
                    !ReadField<bool>(obj, "changeColor_") &&
                    !ReadField<bool>(obj, "<IsCustomized>k__BackingField");
            }
            if (debug) {
                log << " [" << i << " type=" << type << " effect=" << seg.effect
                    << " exam=" << seg.exam << " id=" << seg.target << " text=" << seg.text << "]";
            }
            parts.push_back(std::move(seg));
        }
        return true;
    }
};

// Managed setters perform the GC write barrier. Keep the new collection
// rooted until the original method returns. No reference survives a call.
void Materialize(const Sequence& src, const Snapshot& snap, const Plan& plan, GcRef& keep) {
    const auto& api = Il2Cpp::GetApi();
    const auto& m = state.methods;
    const MethodInfo* append = nullptr;
    if (api.class_is_assignable_from && api.class_is_assignable_from(m.readOnly, m.array)) {
        if (!api.array_new) {
            throw std::runtime_error("il2cpp_array_new unavailable");
        }
        Root(keep, api.array_new(m.segment, static_cast<uintptr_t>(plan.output.size())));
    } else {
        const char* rawName = api.class_get_name ? api.class_get_name(src.klass) : nullptr;
        const std::string className = rawName ? rawName : "";
        if (className != "List`1" && className != "RepeatedField`1") {
            throw std::runtime_error("unsupported read-only collection");
        }
        append = FindOverloadExact(
            src.klass,
            "Add",
            {"Campus.Common.Proto.Client.Common.ProduceDescriptionSegment"}
        );
        if (!api.object_new) {
            throw std::runtime_error("il2cpp_object_new unavailable");
        }
        Root(keep, api.object_new(src.klass));
        Invoke(FindMethodInHierarchy(src.klass, ".ctor", 0), keep.Get());
    }

    int dest = 0;
    auto insert = [&](void* obj) {
        if (append) {
            Invoke(append, keep.Get(), {obj});
        } else {
            Invoke(m.put, keep.Get(), {obj, &dest});
        }
        ++dest;
    };

    const bool valid = Project(
        snap.parts,
        plan,
        [&](size_t i) { insert(snap.original[i]); },
        [&](size_t i, const std::string& replacement) {
            GcRef copy;
            if (plan.output.at(static_cast<size_t>(dest)).inserted) {
                if (!api.object_new) {
                    throw std::runtime_error("il2cpp_object_new unavailable");
                }
                Root(copy, api.object_new(m.segment));
                Invoke(m.ctor, copy.Get());
                int plainType = m.plain;
                Invoke(m.setType, copy.Get(), {&plainType});
            } else {
                Root(copy, Invoke(m.clone, snap.original[i]));
                if (copy.Get() == snap.original[i]) {
                    throw std::runtime_error("clone returned source");
                }
            }
            Invoke(m.setText, copy.Get(), {Required(Il2Cpp::NewStringUtf8(replacement))});
            insert(copy.Get());
        }
    );
    if (!valid || dest != static_cast<int>(plan.output.size())) {
        throw std::runtime_error("invalid plan");
    }
}

enum class Pass { Display, Measure, References, Text, SkillHeight };

void* Prepare(Pass pass, void* view, void* input, void* dictionary, GcRef& keep) {
    // LOCAL PATCH: Respect Config::IsEnabled(), Config::DescriptionOrdering(), and Config::UseMasterTrans().
    if (!state.ready.load(std::memory_order_acquire) || !input || preparing ||
        !Config::IsEnabled() || !Config::DescriptionOrdering() || !Config::UseMasterTrans()) {
        return input;
    }
    const auto cfg = GetConfigSnapshot();
    if (!cfg) {
        return input;
    }
    preparing = true;
    struct ResetGuard {
        ~ResetGuard() { preparing = false; }
    } resetGuard;

    const char* label = pass == Pass::Display ? "display"
        : pass == Pass::Measure ? "measure"
        : pass == Pass::References ? "references"
        : pass == Pass::Text ? "text"
        : "skill-height";
    try {
        const auto& api = Il2Cpp::GetApi();
        const int lane = static_cast<int>(pass);
        Sequence src(input);
        if (src.count < 1) {
            return input;
        }
        Snapshot snap;
        if (!snap.Read(
                src,
                cfg->trace && state.samples[lane][0].load(std::memory_order_relaxed) < 6,
                cfg->phrases.attributes
            )) {
            return input;
        }
        const auto sources = origins::Resolve(snap.original);
        const Plan plan = cfg->phrases.Reorder(snap.parts, sources);
        if (plan.rule != Rule::None && !snap.PlainMetadataSafe(plan, cfg->trace)) {
            if (cfg->trace && state.skippedSamples.fetch_add(1, std::memory_order_relaxed) < 6) {
                engine_log::InfoFmt(
                    "[Description] {} skipped: extra plain metadata{}",
                    label,
                    snap.log.str()
                );
            }
            return input;
        }
        const int kind = static_cast<int>(plan.rule);
        if (cfg->trace &&
            state.samples[lane][kind].fetch_add(1, std::memory_order_relaxed) < (kind ? 80u : 6u)) {
            std::ostringstream mapping;
            for (size_t i = 0; i < sources.size(); ++i) {
                const auto& s = sources[i];
                if (s.owner.empty()) {
                    continue;
                }
                if (!i || sources[i - 1].owner != s.owner || sources[i - 1].index + 1 != s.index) {
                    mapping << " source[" << i << "]=" << s.owner << "[" << s.index << "]";
                }
            }
            for (const auto& part : plan.output) {
                mapping << " " << (part.inserted ? "+" : std::to_string(part.source))
                        << (part.replacement.empty() ? "" : ("=" + part.replacement));
            }
            const char* listName = (api.class_get_name && src.klass) ? api.class_get_name(src.klass) : "?";
            engine_log::InfoFmt(
                "[Description] {} view={:p} list={} count={} dictionary={:p} rule={}/{} observe={}{} ->{}",
                label,
                static_cast<const void*>(view),
                listName ? listName : "?",
                src.count,
                static_cast<const void*>(dictionary),
                kind,
                plan.names,
                static_cast<int>(cfg->observeOnly),
                snap.log.str(),
                mapping.str()
            );
        }
        if (cfg->observeOnly || !kind) {
            return input;
        }
        Materialize(src, snap, plan, keep);
        return keep.Get();
    } catch (const std::exception& e) {
        Warn(label, e.what());
        return input;
    } catch (...) {
        Warn(label, "unknown exception");
        return input;
    }
}

void Display(void* view, void* src, void* dict, const MethodInfo* method) {
    GcRef keep;
    void* list = src;
    try {
        list = Prepare(Pass::Display, view, src, dict, keep);
    } catch (...) {
        list = src;
    }
    state.showOriginal(view, list, dict, method);
}

float Measure(void* view, float width, void* src, void* dict, const MethodInfo* method) {
    GcRef keep;
    void* list = src;
    try {
        list = Prepare(Pass::Measure, view, src, dict, keep);
    } catch (...) {
        list = src;
    }
    const float height = state.heightOriginal(view, width, list, dict, method);
    const auto cfg = GetConfigSnapshot();
    if (cfg && cfg->trace && (cfg->observeOnly || list != src) &&
        state.measureSamples.fetch_add(1, std::memory_order_relaxed) < 8) {
        engine_log::InfoFmt("[Description] measured view={:p} width={:.2f} height={:.2f}", static_cast<const void*>(view), width, height);
    }
    return height;
}

void* References(void* src, bool child, bool exam, bool battle, const MethodInfo* method) {
    GcRef keep;
    void* list = src;
    try {
        list = Prepare(Pass::References, nullptr, src, nullptr, keep);
    } catch (...) {
        list = src;
    }
    void* result = state.refsOriginal(list, child, exam, battle, method);
    const auto cfg = GetConfigSnapshot();
    if (cfg && cfg->trace && result && (cfg->observeOnly || list != src) &&
        state.refSamples.fetch_add(1, std::memory_order_relaxed) < 12) {
        try {
            Sequence refs(result);
            std::ostringstream names;
            for (int i = 0; i < refs.count && i < 12; ++i) {
                names << " [" << i << "]=" << StringValue(ReadField<void*>(refs.At(i), "<Name>k__BackingField"));
            }
            engine_log::InfoFmt("[Description] reference names count={}{}", refs.count, names.str());
        } catch (const std::exception& e) {
            Warn("reference trace", e.what());
        } catch (...) {
            Warn("reference trace", "unknown exception");
        }
    }
    return result;
}

void StringDisplay(void* view, void* text, const MethodInfo* method) {
    if (state.ready.load(std::memory_order_acquire) &&
        state.stringSamples.fetch_add(1, std::memory_order_relaxed) < 6) {
        engine_log::InfoFmt("[Description] string overload view={:p} (unchanged)", static_cast<const void*>(view));
    }
    state.stringOriginal(view, text, method);
}

void Hovered(void* from, void* button, const MethodInfo* method) {
    if (state.ready.load(std::memory_order_acquire) &&
        state.hoverSamples.fetch_add(1, std::memory_order_relaxed) < 24) {
        try {
            const int type = ReadField<int>(from, "<Type>k__BackingField");
            const std::string name = StringValue(ReadField<void*>(from, "<DirectName>k__BackingField"));
            engine_log::InfoFmt("[Description] hover button={:p} sourceType={} name={}", static_cast<const void*>(button), type, name);
        } catch (const std::exception& e) {
            Warn("hover", e.what());
        } catch (...) {
            Warn("hover", "unknown exception");
        }
    }
    state.hoverOriginal(from, button, method);
}

std::string Indices(void* list) {
    if (!list) {
        return "-";
    }
    Il2CppClass* type = ObjectClass(list);
    const int count = Unbox<int>(Invoke(FindMethodInHierarchy(type, "get_Count", 0), list));
    std::ostringstream os;
    const MethodInfo* get = FindMethodInHierarchy(type, "get_Item", 1);
    for (int i = 0; i < count && i < 24; ++i) {
        os << Unbox<int>(Invoke(get, list, {&i})) << ",";
    }
    return os.str();
}

void Rendered(void* view, void* textInfo, const MethodInfo* method) {
    state.renderOriginal(view, textInfo, method);
    if (!state.ready.load(std::memory_order_acquire) || !view || !textInfo ||
        state.renderSamples.load(std::memory_order_relaxed) >= 32) {
        return;
    }
    try {
        void* tmp = ReadField<void*>(view, "_text");
        const std::string shown = StringValue(ReadField<void*>(tmp, "m_text"));
        void* setter = ReadField<void*>(view, "_buffIconSetter");
        void* bg = ReadField<void*>(view, "_buffBgSetter");
        void* hits = ReadField<void*>(setter, "_hitIndexList");
        void* hints = ReadField<void*>(bg, "_startPositionHints");
        void* links = ReadField<void*>(textInfo, "linkInfo");
        const int count = ReadField<int>(textInfo, "linkCount");
        std::ostringstream ranges;
        for (int i = 0; links && i < count && i < 12; ++i) {
            void* entry = Invoke(state.methods.get, links, {&i});
            ranges << " [" << ReadField<int>(entry, "linkTextfirstCharacterIndex")
                   << "+" << ReadField<int>(entry, "linkTextLength") << "]";
        }
        if (state.renderSamples.fetch_add(1, std::memory_order_relaxed) < 32) {
            const bool exam = Unbox<bool>(Invoke(FindMethodInHierarchy(ObjectClass(view), "get_IsExamText", 0), view));
            const bool battle = Unbox<bool>(Invoke(FindMethodInHierarchy(ObjectClass(view), "get_IsBattleText", 0), view));
            engine_log::InfoFmt(
                "[Description] pre-render view={:p} exam={} battle={} chars={} lines={} iconIndices={} bgHints={} links={}{} text={}",
                static_cast<const void*>(view),
                static_cast<int>(exam),
                static_cast<int>(battle),
                ReadField<int>(textInfo, "characterCount"),
                ReadField<int>(textInfo, "lineCount"),
                Indices(hits),
                Indices(hints),
                count,
                ranges.str(),
                shown
            );
        }
    } catch (const std::exception& e) {
        Warn("render trace", e.what());
    } catch (...) {
        Warn("render trace", "unknown exception");
    }
}

// Never annotate protobufs. Game-created copies inherit a weak association.
// Copies made by Materialize itself are already in display order.
void CopySegment(void* self, void* other, const MethodInfo* method) {
    state.copyOriginal(self, other, method);
    if (!preparing && state.ready.load(std::memory_order_acquire)) {
        try {
            origins::Inherit(other, self);
        } catch (...) {
        }
    }
}

void* CloneSegment(void* self, const MethodInfo* method) {
    void* copy = state.cloneOriginal(self, method);
    if (!preparing && state.ready.load(std::memory_order_acquire)) {
        try {
            origins::Inherit(self, copy);
        } catch (...) {
        }
    }
    return copy;
}

// Filter/search also calls GetDescriptionText. Only project the list while
// these two UI callers are flattening it, before the source identity is lost.
struct TextScope {
    inline static thread_local unsigned depth = 0;
    TextScope() noexcept { ++depth; }
    ~TextScope() noexcept { --depth; }
};

void ChoiceSelected(void* self, void* view, int32_t index, const MethodInfo* method) {
    TextScope scope;
    state.choiceOriginal(self, view, index, method);
}

void CardSelected(void* self, void* card, const MethodInfo* method) {
    TextScope scope;
    state.selectedOriginal(self, card, method);
}

void* GetSuggestion(void* model, int32_t index, const MethodInfo* method) {
    void* item = state.suggestionOriginal(model, index, method);
    if (item && state.ready.load(std::memory_order_acquire)) {
        if (const SuggestionOriginCallback cb = state.registerSuggestionOrigin.load(std::memory_order_acquire)) {
            try {
                if (void* list = ReadField<void*>(item, "produceDescriptions_")) {
                    cb(item, "ProduceStepEventSuggestion", "produceDescriptions", list);
                }
            } catch (...) {
            }
        }
    }
    return item;
}

void* Flatten(void* segments, const MethodInfo* method) {
    GcRef keep;
    if (TextScope::depth) {
        try {
            segments = Prepare(Pass::Text, nullptr, segments, nullptr, keep);
        } catch (...) {
        }
    }
    return state.flattenOriginal(segments, method);
}

// These heights are computed via Select(Text) + Join, not the standard
// description view. Substitute only the getter result during that call.
struct HeightScope {
    inline static thread_local HeightScope* active = nullptr;
    HeightScope* previous = active;
    GcRef projection;
    HeightScope() noexcept { active = this; }
    ~HeightScope() noexcept { active = previous; }
};

template <int I>
float MeasureSkill(void* view, void* model, const MethodInfo* method) {
    HeightScope scope;
    return state.skillHeightOriginal[I](view, model, method);
}

template <int I>
void* SkillList(void* item, const MethodInfo* method) {
    void* list = state.skillOriginal[I](item, method);
    if (!item || !list || !state.ready.load(std::memory_order_acquire) || preparing || !HeightScope::active) {
        return list;
    }
    try {
        // CRITICAL ICF x297 GUARD: IL2CPP shares ProduceSkill.get_DescriptionList with 297 getters.
        if (ObjectClass(item) != state.skillClass[I]) {
            return list;
        }
        return Prepare(Pass::SkillHeight, nullptr, list, nullptr, HeightScope::active->projection);
    } catch (...) {
        return list;
    }
}

template <typename Fn>
void Attach(const char* hookName, const MethodInfo* method, Fn detour, Fn& originalOut, int& count) {
    void* target = Il2Cpp::MethodPointer(Required(method));
    if (!target) {
        throw std::runtime_error(std::string("null methodPointer for ") + hookName);
    }
    const int32_t status = HookBridge::RegisterTargetHook(
        hookName,
        target,
        reinterpret_cast<void*>(detour),
        reinterpret_cast<void**>(&originalOut)
    );
    if (status != GKM_PLUGIN_OK || !originalOut) {
        throw std::runtime_error(std::string("cannot install hook ") + hookName + " status=" + std::to_string(status));
    }
    ++count;
}

template <typename BindFn>
void OptionalSource(const char* label, BindFn&& bind) {
    try {
        std::forward<BindFn>(bind)();
    } catch (const std::exception& e) {
        engine_log::ErrorFmt("[Description] optional source path {} unavailable: {}", label, e.what());
    }
}

template <int I>
void BindSkillHeight(const char* typeName, const char* modelToken, int& count) {
    OptionalSource(typeName, [&] {
        Il2CppClass* klass = FindClassRequired("Assembly-CSharp.dll", "Campus.OutGame", typeName);
        const MethodInfo* method = FindMethodInHierarchy(klass, "CalculateDescriptionAreaHeight", 1);
        CheckMethod(method, false, "System.Single", {modelToken});
        const std::string hookName = std::string(typeName) + ".CalculateDescriptionAreaHeight";
        Attach(hookName.c_str(), method, MeasureSkill<I>, state.skillHeightOriginal[I], count);
    });
}

template <int I>
void BindSkillList(const char* ns, const char* typeName, int& count) {
    OptionalSource(typeName, [&] {
        Il2CppClass* klass = FindClassRequired("Assembly-CSharp.dll", ns, typeName);
        const MethodInfo* method = FindMethodInHierarchy(klass, "get_DescriptionList", 0);
        CheckMethod(method, false, "IReadOnlyList", {});
        const auto& api = Il2Cpp::GetApi();
        if (api.method_get_return_type &&
            TypeName(api.method_get_return_type(method)).find("ProduceDescriptionSegment") == std::string::npos) {
            throw std::runtime_error("unexpected skill list element");
        }
        state.skillClass[I] = klass;
        const std::string hookName = std::string(typeName) + ".get_DescriptionList";
        Attach(hookName.c_str(), method, SkillList<I>, state.skillOriginal[I], count);
    });
}

void InstallSources(int& count) {
    OptionalSource("segment copy", [&] {
        const MethodInfo* copy = FindOverloadExact(
            state.methods.segment,
            ".ctor",
            {"Campus.Common.Proto.Client.Common.ProduceDescriptionSegment"}
        );
        CheckMethod(copy, false, "System.Void", {"ProduceDescriptionSegment"});
        Attach("ProduceDescriptionSegment..ctor(copy)", copy, CopySegment, state.copyOriginal, count);
    });
    OptionalSource("segment clone", [&] {
        CheckMethod(state.methods.clone, false, "ProduceDescriptionSegment", {});
        Attach("ProduceDescriptionSegment.Clone", state.methods.clone, CloneSegment, state.cloneOriginal, count);
    });
    OptionalSource("description text", [&] {
        Il2CppClass* extensions = FindClassRequired("Assembly-CSharp.dll", "Campus.InGame", "ExamExtensions");
        const auto& api = Il2Cpp::GetApi();
        void* iter = nullptr;
        while (const MethodInfo* method = api.class_get_methods(extensions, &iter)) {
            const char* mname = api.method_get_name(method);
            if (!mname || std::string_view(mname) != "GetDescriptionText" ||
                api.method_get_param_count(method) != 1) {
                continue;
            }
            const std::string paramName = TypeName(Param(method, 0));
            if (paramName.find("IEnumerable") == std::string::npos ||
                paramName.find("ProduceDescriptionSegment") == std::string::npos) {
                continue;
            }
            CheckMethod(method, true, "System.String", {"IEnumerable"});
            Attach("ExamExtensions.GetDescriptionText", method, Flatten, state.flattenOriginal, count);
            return;
        }
        throw std::runtime_error("missing segment overload");
    });
    if (state.flattenOriginal) {
        OptionalSource("event choice", [&] {
            Il2CppClass* klass = FindClassRequired(
                "Assembly-CSharp.dll",
                "Campus.InGame.Schedule",
                "ScheduleEventScreenPresenter"
            );
            const MethodInfo* method = FindMethodInHierarchy(klass, "OnProduceChoicesViewSelected", 2);
            CheckMethod(method, false, "System.Void", {"ProduceChoicesView", "System.Int32"});
            Attach(
                "ScheduleEventScreenPresenter.OnProduceChoicesViewSelected",
                method,
                ChoiceSelected,
                state.choiceOriginal,
                count
            );
        });
        OptionalSource("event description", [&] {
            Il2CppClass* klass = FindClassRequired(
                "Assembly-CSharp.dll",
                "Campus.InGame.Schedule",
                "ScheduleEventModel"
            );
            const MethodInfo* method = FindMethodInHierarchy(klass, "GetSuggestion", 1);
            CheckMethod(method, false, "ProduceStepEventSuggestion", {"System.Int32"});
            Attach("ScheduleEventModel.GetSuggestion", method, GetSuggestion, state.suggestionOriginal, count);
        });
        OptionalSource("selected card", [&] {
            Il2CppClass* klass = FindClassRequired(
                "Assembly-CSharp.dll",
                "Campus.OutGame.Remake",
                "MemoryRemakeBattlePrepareScreenView"
            );
            const MethodInfo* method = FindMethodInHierarchy(klass, "SetSelectedCard", 1);
            CheckMethod(method, false, "System.Void", {"ProduceCardData"});
            Attach(
                "MemoryRemakeBattlePrepareScreenView.SetSelectedCard",
                method,
                CardSelected,
                state.selectedOriginal,
                count
            );
        });
    }
    BindSkillList<0>("Campus.Common.Proto.Client.Master", "ProduceSkill", count);
    BindSkillList<1>("Campus.OutGame", "SupportCardSkillDetailInfo", count);
    BindSkillHeight<0>(
        "ProduceSelectInfoSkillListIdolCardProduceSkillView",
        "ProduceSelectInfoSkillListIdolCardProduceSkillItemModel",
        count
    );
    BindSkillHeight<1>(
        "ProduceSelectInfoSkillListMemoryView",
        "ProduceSelectInfoSkillListMemoryItemModel",
        count
    );
    BindSkillHeight<2>(
        "ProduceSelectInfoSkillListSupportCardView",
        "ProduceSelectInfoSkillListSupportCardItemModel",
        count
    );
}

} // namespace

void SetSuggestionOriginCallback(SuggestionOriginCallback callback) noexcept {
    state.registerSuggestionOrigin.store(callback, std::memory_order_release);
}

bool LoadConfig(
    const std::filesystem::path& localFilesDir,
    const GakumasLocal::Vfs::OverlayVfs* vfs
) {
    std::scoped_lock lock(state.configMutex);

    auto disableConfig = [&]() -> bool {
        state.ready.store(false, std::memory_order_release);
        state.configLoaded = false;
        SetConfigSnapshot(nullptr);
        state.ruleCount.store(0, std::memory_order_relaxed);
        origins::Reset();
        return false;
    };

    std::string rawJson;
    if (vfs) {
        if (!vfs->ReadFile("descriptionOrder.json", rawJson)) {
            return disableConfig();
        }
    } else {
        const std::filesystem::path configPath = localFilesDir / "descriptionOrder.json";
        std::ifstream file(configPath, std::ios::binary);
        if (!file) {
            return disableConfig();
        }
        rawJson.assign((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    }

    try {
        const auto cfg = nlohmann::json::parse(rawJson);
        const std::string mode = cfg.value("mode", "apply");
        if (mode == "off") {
            engine_log::Info("[Description] disabled by descriptionOrder.json mode=off");
            return disableConfig();
        }
        if (mode != "apply" && mode != "observe") {
            throw std::runtime_error("unknown descriptionOrder mode");
        }
        if (!Il2Cpp::IsReady()) {
            throw std::runtime_error("IL2CPP API not ready");
        }

        auto next = std::make_shared<ConfigSnapshot>();
        next->observeOnly = (mode == "observe");
        next->trace = cfg.value("trace", false);
        next->phrases.Load(
            cfg.at("rules"),
            Constant,
            [](const std::string& ruleName, const char* reason) {
                engine_log::ErrorFmt("[Description] skipped rule {}: {}", ruleName, reason);
            },
            cfg.value("sourceRequired", false)
        );
        if (!next->phrases.count && !next->observeOnly) {
            return disableConfig();
        }
        const uint32_t count = static_cast<uint32_t>(next->phrases.count);
        origins::Configure(next->phrases.owners, MakeOriginOps());
        SetConfigSnapshot(std::move(next));
        state.ruleCount.store(count, std::memory_order_relaxed);
        state.configLoaded = true;
        // Restore ready flag on hot-reload when hooks are already installed.
        if (state.hooksInstalled) {
            state.ready.store(true, std::memory_order_release);
        }
        return true;
    } catch (const std::exception& e) {
        engine_log::ErrorFmt("[Description] disabled: {}", e.what());
        return disableConfig();
    }
}

int InstallHooks() {
    std::scoped_lock lock(state.configMutex);
    if (!state.configLoaded || state.hooksInstalled) {
        return 0;
    }
    const auto cfg = GetConfigSnapshot();
    if (!cfg) {
        return 0;
    }
    if (!Config::IsEnabled() || !Config::DescriptionOrdering()) {
        return 0;
    }
    if (!Il2Cpp::IsReady()) {
        engine_log::Error("[Description] cannot install hooks: IL2CPP API not ready");
        return 0;
    }

    int installed = 0;
    try {
        Il2CppClass* view = FindClassRequired("Assembly-CSharp.dll", "Campus.Common", "ProduceDescriptionView");
        Il2CppClass* util = FindClassRequired("Assembly-CSharp.dll", "Campus.Common", "ProduceDescriptionUtility");
        const MethodInfo* show = FindMethodInHierarchy(view, "SetDescription", 2);
        const MethodInfo* measure = FindMethodInHierarchy(view, "CalculatePreferredHeight", 3);
        const MethodInfo* refs = FindMethodInHierarchy(util, "GetReferenceList", 4);
        CheckMethod(show, false, "System.Void", {"IReadOnlyList", "Dictionary"});
        CheckMethod(measure, false, "System.Single", {"System.Single", "IReadOnlyList", "Dictionary"});
        CheckMethod(
            refs,
            true,
            "ProduceDescriptionReferenceData",
            {"IReadOnlyList", "System.Boolean", "System.Boolean", "System.Boolean"}
        );

        BindMethods(show);
        Attach("ProduceDescriptionView.CalculatePreferredHeight", measure, Measure, state.heightOriginal, installed);
        Attach("ProduceDescriptionUtility.GetReferenceList", refs, References, state.refsOriginal, installed);
        Attach("ProduceDescriptionView.SetDescription", show, Display, state.showOriginal, installed);

        if (!cfg->phrases.owners.empty()) {
            InstallSources(installed);
        }

        state.hooksInstalled = true;
        state.ready.store(true, std::memory_order_release);
        engine_log::InfoFmt(
            "[Description] enabled mode={} trace={} rules={} owners={} hooks={}",
            cfg->observeOnly ? "observe" : "apply",
            static_cast<int>(cfg->trace),
            cfg->phrases.count,
            cfg->phrases.owners.size(),
            installed
        );

        if (cfg->trace) {
            OptionalSource("string probe", [&] {
                const MethodInfo* str = FindMethodInHierarchy(view, "SetDescription", 1);
                CheckMethod(str, false, "System.Void", {"System.String"});
                Attach("ProduceDescriptionView.SetDescription(string)", str, StringDisplay, state.stringOriginal, installed);
            });
            OptionalSource("render probe", [&] {
                const MethodInfo* render = FindMethodInHierarchy(view, "OnPreRenderText", 1);
                CheckMethod(render, false, "System.Void", {"TMP_TextInfo"});
                Attach("ProduceDescriptionView.OnPreRenderText", render, Rendered, state.renderOriginal, installed);
            });
            OptionalSource("hover probe", [&] {
                const MethodInfo* hover = FindMethodInHierarchy(util, "ShowEffectDescriptionHover", 2);
                CheckMethod(hover, true, "System.Void", {"ProduceDescriptionFromData", "CampusButton"});
                Attach("ProduceDescriptionUtility.ShowEffectDescriptionHover", hover, Hovered, state.hoverOriginal, installed);
            });
        }
    } catch (const std::exception& e) {
        state.ready.store(false, std::memory_order_release);
        engine_log::ErrorFmt("[Description] hook installation failed: {}", e.what());
    }
    return installed;
}

uint32_t GetRuleCount() noexcept {
    return state.ruleCount.load(std::memory_order_relaxed);
}

void Reset() {
    std::scoped_lock lock(state.configMutex);
    state.ready.store(false, std::memory_order_release);
    state.configLoaded = false;
    state.hooksInstalled = false;
    SetConfigSnapshot(nullptr);
    state.methods.Clear();
    origins::Reset();

    // Keep *Original trampolines intact so any in-flight hook during shutdown still forwards safely.
    for (auto& klass : state.skillClass) {
        klass = nullptr;
    }

    state.errors.store(0, std::memory_order_relaxed);
    state.ruleCount.store(0, std::memory_order_relaxed);
    state.stringSamples.store(0, std::memory_order_relaxed);
    state.renderSamples.store(0, std::memory_order_relaxed);
    state.hoverSamples.store(0, std::memory_order_relaxed);
    state.measureSamples.store(0, std::memory_order_relaxed);
    state.refSamples.store(0, std::memory_order_relaxed);
    state.skippedSamples.store(0, std::memory_order_relaxed);
    for (auto& lane : state.samples) {
        for (auto& counter : lane) {
            counter.store(0, std::memory_order_relaxed);
        }
    }
    preparing = false;
}

} // namespace GkmLocalization::MirrorHooks::Description
