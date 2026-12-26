/**
 * @file master_hooks.cpp
 * @brief Mirror of upstream MasterLocal.cpp FieldController, LocalizeMasterItem,
 *        RegisterDescriptionList, and MessageExtensions.MergeFrom hook.
 *
 * Key Mechanisms:
 * - Wildcard Span Binding: Matches ReadOnlySpan<byte> with "*ReadOnlySpan*" in MergeFrom signature
 *   so generic/span name formatting drift never breaks hook binding or selects byte[].
 * - Zero-Allocation Accessor Cache: Uses a value-keyed {Class*, string_view, kind} hash
 *   with transparent lookup plus per-Class ListView caching and reusable key buffers.
 * - Description Provenance Linkage: Calls DescriptionOrigins::Register with exact indices.
 */

#include "mirror/hooks/master_hooks.hpp"

#include "mirror/engine/description_origins.hpp"
#include "mirror/engine/master_local_rules.hpp"
#include "mirror/hooks/mirror_state.hpp"
#include "shell/host/config.hpp"
#include "shell/host/hook_bridge.hpp"
#include "shell/il2cpp/api.hpp"
#include "shell/il2cpp/managed.hpp"

#include <cctype>
#include <cstdint>
#include <cstring>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace GkmLocalization::MirrorHooks::Master {
namespace {

using GakumasLocal::MasterLocal::JsonValueType;
using GakumasLocal::MasterLocal::TableLocalData;
using Il2Cpp::FieldInfo;
using Il2Cpp::Il2CppClass;
using Il2Cpp::Il2CppObject;
using Il2Cpp::Il2CppString;
using Il2Cpp::Il2CppType;
using Il2Cpp::MethodInfo;

// IL2CPP System.ReadOnlySpan<byte>: ByReference<byte> followed by Int32 length.
struct ReadOnlySpanByte {
    const uint8_t* data;
    int32_t length;
};
static_assert(sizeof(ReadOnlySpanByte) == 16);

using MergeFromFn = void (*)(void*, ReadOnlySpanByte, bool, void*, const MethodInfo*);
MergeFromFn mergeFromOrig = nullptr;

// LOCAL PATCH: Zero-allocation value-keyed accessor cache with transparent lookup.
enum class AccessorKind : uint8_t {
    Getter = 0,
    Setter = 1,
    Field = 2,
};

struct AccessorKey {
    Il2CppClass* klass = nullptr;
    std::string name;
    AccessorKind kind = AccessorKind::Getter;
};

struct AccessorKeyView {
    Il2CppClass* klass = nullptr;
    std::string_view name;
    AccessorKind kind = AccessorKind::Getter;
};

struct AccessorKeyHash {
    using is_transparent = void;

    [[nodiscard]] size_t operator()(const AccessorKeyView& key) const noexcept {
        size_t seed = std::hash<const void*>{}(key.klass);
        seed ^= std::hash<std::string_view>{}(key.name) + 0x9e3779b9u + (seed << 6) + (seed >> 2);
        seed ^= static_cast<size_t>(key.kind) + 0x9e3779b9u + (seed << 6) + (seed >> 2);
        return seed;
    }

    [[nodiscard]] size_t operator()(const AccessorKey& key) const noexcept {
        return (*this)(AccessorKeyView{key.klass, key.name, key.kind});
    }
};

struct AccessorKeyEqual {
    using is_transparent = void;

    [[nodiscard]] bool operator()(const AccessorKey& lhs, const AccessorKey& rhs) const noexcept {
        return lhs.klass == rhs.klass && lhs.kind == rhs.kind && lhs.name == rhs.name;
    }

    [[nodiscard]] bool operator()(const AccessorKey& lhs, const AccessorKeyView& rhs) const noexcept {
        return lhs.klass == rhs.klass && lhs.kind == rhs.kind && lhs.name == rhs.name;
    }

    [[nodiscard]] bool operator()(const AccessorKeyView& lhs, const AccessorKey& rhs) const noexcept {
        return lhs.klass == rhs.klass && lhs.kind == rhs.kind && lhs.name == rhs.name;
    }
};

struct CachedAccessor {
    const MethodInfo* method = nullptr;
    FieldInfo* field = nullptr;
    size_t fieldOffset = 0;
    bool isEnumReturn = false;
    Il2CppClass* returnClass = nullptr;
};

struct ListView {
    const MethodInfo* getCount = nullptr;
    const MethodInfo* getItem = nullptr;
    const MethodInfo* add = nullptr;
};

std::mutex cacheMutex;
std::unordered_map<AccessorKey, CachedAccessor, AccessorKeyHash, AccessorKeyEqual> accessorCache;
std::unordered_map<Il2CppClass*, ListView> listViewCache;
std::unordered_map<Il2CppClass*, std::unordered_map<int32_t, std::string>> enumMapCache;
Il2CppClass* listStringClassCache = nullptr;
const MethodInfo* listStringCtorCache = nullptr;
bool listStringLookupDone = false;

thread_local bool readingMasterList = false;
thread_local std::string keyBuffer;
thread_local std::string subBaseKeyBuffer;
thread_local std::string itemBaseKeyBuffer;
thread_local std::string searchKeyBuffer;

constexpr int kFieldAttributeStatic = 0x0010;

Il2CppClass* GetObjectClass(void* obj) noexcept {
    if (!obj) {
        return nullptr;
    }
    const auto& api = Il2Cpp::GetApi();
    auto* il2Obj = reinterpret_cast<Il2CppObject*>(obj);
    return api.object_get_class ? api.object_get_class(il2Obj) : il2Obj->klass;
}

std::string_view GetClassName(Il2CppClass* klass) noexcept {
    if (!klass) {
        return {};
    }
    const auto& api = Il2Cpp::GetApi();
    const char* name = api.class_get_name ? api.class_get_name(klass) : nullptr;
    return name ? std::string_view(name) : std::string_view{};
}

std::string_view GetClassNamespace(Il2CppClass* klass) noexcept {
    if (!klass) {
        return {};
    }
    const auto& api = Il2Cpp::GetApi();
    const char* ns = api.class_get_namespace ? api.class_get_namespace(klass) : nullptr;
    return ns ? std::string_view(ns) : std::string_view{};
}

bool IsMasterClass(Il2CppClass* klass, std::string_view table) noexcept {
    if (!klass) {
        return false;
    }
    return GetClassNamespace(klass) == "Campus.Common.Proto.Client.Master"
        && (table.empty() || GetClassName(klass) == table);
}

bool IsSegmentClass(Il2CppClass* klass) noexcept {
    if (!klass) {
        return false;
    }
    return GetClassNamespace(klass) == "Campus.Common.Proto.Client.Common"
        && GetClassName(klass) == "ProduceDescriptionSegment";
}

void BuildPropertyName(std::string_view prefix, std::string_view fieldName, std::string& out) {
    out.clear();
    out.reserve(prefix.size() + fieldName.size());
    out.append(prefix);
    if (!fieldName.empty()) {
        out.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(fieldName[0]))));
        out.append(fieldName.substr(1));
    }
}

CachedAccessor ResolveAccessor(Il2CppClass* klass, std::string_view fieldName, AccessorKind kind) {
    if (!klass || fieldName.empty()) {
        return {};
    }

    const AccessorKeyView view{klass, fieldName, kind};
    {
        std::scoped_lock lock(cacheMutex);
        if (const auto it = accessorCache.find(view); it != accessorCache.end()) {
            return it->second;
        }
    }

    const auto& api = Il2Cpp::GetApi();
    CachedAccessor resolved{};

    if (kind == AccessorKind::Getter || kind == AccessorKind::Setter) {
        std::string methodName;
        BuildPropertyName(kind == AccessorKind::Getter ? "get_" : "set_", fieldName, methodName);
        const int argCount = (kind == AccessorKind::Getter) ? 0 : 1;
        const MethodInfo* method = api.class_get_method_from_name
            ? api.class_get_method_from_name(klass, methodName.c_str(), argCount)
            : Il2Cpp::FindMethod(klass, methodName, argCount);
        resolved.method = method;
        if (kind == AccessorKind::Getter && method && api.method_get_return_type && api.class_from_type) {
            const Il2CppType* retType = api.method_get_return_type(method);
            if (retType) {
                Il2CppClass* retClass = api.class_from_type(retType);
                resolved.returnClass = retClass;
                if (retClass && api.class_is_enum) {
                    resolved.isEnumReturn = api.class_is_enum(retClass);
                }
            }
        }
    } else {
        std::string backingName;
        backingName.reserve(fieldName.size() + 1);
        backingName.append(fieldName);
        backingName.push_back('_');
        FieldInfo* field = api.class_get_field_from_name
            ? api.class_get_field_from_name(klass, backingName.c_str())
            : nullptr;
        if (!field && api.class_get_field_from_name) {
            const std::string exactName(fieldName);
            field = api.class_get_field_from_name(klass, exactName.c_str());
        }
        if (field) {
            resolved.field = field;
            resolved.fieldOffset = api.field_get_offset ? api.field_get_offset(field) : 0;
        }
    }

    std::scoped_lock lock(cacheMutex);
    auto [it, inserted] = accessorCache.emplace(
        AccessorKey{klass, std::string(fieldName), kind},
        resolved
    );
    (void)inserted;
    return it->second;
}

ListView ResolveListView(Il2CppClass* listClass) {
    if (!listClass) {
        return {};
    }
    {
        std::scoped_lock lock(cacheMutex);
        if (const auto it = listViewCache.find(listClass); it != listViewCache.end()) {
            return it->second;
        }
    }

    const auto& api = Il2Cpp::GetApi();
    ListView view{};
    auto lookup = [&](const char* name, int args) -> const MethodInfo* {
        if (api.class_get_method_from_name) {
            if (const MethodInfo* m = api.class_get_method_from_name(listClass, name, args)) {
                return m;
            }
        }
        return Il2Cpp::FindMethod(listClass, name, args);
    };
    view.getCount = lookup("get_Count", 0);
    view.getItem = lookup("get_Item", 1);
    view.add = lookup("Add", 1);

    std::scoped_lock lock(cacheMutex);
    auto [it, inserted] = listViewCache.emplace(listClass, view);
    (void)inserted;
    return it->second;
}

bool LookupEnumValueName(Il2CppClass* enumClass, int32_t value, std::string& outName) {
    if (!enumClass) {
        return false;
    }

    {
        std::scoped_lock lock(cacheMutex);
        if (const auto it = enumMapCache.find(enumClass); it != enumMapCache.end()) {
            if (const auto valIt = it->second.find(value); valIt != it->second.end()) {
                outName = valIt->second;
                return true;
            }
            return false;
        }
    }

    const auto& api = Il2Cpp::GetApi();
    if (!api.class_is_enum || !api.class_is_enum(enumClass)
        || !api.class_get_fields || !api.field_get_name || !api.field_static_get_value) {
        return false;
    }

    std::unordered_map<int32_t, std::string> map;
    const std::string_view enumName = GetClassName(enumClass);
    void* iter = nullptr;
    while (FieldInfo* field = api.class_get_fields(enumClass, &iter)) {
        const char* rawName = api.field_get_name(field);
        if (!rawName || std::string_view(rawName) == "value__") {
            continue;
        }
        const bool isStatic = api.field_get_flags
            ? ((api.field_get_flags(field) & kFieldAttributeStatic) != 0)
            : (api.field_get_offset && api.field_get_offset(field) == 0);
        if (!isStatic) {
            continue;
        }
        int32_t enumVal = 0;
        api.field_static_get_value(field, &enumVal);
        std::string fullName;
        fullName.reserve(enumName.size() + 1 + std::strlen(rawName));
        fullName.append(enumName);
        fullName.push_back('_');
        fullName.append(rawName);
        map.emplace(enumVal, std::move(fullName));
    }

    bool found = false;
    {
        std::scoped_lock lock(cacheMutex);
        auto [it, inserted] = enumMapCache.emplace(enumClass, std::move(map));
        (void)inserted;
        if (const auto valIt = it->second.find(value); valIt != it->second.end()) {
            outName = valIt->second;
            found = true;
        }
    }
    return found;
}

std::pair<Il2CppClass*, const MethodInfo*> GetListStringClassAndCtor() {
    {
        std::scoped_lock lock(cacheMutex);
        if (listStringLookupDone) {
            return {listStringClassCache, listStringCtorCache};
        }
    }

    const auto& api = Il2Cpp::GetApi();
    Il2CppClass* listClass = nullptr;
    const MethodInfo* ctor = nullptr;

    // Mirror upstream reflection lookup for System.Collections.Generic.List`1[System.String].
    if (api.class_from_system_type) {
        const MethodInfo* assemblyLoad = Il2Cpp::FindMethod(
            "mscorlib.dll", "System.Reflection", "Assembly", "Load", 1
        );
        const MethodInfo* assemblyGetType = Il2Cpp::FindMethod(
            "mscorlib.dll", "System.Reflection", "Assembly", "GetType", 1
        );
        if (assemblyLoad && Il2Cpp::MethodPointer(assemblyLoad)
            && assemblyGetType && Il2Cpp::MethodPointer(assemblyGetType)) {
            if (Il2CppString* asmName = Il2Cpp::NewStringUtf8("mscorlib")) {
                if (void* reflectionAsm = Il2Cpp::CallStatic<void*>(assemblyLoad, asmName)) {
                    if (Il2CppString* typeName = Il2Cpp::NewStringUtf8("System.Collections.Generic.List`1[System.String]")) {
                        if (void* reflectionType = Il2Cpp::CallInstance<void*>(assemblyGetType, reflectionAsm, typeName)) {
                            listClass = api.class_from_system_type(reinterpret_cast<Il2CppObject*>(reflectionType));
                        }
                    }
                }
            }
        }
    }

    if (listClass) {
        ctor = api.class_get_method_from_name
            ? api.class_get_method_from_name(listClass, ".ctor", 0)
            : Il2Cpp::FindMethod(listClass, ".ctor", 0);
    }

    std::scoped_lock lock(cacheMutex);
    if (!listStringLookupDone) {
        listStringClassCache = listClass;
        listStringCtorCache = ctor;
        listStringLookupDone = true;
    }
    return {listStringClassCache, listStringCtorCache};
}

class FieldController {
public:
    void* self = nullptr;
    Il2CppClass* selfClass = nullptr;

    explicit FieldController(void* instance) noexcept
        : self(instance), selfClass(GetObjectClass(instance)) {}

    [[nodiscard]] bool Valid() const noexcept { return self != nullptr && selfClass != nullptr; }

    template <typename T>
    T ReadField(std::string_view fieldName, bool* present = nullptr) const {
        if (present) {
            *present = false;
        }
        if (!Valid()) {
            return T{};
        }
        const CachedAccessor getter = ResolveAccessor(selfClass, fieldName, AccessorKind::Getter);
        if (getter.method && Il2Cpp::MethodPointer(getter.method)) {
            if (present) {
                *present = true;
            }
            return Il2Cpp::CallInstance<T>(getter.method, self);
        }
        const CachedAccessor field = ResolveAccessor(selfClass, fieldName, AccessorKind::Field);
        if (!field.field) {
            return T{};
        }
        if (present) {
            *present = true;
        }
        T value{};
        std::memcpy(&value, static_cast<const uint8_t*>(self) + field.fieldOffset, sizeof(T));
        return value;
    }

    template <typename T>
    void SetField(std::string_view fieldName, T value) const {
        if (!Valid()) {
            return;
        }
        const CachedAccessor setter = ResolveAccessor(selfClass, fieldName, AccessorKind::Setter);
        if (setter.method && Il2Cpp::MethodPointer(setter.method)) {
            Il2Cpp::CallInstance<void>(setter.method, self, value);
            return;
        }
        const CachedAccessor field = ResolveAccessor(selfClass, fieldName, AccessorKind::Field);
        if (!field.field) {
            return;
        }
        auto* target = reinterpret_cast<void*>(static_cast<uint8_t*>(self) + field.fieldOffset);
        if constexpr (std::is_pointer_v<T>) {
            const auto& api = Il2Cpp::GetApi();
            if (api.gc_wbarrier_set_field) {
                api.gc_wbarrier_set_field(
                    reinterpret_cast<Il2CppObject*>(self),
                    reinterpret_cast<void**>(target),
                    reinterpret_cast<void*>(value)
                );
                return;
            }
        }
        std::memcpy(target, &value, sizeof(T));
    }

    bool ReadStringOrEnumKey(std::string_view fieldName, std::string& out) const {
        out.clear();
        if (!Valid()) {
            return false;
        }
        const CachedAccessor getter = ResolveAccessor(selfClass, fieldName, AccessorKind::Getter);
        if (!getter.method || !Il2Cpp::MethodPointer(getter.method)) {
            Il2CppString* str = ReadField<Il2CppString*>(fieldName);
            if (!str) {
                return false;
            }
            out = Il2Cpp::ManagedStringToUtf8(str);
            return true;
        }
        if (getter.isEnumReturn && getter.returnClass) {
            const int32_t enumValue = Il2Cpp::CallInstance<int32_t>(getter.method, self);
            return LookupEnumValueName(getter.returnClass, enumValue, out);
        }
        Il2CppString* str = Il2Cpp::CallInstance<Il2CppString*>(getter.method, self);
        if (!str) {
            return false;
        }
        out = Il2Cpp::ManagedStringToUtf8(str);
        return true;
    }

    Il2CppString* SetStringField(std::string_view fieldName, std::string_view value) const {
        if (!Valid()) {
            return nullptr;
        }
        Il2CppString* newString = Il2Cpp::NewStringUtf8(value);
        if (!newString) {
            return nullptr;
        }
        SetField(fieldName, newString);
        return newString;
    }

    void SetStringListField(std::string_view fieldName, const std::vector<std::string>& data) const {
        if (!Valid()) {
            return;
        }
        const auto& api = Il2Cpp::GetApi();
        if (!api.object_new) {
            return;
        }

        // Prefer the field's actual runtime collection class (e.g. Google.Protobuf RepeatedField<string>)
        // over List<string> to avoid writing a mismatched managed collection type into protobuf fields.
        Il2CppClass* listClass = nullptr;
        const MethodInfo* ctor = nullptr;
        if (void* existing = ReadField<void*>(fieldName)) {
            Il2CppClass* existingClass = GetObjectClass(existing);
            const MethodInfo* existingCtor = existingClass
                ? (api.class_get_method_from_name
                    ? api.class_get_method_from_name(existingClass, ".ctor", 0)
                    : Il2Cpp::FindMethod(existingClass, ".ctor", 0))
                : nullptr;
            if (existingClass && existingCtor && Il2Cpp::MethodPointer(existingCtor)) {
                listClass = existingClass;
                ctor = existingCtor;
            }
        }

        // Fallback when the field is currently null: allocate System.Collections.Generic.List<string>.
        if (!listClass || !ctor) {
            const auto [fallbackClass, fallbackCtor] = GetListStringClassAndCtor();
            listClass = fallbackClass;
            ctor = fallbackCtor;
        }

        if (!listClass || !ctor || !Il2Cpp::MethodPointer(ctor)) {
            return;
        }

        void* newList = api.object_new(listClass);
        if (!newList) {
            return;
        }
        Il2Cpp::CallInstance<void>(ctor, newList);

        const ListView view = ResolveListView(listClass);
        if (!view.add || !Il2Cpp::MethodPointer(view.add)) {
            return;
        }
        for (const std::string& s : data) {
            if (Il2CppString* item = Il2Cpp::NewStringUtf8(s)) {
                Il2Cpp::CallInstance<void>(view.add, newList, item);
            }
        }
        SetField(fieldName, newList);
    }

    [[nodiscard]] void* ReadObjectField(std::string_view fieldName) const {
        return ReadField<void*>(fieldName);
    }

    [[nodiscard]] void* ReadObjectListField(std::string_view fieldName) const {
        if (!Valid()) {
            return nullptr;
        }
        struct ListReadGuard {
            bool prev;
            ListReadGuard() noexcept : prev(readingMasterList) { readingMasterList = true; }
            ~ListReadGuard() noexcept { readingMasterList = prev; }
        } guard;
        return ReadField<void*>(fieldName);
    }

    [[nodiscard]] FieldController CreateSubFieldController(std::string_view fieldName) const {
        return FieldController(ReadObjectField(fieldName));
    }
};

bool ReadMainKey(
    const FieldController& fc,
    const TableLocalData& localData,
    std::string& baseDataKey,
    bool& complete
) {
    baseDataKey.clear();
    complete = !localData.itemRule.mainPrimaryKey.empty();
    std::string partBuffer;

    for (const std::string& mainPk : localData.itemRule.mainPrimaryKey) {
        const JsonValueType mainPkType = localData.GetMainKeyType(mainPk);
        switch (mainPkType) {
        case JsonValueType::JVT_Int: {
            bool present = false;
            const int32_t readValue = fc.ReadField<int32_t>(mainPk, &present);
            if (!present) {
                complete = false;
            }
            baseDataKey.append(std::to_string(readValue));
            baseDataKey.push_back('|');
            break;
        }
        case JsonValueType::JVT_String: {
            if (!fc.ReadStringOrEnumKey(mainPk, partBuffer)) {
                return false;
            }
            if (partBuffer.empty() || partBuffer.find('|') != std::string::npos) {
                complete = false;
            }
            baseDataKey.append(partBuffer);
            baseDataKey.push_back('|');
            break;
        }
        default:
            complete = false;
            break;
        }
    }
    return true;
}

void LocalizeMasterItemImpl(const FieldController& fc, std::string_view tableName) {
    if (!fc.Valid() || !Config::IsEnabled() || !Config::UseMasterTrans()) {
        return;
    }

    const auto snapshot = State::Master().GetSnapshot();
    if (!snapshot) {
        return;
    }

    const auto it = snapshot->tables.find(tableName);
    if (it == snapshot->tables.end()) {
        return;
    }
    const TableLocalData& localData = it->second;

    bool complete = false;
    if (!ReadMainKey(fc, localData, keyBuffer, complete)) {
        return;
    }
    const bool trackRow = complete
        && GakumasLocal::DescriptionOrigins::Enabled()
        && IsMasterClass(fc.selfClass, tableName);

    // Localize main-level fields.
    for (const std::string& mainLocal : localData.itemRule.mainLocalKey) {
        searchKeyBuffer.assign(keyBuffer);
        searchKeyBuffer.append(mainLocal);
        const JsonValueType localType = localData.GetMainKeyType(mainLocal);
        switch (localType) {
        case JsonValueType::JVT_String: {
            if (const auto transIt = localData.transData.find(searchKeyBuffer);
                transIt != localData.transData.end() && !transIt->second.empty()) {
                (void)fc.SetStringField(mainLocal, transIt->second);
            }
            break;
        }
        case JsonValueType::JVT_ArrayString: {
            if (const auto transIt = localData.transStrListData.find(searchKeyBuffer);
                transIt != localData.transStrListData.end() && !transIt->second.empty()) {
                fc.SetStringListField(mainLocal, transIt->second);
            }
            break;
        }
        default:
            break;
        }
    }

    // Localize nested object and array-of-object fields.
    for (const auto& [subParentKey, subLocalKeys] : localData.itemRule.subLocalKey) {
        subBaseKeyBuffer.assign(keyBuffer);
        subBaseKeyBuffer.append(subParentKey);
        subBaseKeyBuffer.push_back('|');

        const JsonValueType subParentType = localData.GetMainKeyType(subParentKey);
        switch (subParentType) {
        case JsonValueType::JVT_Object: {
            const FieldController subFc = fc.CreateSubFieldController(subParentKey);
            if (!subFc.Valid()) {
                break;
            }
            for (const std::string& subLocalKey : subLocalKeys) {
                searchKeyBuffer.assign(subBaseKeyBuffer);
                searchKeyBuffer.append(subLocalKey);
                const JsonValueType localKeyType = localData.GetSubKeyType(subParentKey, subLocalKey);
                if (localKeyType == JsonValueType::JVT_String) {
                    if (const auto transIt = localData.transData.find(searchKeyBuffer);
                        transIt != localData.transData.end() && !transIt->second.empty()) {
                        (void)subFc.SetStringField(subLocalKey, transIt->second);
                    }
                } else if (localKeyType == JsonValueType::JVT_ArrayString) {
                    if (const auto transIt = localData.transStrListData.find(searchKeyBuffer);
                        transIt != localData.transStrListData.end() && !transIt->second.empty()) {
                        subFc.SetStringListField(subLocalKey, transIt->second);
                    }
                }
            }
            break;
        }
        case JsonValueType::JVT_ArrayObject: {
            void* subArrField = fc.ReadObjectListField(subParentKey);
            if (!subArrField) {
                break;
            }
            Il2CppClass* listClass = GetObjectClass(subArrField);
            const ListView view = ResolveListView(listClass);
            if (!view.getCount || !view.getItem
                || !Il2Cpp::MethodPointer(view.getCount)
                || !Il2Cpp::MethodPointer(view.getItem)) {
                break;
            }
            const int32_t count = Il2Cpp::CallInstance<int32_t>(view.getCount, subArrField);
            if (count <= 0) {
                break;
            }

            std::string owner;
            if (trackRow) {
                owner.reserve(tableName.size() + 1 + keyBuffer.size() + subParentKey.size());
                owner.append(tableName);
                owner.push_back('|');
                owner.append(keyBuffer);
                owner.append(subParentKey);
            }
            const bool track = !owner.empty() && GakumasLocal::DescriptionOrigins::Wants(owner);
            std::vector<void*> objects(track ? static_cast<size_t>(count) : 0, nullptr);
            std::vector<void*> texts(track ? static_cast<size_t>(count) : 0, nullptr);

            for (int32_t idx = 0; idx < count; ++idx) {
                void* currItem = Il2Cpp::CallInstance<void*>(view.getItem, subArrField, idx);
                if (!currItem) {
                    continue;
                }
                const FieldController currFc(currItem);
                if (track && IsSegmentClass(currFc.selfClass)) {
                    objects[static_cast<size_t>(idx)] = currItem;
                }

                itemBaseKeyBuffer.assign(subBaseKeyBuffer);
                itemBaseKeyBuffer.push_back('[');
                itemBaseKeyBuffer.append(std::to_string(idx));
                itemBaseKeyBuffer.append("]|");

                for (const std::string& subLocalKey : subLocalKeys) {
                    searchKeyBuffer.assign(itemBaseKeyBuffer);
                    searchKeyBuffer.append(subLocalKey);
                    const JsonValueType localKeyType = localData.GetSubKeyType(subParentKey, subLocalKey);
                    if (localKeyType == JsonValueType::JVT_String) {
                        if (const auto transIt = localData.transData.find(searchKeyBuffer);
                            transIt != localData.transData.end() && !transIt->second.empty()) {
                            Il2CppString* written = currFc.SetStringField(subLocalKey, transIt->second);
                            if (track && objects[static_cast<size_t>(idx)] && subLocalKey == "text"
                                && written && currFc.ReadField<void*>("text") == written) {
                                texts[static_cast<size_t>(idx)] = written;
                            }
                        }
                    } else if (localKeyType == JsonValueType::JVT_ArrayString) {
                        if (const auto transIt = localData.transStrListData.find(searchKeyBuffer);
                            transIt != localData.transStrListData.end() && !transIt->second.empty()) {
                            currFc.SetStringListField(subLocalKey, transIt->second);
                        }
                    }
                }
            }
            if (track) {
                GakumasLocal::DescriptionOrigins::Register(owner, objects, texts);
            }
            break;
        }
        default:
            break;
        }
    }
}

void MessageExtensions_MergeFrom_Hook(
    void* message,
    ReadOnlySpanByte span,
    bool discardUnknownFields,
    void* registry,
    const MethodInfo* method
) {
    if (!mergeFromOrig) {
        return;
    }
    mergeFromOrig(message, span, discardUnknownFields, registry, method);
    if (!message || !Config::IsEnabled() || !Config::UseMasterTrans()) {
        return;
    }
    try {
        Il2CppClass* klass = GetObjectClass(message);
        const std::string_view name = GetClassName(klass);
        if (!name.empty()) {
            LocalizeMasterItemImpl(FieldController(message), name);
        }
    } catch (...) {
    }
}

} // namespace

void LocalizeMasterItem(void* item, std::string_view tableName) {
    if (!item || tableName.empty()) {
        return;
    }
    try {
        LocalizeMasterItemImpl(FieldController(item), tableName);
    } catch (...) {
    }
}

void RegisterDescriptionList(
    void* item,
    std::string_view table,
    std::string_view field,
    void* list
) noexcept {
    if (!item || !list || field.empty() || readingMasterList
        || !GakumasLocal::DescriptionOrigins::Enabled()
        || !Config::IsEnabled() || !Config::UseMasterTrans()) {
        return;
    }
    try {
        Il2CppClass* klass = GetObjectClass(item);
        if (!IsMasterClass(klass, table)) {
            return;
        }
        const auto snapshot = State::Master().GetSnapshot();
        if (!snapshot) {
            return;
        }
        const std::string_view className = GetClassName(klass);
        const auto it = snapshot->tables.find(className);
        if (it == snapshot->tables.end()
            || it->second.GetMainKeyType(field) != JsonValueType::JVT_ArrayObject) {
            return;
        }

        const FieldController fc(item);
        std::string baseDataKey;
        bool complete = false;
        if (!ReadMainKey(fc, it->second, baseDataKey, complete) || !complete) {
            return;
        }
        std::string owner;
        owner.reserve(it->first.size() + 1 + baseDataKey.size() + field.size());
        owner.append(it->first);
        owner.push_back('|');
        owner.append(baseDataKey);
        owner.append(field);
        if (!GakumasLocal::DescriptionOrigins::Wants(owner)) {
            return;
        }

        Il2CppClass* listClass = GetObjectClass(list);
        const ListView view = ResolveListView(listClass);
        if (!view.getCount || !view.getItem
            || !Il2Cpp::MethodPointer(view.getCount)
            || !Il2Cpp::MethodPointer(view.getItem)) {
            return;
        }
        const int32_t count = Il2Cpp::CallInstance<int32_t>(view.getCount, list);
        if (count <= 0) {
            return;
        }
        std::vector<void*> objects(static_cast<size_t>(count), nullptr);
        for (int32_t i = 0; i < count; ++i) {
            void* segment = Il2Cpp::CallInstance<void*>(view.getItem, list, i);
            if (segment && IsSegmentClass(GetObjectClass(segment))) {
                objects[static_cast<size_t>(i)] = segment;
            }
        }
        GakumasLocal::DescriptionOrigins::Register(owner, objects);
    } catch (...) {
    }
}

int InstallHooks() {
    Reset();
    int installed = 0;

    // LOCAL PATCH: Match ReadOnlySpan<byte> uniquely across ReadOnlySpan<System.Byte>
    // and ReadOnlySpan`1<System.Byte> formatting without colliding with byte[]/Stream/etc.
    static constexpr const char* kMergeFromArgs[] = {
        "Google.Protobuf.IMessage",
        "*ReadOnlySpan*",
        "System.Boolean",
        "Google.Protobuf.ExtensionRegistry",
    };
    const HookBridge::MethodHookSpec spec{
        "Google.Protobuf.MessageExtensions.MergeFrom",
        "Google.Protobuf.dll",
        "Google.Protobuf",
        "MessageExtensions",
        "MergeFrom",
        4,
        kMergeFromArgs,
        reinterpret_cast<void*>(&MessageExtensions_MergeFrom_Hook),
        reinterpret_cast<void**>(&mergeFromOrig),
    };
    if (HookBridge::RegisterMethodHook(spec) == GKM_PLUGIN_OK) {
        ++installed;
    }
    return installed;
}

void Reset() noexcept {
    mergeFromOrig = nullptr;
    readingMasterList = false;
    std::scoped_lock lock(cacheMutex);
    accessorCache.clear();
    listViewCache.clear();
    enumMapCache.clear();
    listStringClassCache = nullptr;
    listStringCtorCache = nullptr;
    listStringLookupDone = false;
}

} // namespace GkmLocalization::MirrorHooks::Master
