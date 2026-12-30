/**
 * @file fake_il2cpp_runtime.cpp
 * @brief In-memory Fake-IL2CPP runtime implementation, FakeHost, and RAII test fixture.
 *
 * Key Mechanisms:
 * - Pointer Stability: Stores assemblies, images, classes, fields, methods, and types in
 *   unique_ptr vectors so pointers returned to plugin code never invalidate on later additions.
 * - Re-Entrancy Safety: Snapshots InvokeHandler, class_for_each lists, and confirm callbacks
 *   under mutex locks and releases locks before invoking user code.
 * - Complete Export Coverage: Populates all 68 function pointers of GkmLocalization::Il2Cpp::Il2CppApi.
 */

#include "fake_il2cpp_runtime.hpp"

#include "shell/host/config.hpp"
#include "shell/host/hook_bridge.hpp"
#include "shell/host/runtime.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

namespace GkmLocalization::Il2Cpp {

struct Il2CppDomain {
    int token = 1;
};

struct Il2CppAssembly {
    const Il2CppImage* image = nullptr;
    std::string name;
};

struct Il2CppImage {
    std::string name;
    const Il2CppAssembly* assembly = nullptr;
    std::vector<Il2CppClass*> classes;
};

struct Il2CppType {
    std::string name;
    Il2CppClass* klass = nullptr;
};

struct FieldInfo {
    std::string name;
    const Il2CppType* type = nullptr;
    Il2CppClass* parent = nullptr;
    int flags = 0;
    size_t offset = 0;
    size_t size = sizeof(void*);
    bool isStatic = false;
    std::vector<uint8_t> staticStorage;
};

struct Il2CppThread {
    DWORD threadId = 0;
};

struct MethodRecord {
    MethodInfo info{};
    std::string nameStorage;
    const Il2CppType* returnType = nullptr;
    std::vector<const Il2CppType*> paramTypes;
    std::vector<std::string> paramNames;
    uint32_t flags = 0;
    uint32_t iflags = 0;
    bool isStatic = false;
    bool isGeneric = false;
    FakeIl2Cpp::InvokeHandler invokeHandler;
};

struct Il2CppClass {
    const Il2CppImage* image = nullptr;
    std::string namespaze;
    std::string name;
    std::string fullName;
    Il2CppClass* parent = nullptr;
    const Il2CppType* selfType = nullptr;
    Il2CppObject* systemTypeObject = nullptr;
    bool isValueType = false;
    bool isEnum = false;
    bool isArray = false;
    Il2CppClass* elementClass = nullptr;
    uint32_t arrayRank = 0;
    int32_t valueSize = 0;
    uint32_t alignment = 8;
    int32_t elementSize = 0;
    size_t instanceSize = sizeof(Il2CppObject);
    std::vector<Il2CppClass*> nestedTypes;
    std::vector<Il2CppClass*> interfaces;
    std::vector<std::unique_ptr<FieldInfo>> fields;
    std::vector<std::unique_ptr<MethodRecord>> methods;
    std::unordered_map<const MethodInfo*, MethodRecord*> methodLookup;
    FakeIl2Cpp::ClassInitHandler initHandler;
    uint32_t initCount = 0;
};

} // namespace GkmLocalization::Il2Cpp

namespace GkmLocalization::FakeIl2Cpp {
namespace {

using namespace GkmLocalization::Il2Cpp;

struct FreeDeleter {
    void operator()(void* ptr) const noexcept {
        std::free(ptr);
    }
};

using HeapBlock = std::unique_ptr<void, FreeDeleter>;

struct HandleEntry {
    Il2CppObject* target = nullptr;
    bool isWeak = false;
    bool pinned = false;
    bool trackResurrection = false;
};

std::string ToLowerAscii(std::string_view input) {
    std::string out(input);
    for (char& ch : out) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
    }
    return out;
}

std::string StripDllExtLower(std::string_view input) {
    std::string lower = ToLowerAscii(input);
    if (lower.size() > 4 && lower.ends_with(".dll")) {
        lower.resize(lower.size() - 4);
    }
    return lower;
}

std::wstring Utf8ToWideLocal(std::string_view utf8) {
    if (utf8.empty()) {
        return {};
    }
    const int needed = MultiByteToWideChar(
        CP_UTF8,
        0,
        utf8.data(),
        static_cast<int>(utf8.size()),
        nullptr,
        0
    );
    if (needed <= 0) {
        return {};
    }
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(
        CP_UTF8,
        0,
        utf8.data(),
        static_cast<int>(utf8.size()),
        out.data(),
        needed
    );
    return out;
}

std::string WideToUtf8Local(std::u16string_view utf16) {
    if (utf16.empty()) {
        return {};
    }
    static_assert(sizeof(char16_t) == sizeof(wchar_t));
    const auto* src = reinterpret_cast<const wchar_t*>(utf16.data());
    const int needed = WideCharToMultiByte(
        CP_UTF8,
        0,
        src,
        static_cast<int>(utf16.size()),
        nullptr,
        0,
        nullptr,
        nullptr
    );
    if (needed <= 0) {
        return {};
    }
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(
        CP_UTF8,
        0,
        src,
        static_cast<int>(utf16.size()),
        out.data(),
        needed,
        nullptr,
        nullptr
    );
    return out;
}

std::string MakeFullName(std::string_view ns, std::string_view name) {
    if (ns.empty()) {
        return std::string(name);
    }
    std::string full;
    full.reserve(ns.size() + 1 + name.size());
    full.append(ns);
    full.push_back('.');
    full.append(name);
    return full;
}

size_t AlignUp(size_t value, size_t alignment) noexcept {
    if (alignment <= 1) {
        return value;
    }
    const size_t mask = alignment - 1;
    return (value + mask) & ~mask;
}

size_t DeduceTypeSize(std::string_view typeName) noexcept {
    if (typeName == "System.Boolean" || typeName == "System.Byte" || typeName == "System.SByte"
        || typeName == "bool" || typeName == "byte" || typeName == "sbyte") {
        return 1;
    }
    if (typeName == "System.Char" || typeName == "System.Int16" || typeName == "System.UInt16"
        || typeName == "char" || typeName == "short" || typeName == "ushort") {
        return 2;
    }
    if (typeName == "System.Int32" || typeName == "System.UInt32" || typeName == "System.Single"
        || typeName == "int" || typeName == "uint" || typeName == "float") {
        return 4;
    }
    if (typeName == "System.Int64" || typeName == "System.UInt64" || typeName == "System.Double"
        || typeName == "long" || typeName == "ulong" || typeName == "double"
        || typeName == "UnityEngine.Vector2") {
        return 8;
    }
    if (typeName == "UnityEngine.Vector3") {
        return 12;
    }
    if (typeName == "UnityEngine.Vector4" || typeName == "UnityEngine.Color" || typeName == "UnityEngine.Rect") {
        return 16;
    }
    return sizeof(void*);
}

std::string MakeArraySuffix(uint32_t rank) {
    if (rank <= 1) {
        return "[]";
    }
    std::string suffix = "[";
    suffix.append(static_cast<size_t>(rank - 1), ',');
    suffix.push_back(']');
    return suffix;
}

std::atomic<FakeRuntime::Impl*> activeRuntimeImpl{nullptr};
std::atomic<uint64_t> fixtureCounter{1};

} // namespace

struct FakeRuntime::Impl {
    mutable std::mutex mutex;
    Il2CppDomain domain{};
    Il2CppApi apiTable{};

    std::vector<std::unique_ptr<Il2CppAssembly>> assemblies;
    std::vector<const Il2CppAssembly*> assemblyPtrs;
    std::vector<std::unique_ptr<Il2CppImage>> images;
    std::unordered_map<std::string, Il2CppImage*> imageByKey;

    std::vector<std::unique_ptr<Il2CppClass>> classes;
    std::vector<std::unique_ptr<Il2CppType>> types;
    std::unordered_map<std::string, Il2CppType*> typeByName;
    std::unordered_map<const MethodInfo*, MethodRecord*> globalMethodMap;
    std::unordered_map<std::string, Il2CppMethodPointer> icalls;
    std::unordered_map<std::string, Il2CppClass*> arrayClassCache;
    std::vector<std::unique_ptr<Il2CppThread>> threads;

    std::vector<HeapBlock> heapBlocks;
    std::unordered_map<Il2CppObject*, bool> nativeAlive;

    std::unordered_map<Il2CppGcHandle, HandleEntry> gcHandles;
    Il2CppGcHandle nextHandle = 0x1001;
    size_t freedHandles = 0;
    size_t writeBarriers = 0;

    std::atomic<size_t> typeNameAllocs{0};
    std::atomic<size_t> freeCalls{0};
    std::unordered_set<void*> allocatedTypeNames;

    // Core mscorlib classes
    Il2CppClass* objectClass = nullptr;
    Il2CppClass* valueTypeClass = nullptr;
    Il2CppClass* enumClass = nullptr;
    Il2CppClass* stringClass = nullptr;
    Il2CppClass* arrayClass = nullptr;
    Il2CppClass* typeClass = nullptr;
    Il2CppClass* booleanClass = nullptr;
    Il2CppClass* int32Class = nullptr;
    Il2CppClass* singleClass = nullptr;

    Impl() {
        InitApiTable();
        InitCoreClasses();
    }

    static Impl* Active() noexcept {
        return activeRuntimeImpl.load(std::memory_order_acquire);
    }

    Il2CppImage* EnsureImageLocked(std::string_view assemblyName) {
        const std::string key = StripDllExtLower(assemblyName);
        if (const auto it = imageByKey.find(key); it != imageByKey.end()) {
            return it->second;
        }
        auto asmObj = std::make_unique<Il2CppAssembly>();
        auto imgObj = std::make_unique<Il2CppImage>();
        imgObj->name = std::string(assemblyName);
        imgObj->assembly = asmObj.get();
        asmObj->name = std::string(assemblyName);
        asmObj->image = imgObj.get();

        Il2CppImage* rawImg = imgObj.get();
        assemblyPtrs.push_back(asmObj.get());
        assemblies.push_back(std::move(asmObj));
        images.push_back(std::move(imgObj));
        imageByKey.emplace(key, rawImg);
        return rawImg;
    }

    Il2CppType* EnsureTypeLocked(std::string_view typeName, Il2CppClass* klass) {
        const std::string key(typeName);
        if (const auto it = typeByName.find(key); it != typeByName.end()) {
            if (klass && !it->second->klass) {
                it->second->klass = klass;
            }
            return it->second;
        }
        auto typeObj = std::make_unique<Il2CppType>();
        typeObj->name = key;
        typeObj->klass = klass;
        Il2CppType* rawType = typeObj.get();
        types.push_back(std::move(typeObj));
        typeByName.emplace(key, rawType);
        return rawType;
    }

    Il2CppClass* FindClassLocked(
        const Il2CppImage* image,
        std::string_view ns,
        std::string_view name
    ) const {
        if (!image) {
            return nullptr;
        }
        for (Il2CppClass* klass : image->classes) {
            if (klass->namespaze == ns && klass->name == name) {
                return klass;
            }
        }
        return nullptr;
    }

    Il2CppClass* EnsureClassLocked(
        std::string_view assemblyName,
        std::string_view ns,
        std::string_view name,
        Il2CppClass* parent
    ) {
        Il2CppImage* image = EnsureImageLocked(assemblyName);
        if (Il2CppClass* existing = FindClassLocked(image, ns, name)) {
            if (parent && !existing->parent) {
                existing->parent = parent;
            }
            return existing;
        }
        auto klass = std::make_unique<Il2CppClass>();
        klass->image = image;
        klass->namespaze = std::string(ns);
        klass->name = std::string(name);
        klass->fullName = MakeFullName(ns, name);
        klass->parent = parent ? parent : objectClass;
        klass->instanceSize = sizeof(Il2CppObject);

        Il2CppClass* raw = klass.get();
        raw->selfType = EnsureTypeLocked(raw->fullName, raw);
        image->classes.push_back(raw);
        classes.push_back(std::move(klass));
        return raw;
    }

    void InitCoreClasses() {
        std::scoped_lock lock(mutex);
        EnsureImageLocked("mscorlib.dll");
        objectClass = EnsureClassLocked("mscorlib.dll", "System", "Object", nullptr);
        objectClass->parent = nullptr;

        valueTypeClass = EnsureClassLocked("mscorlib.dll", "System", "ValueType", objectClass);
        valueTypeClass->isValueType = true;

        enumClass = EnsureClassLocked("mscorlib.dll", "System", "Enum", valueTypeClass);
        enumClass->isValueType = true;
        enumClass->isEnum = true;

        stringClass = EnsureClassLocked("mscorlib.dll", "System", "String", objectClass);
        arrayClass = EnsureClassLocked("mscorlib.dll", "System", "Array", objectClass);
        typeClass = EnsureClassLocked("mscorlib.dll", "System", "Type", objectClass);

        auto initPrim = [this](const char* name, int32_t size, uint32_t align) {
            Il2CppClass* klass = EnsureClassLocked("mscorlib.dll", "System", name, valueTypeClass);
            klass->isValueType = true;
            klass->valueSize = size;
            klass->alignment = align;
            klass->elementSize = size;
            klass->instanceSize = sizeof(Il2CppObject) + static_cast<size_t>(size);
            return klass;
        };

        booleanClass = initPrim("Boolean", 1, 1);
        initPrim("Byte", 1, 1);
        initPrim("SByte", 1, 1);
        initPrim("Char", 2, 2);
        initPrim("Int16", 2, 2);
        initPrim("UInt16", 2, 2);
        int32Class = initPrim("Int32", 4, 4);
        initPrim("UInt32", 4, 4);
        singleClass = initPrim("Single", 4, 4);
        initPrim("Int64", 8, 8);
        initPrim("UInt64", 8, 8);
        initPrim("Double", 8, 8);
        initPrim("IntPtr", static_cast<int32_t>(sizeof(void*)), static_cast<uint32_t>(sizeof(void*)));
    }

    size_t EffectiveInstanceSizeLocked(const Il2CppClass* klass) const noexcept {
        size_t maxSize = sizeof(Il2CppObject);
        for (const Il2CppClass* cur = klass; cur != nullptr; cur = cur->parent) {
            if (cur->instanceSize > maxSize) {
                maxSize = cur->instanceSize;
            }
        }
        return AlignUp(maxSize, 8);
    }

    int32_t EffectiveElementSizeLocked(const Il2CppClass* klass) const noexcept {
        if (!klass) {
            return static_cast<int32_t>(sizeof(void*));
        }
        if (klass->elementSize > 0) {
            return klass->elementSize;
        }
        if (klass->isValueType && klass->valueSize > 0) {
            return klass->valueSize;
        }
        return static_cast<int32_t>(sizeof(void*));
    }

    size_t DeduceFieldSizeLocked(std::string_view typeName) const noexcept {
        const std::string key(typeName);
        if (const auto it = typeByName.find(key); it != typeByName.end() && it->second->klass) {
            const Il2CppClass* k = it->second->klass;
            if (k->isValueType && k->valueSize > 0) {
                return static_cast<size_t>(k->valueSize);
            }
        }
        return DeduceTypeSize(typeName);
    }

    Il2CppObject* AllocateRawLocked(size_t byteCount, Il2CppClass* klass) {
        const size_t allocSize = std::max(byteCount, sizeof(Il2CppObject));
        void* raw = std::calloc(1, allocSize);
        if (!raw) {
            return nullptr;
        }
        auto* obj = static_cast<Il2CppObject*>(raw);
        obj->klass = klass;
        obj->monitor = nullptr;
        heapBlocks.emplace_back(raw);
        nativeAlive.emplace(obj, true);
        return obj;
    }

    Il2CppString* AllocateStringUtf16Locked(const Il2CppChar* chars, int32_t len) {
        const int32_t safeLen = len > 0 ? len : 0;
        const size_t bytes = sizeof(Il2CppString) + static_cast<size_t>(safeLen) * sizeof(Il2CppChar);
        void* raw = std::calloc(1, bytes);
        if (!raw) {
            return nullptr;
        }
        auto* str = static_cast<Il2CppString*>(raw);
        str->object.klass = stringClass;
        str->object.monitor = nullptr;
        str->length = safeLen;
        if (safeLen > 0 && chars) {
            std::memcpy(str->chars, chars, static_cast<size_t>(safeLen) * sizeof(Il2CppChar));
        }
        str->chars[safeLen] = u'\0';
        heapBlocks.emplace_back(raw);
        return str;
    }

    Il2CppClass* GetOrCreateArrayClassLocked(Il2CppClass* elementClass, uint32_t rank) {
        if (!elementClass) {
            return arrayClass;
        }
        const uint32_t safeRank = rank == 0 ? 1u : rank;
        const std::string suffix = MakeArraySuffix(safeRank);
        const std::string key = elementClass->fullName + suffix;
        if (const auto it = arrayClassCache.find(key); it != arrayClassCache.end()) {
            return it->second;
        }
        Il2CppImage* image = const_cast<Il2CppImage*>(elementClass->image);
        auto arrKlass = std::make_unique<Il2CppClass>();
        arrKlass->image = image;
        arrKlass->namespaze = elementClass->namespaze;
        arrKlass->name = elementClass->name + suffix;
        arrKlass->fullName = key;
        arrKlass->parent = arrayClass;
        arrKlass->isArray = true;
        arrKlass->elementClass = elementClass;
        arrKlass->arrayRank = safeRank;
        arrKlass->elementSize = EffectiveElementSizeLocked(elementClass);
        arrKlass->instanceSize = offsetof(Il2CppArray, vector);

        Il2CppClass* raw = arrKlass.get();
        raw->selfType = EnsureTypeLocked(raw->fullName, raw);
        if (image) {
            image->classes.push_back(raw);
        }
        arrayClassCache.emplace(key, raw);
        classes.push_back(std::move(arrKlass));
        return raw;
    }

    FieldInfo* FindFieldLocked(Il2CppClass* klass, std::string_view name) const {
        for (Il2CppClass* cur = klass; cur != nullptr; cur = cur->parent) {
            for (const auto& field : cur->fields) {
                if (field->name == name) {
                    return field.get();
                }
            }
        }
        return nullptr;
    }

    bool IsAssignableLocked(Il2CppClass* target, Il2CppClass* source) const {
        if (!target || !source) {
            return false;
        }
        if (target == source || target == objectClass) {
            return true;
        }
        std::vector<const Il2CppClass*> stack{source};
        std::unordered_set<const Il2CppClass*> visited;
        while (!stack.empty()) {
            const Il2CppClass* cur = stack.back();
            stack.pop_back();
            if (!cur || !visited.insert(cur).second) {
                continue;
            }
            if (cur == target) {
                return true;
            }
            if (cur->parent) {
                stack.push_back(cur->parent);
            }
            for (const Il2CppClass* iface : cur->interfaces) {
                if (iface) {
                    stack.push_back(iface);
                }
            }
        }
        return false;
    }

    MethodRecord* FindMethodRecordLocked(const MethodInfo* method) const {
        if (!method) {
            return nullptr;
        }
        const auto it = globalMethodMap.find(method);
        return it != globalMethodMap.end() ? it->second : nullptr;
    }

    Il2CppObject* GetOrCreateSystemTypeLocked(Il2CppClass* klass) {
        if (!klass) {
            return nullptr;
        }
        if (klass->systemTypeObject) {
            return klass->systemTypeObject;
        }
        Il2CppObject* typeObj = AllocateRawLocked(sizeof(Il2CppObject) + sizeof(void*), typeClass);
        auto* payload = reinterpret_cast<uint8_t*>(typeObj) + sizeof(Il2CppObject);
        std::memcpy(payload, &klass, sizeof(klass));
        klass->systemTypeObject = typeObj;
        return typeObj;
    }

    void SyncCachedPtrLocked(Il2CppObject* obj, bool alive) {
        if (!obj || !obj->klass) {
            return;
        }
        FieldInfo* cachedPtrField = FindFieldLocked(obj->klass, "m_CachedPtr");
        if (!cachedPtrField || cachedPtrField->isStatic || cachedPtrField->size != sizeof(void*)) {
            return;
        }
        const uintptr_t ptrVal = alive ? static_cast<uintptr_t>(0x12345678u) : 0u;
        std::memcpy(reinterpret_cast<uint8_t*>(obj) + cachedPtrField->offset, &ptrVal, sizeof(ptrVal));
    }

    // ---- Static C API Trampolines ----
    static Il2CppDomain* ApiDomainGet() {
        Impl* self = Active();
        return self ? &self->domain : nullptr;
    }

    static const Il2CppAssembly** ApiDomainGetAssemblies(const Il2CppDomain*, size_t* size) {
        Impl* self = Active();
        if (!self) {
            if (size) {
                *size = 0;
            }
            return nullptr;
        }
        std::scoped_lock lock(self->mutex);
        if (size) {
            *size = self->assemblyPtrs.size();
        }
        return self->assemblyPtrs.empty() ? nullptr : self->assemblyPtrs.data();
    }

    static const Il2CppAssembly* ApiDomainAssemblyOpen(Il2CppDomain*, const char* name) {
        Impl* self = Active();
        if (!self || !name) {
            return nullptr;
        }
        std::scoped_lock lock(self->mutex);
        const std::string key = StripDllExtLower(name);
        const auto it = self->imageByKey.find(key);
        return (it != self->imageByKey.end()) ? it->second->assembly : nullptr;
    }

    static const Il2CppImage* ApiAssemblyGetImage(const Il2CppAssembly* assembly) {
        return assembly ? assembly->image : nullptr;
    }

    static const char* ApiImageGetName(const Il2CppImage* image) {
        return image ? image->name.c_str() : nullptr;
    }

    static size_t ApiImageGetClassCount(const Il2CppImage* image) {
        Impl* self = Active();
        if (!self || !image) {
            return 0;
        }
        std::scoped_lock lock(self->mutex);
        return image->classes.size();
    }

    static const Il2CppClass* ApiImageGetClass(const Il2CppImage* image, size_t index) {
        Impl* self = Active();
        if (!self || !image) {
            return nullptr;
        }
        std::scoped_lock lock(self->mutex);
        return index < image->classes.size() ? image->classes[index] : nullptr;
    }

    static Il2CppClass* ApiClassFromName(const Il2CppImage* image, const char* ns, const char* name) {
        Impl* self = Active();
        if (!self || !image || !name) {
            return nullptr;
        }
        std::scoped_lock lock(self->mutex);
        return self->FindClassLocked(image, ns ? ns : "", name);
    }

    static Il2CppClass* ApiClassFromType(const Il2CppType* type) {
        return type ? type->klass : nullptr;
    }

    static Il2CppClass* ApiClassFromSystemType(Il2CppObject* typeObj) {
        if (!typeObj) {
            return nullptr;
        }
        Impl* self = Active();
        if (!self) {
            return nullptr;
        }
        Il2CppClass* klass = nullptr;
        const auto* payload = reinterpret_cast<const uint8_t*>(typeObj) + sizeof(Il2CppObject);
        std::memcpy(&klass, payload, sizeof(klass));
        return klass;
    }

    static const Il2CppImage* ApiClassGetImage(Il2CppClass* klass) {
        return klass ? klass->image : nullptr;
    }

    static const char* ApiClassGetName(Il2CppClass* klass) {
        return klass ? klass->name.c_str() : nullptr;
    }

    static const char* ApiClassGetNamespace(Il2CppClass* klass) {
        return klass ? klass->namespaze.c_str() : nullptr;
    }

    static Il2CppClass* ApiClassGetParent(Il2CppClass* klass) {
        return klass ? klass->parent : nullptr;
    }

    static Il2CppClass* ApiClassGetNestedTypes(Il2CppClass* klass, void** iter) {
        Impl* self = Active();
        if (!self || !klass || !iter) {
            return nullptr;
        }
        std::scoped_lock lock(self->mutex);
        const size_t idx = *iter ? reinterpret_cast<size_t>(*iter) : 0;
        if (idx >= klass->nestedTypes.size()) {
            return nullptr;
        }
        *iter = reinterpret_cast<void*>(idx + 1);
        return klass->nestedTypes[idx];
    }

    static Il2CppClass* ApiClassGetInterfaces(Il2CppClass* klass, void** iter) {
        Impl* self = Active();
        if (!self || !klass || !iter) {
            return nullptr;
        }
        std::scoped_lock lock(self->mutex);
        const size_t idx = *iter ? reinterpret_cast<size_t>(*iter) : 0;
        if (idx >= klass->interfaces.size()) {
            return nullptr;
        }
        *iter = reinterpret_cast<void*>(idx + 1);
        return klass->interfaces[idx];
    }

    static bool ApiClassIsValueType(const Il2CppClass* klass) {
        return klass && klass->isValueType;
    }

    static bool ApiClassIsEnum(const Il2CppClass* klass) {
        return klass && klass->isEnum;
    }

    static bool ApiClassIsAssignableFrom(Il2CppClass* klass, Il2CppClass* oklass) {
        Impl* self = Active();
        if (!self) {
            return false;
        }
        std::scoped_lock lock(self->mutex);
        return self->IsAssignableLocked(klass, oklass);
    }

    static int32_t ApiClassValueSize(Il2CppClass* klass, uint32_t* align) {
        if (!klass) {
            if (align) {
                *align = 0;
            }
            return 0;
        }
        if (align) {
            *align = klass->alignment;
        }
        return klass->valueSize;
    }

    static void ApiClassForEach(void (*klassReportFunc)(Il2CppClass*, void*), void* userData) {
        Impl* self = Active();
        if (!self || !klassReportFunc) {
            return;
        }
        std::vector<Il2CppClass*> snapshot;
        {
            std::scoped_lock lock(self->mutex);
            snapshot.reserve(self->classes.size());
            for (const auto& entry : self->classes) {
                snapshot.push_back(entry.get());
            }
        }
        for (Il2CppClass* klass : snapshot) {
            klassReportFunc(klass, userData);
        }
    }

    static const Il2CppType* ApiClassGetType(Il2CppClass* klass) {
        return klass ? klass->selfType : nullptr;
    }

    static const MethodInfo* ApiClassGetMethods(Il2CppClass* klass, void** iter) {
        Impl* self = Active();
        if (!self || !klass || !iter) {
            return nullptr;
        }
        std::scoped_lock lock(self->mutex);
        const size_t idx = *iter ? reinterpret_cast<size_t>(*iter) : 0;
        if (idx >= klass->methods.size()) {
            return nullptr;
        }
        *iter = reinterpret_cast<void*>(idx + 1);
        return &klass->methods[idx]->info;
    }

    static const MethodInfo* ApiClassGetMethodFromName(Il2CppClass* klass, const char* name, int argsCount) {
        Impl* self = Active();
        if (!self || !klass || !name) {
            return nullptr;
        }
        std::scoped_lock lock(self->mutex);
        for (const auto& rec : klass->methods) {
            if (rec->nameStorage == name
                && (argsCount < 0 || static_cast<int>(rec->paramTypes.size()) == argsCount)) {
                return &rec->info;
            }
        }
        return nullptr;
    }

    static FieldInfo* ApiClassGetFields(Il2CppClass* klass, void** iter) {
        Impl* self = Active();
        if (!self || !klass || !iter) {
            return nullptr;
        }
        std::scoped_lock lock(self->mutex);
        const size_t idx = *iter ? reinterpret_cast<size_t>(*iter) : 0;
        if (idx >= klass->fields.size()) {
            return nullptr;
        }
        *iter = reinterpret_cast<void*>(idx + 1);
        return klass->fields[idx].get();
    }

    static FieldInfo* ApiClassGetFieldFromName(Il2CppClass* klass, const char* name) {
        Impl* self = Active();
        if (!self || !klass || !name) {
            return nullptr;
        }
        std::scoped_lock lock(self->mutex);
        return self->FindFieldLocked(klass, name);
    }

    static const char* ApiFieldGetName(FieldInfo* field) {
        return field ? field->name.c_str() : nullptr;
    }

    static const Il2CppType* ApiFieldGetType(FieldInfo* field) {
        return field ? field->type : nullptr;
    }

    static int ApiFieldGetFlags(FieldInfo* field) {
        return field ? field->flags : 0;
    }

    static size_t ApiFieldGetOffset(FieldInfo* field) {
        return field ? field->offset : 0;
    }

    static void ApiFieldGetValue(Il2CppObject* obj, FieldInfo* field, void* value) {
        Impl* self = Active();
        if (!self || !field || !value) {
            return;
        }
        std::scoped_lock lock(self->mutex);
        if (field->isStatic) {
            if (!field->staticStorage.empty()) {
                std::memcpy(value, field->staticStorage.data(), field->size);
            }
            return;
        }
        if (!obj) {
            return;
        }
        std::memcpy(value, reinterpret_cast<const uint8_t*>(obj) + field->offset, field->size);
    }

    static void ApiFieldStaticGetValue(FieldInfo* field, void* value) {
        Impl* self = Active();
        if (!self || !field || !value) {
            return;
        }
        std::scoped_lock lock(self->mutex);
        if (field->isStatic && !field->staticStorage.empty()) {
            std::memcpy(value, field->staticStorage.data(), field->size);
        }
    }

    static void ApiFieldSetValue(Il2CppObject* obj, FieldInfo* field, void* value) {
        Impl* self = Active();
        if (!self || !field || !value) {
            return;
        }
        std::scoped_lock lock(self->mutex);
        if (field->isStatic) {
            if (!field->staticStorage.empty()) {
                std::memcpy(field->staticStorage.data(), value, field->size);
            }
            return;
        }
        if (!obj) {
            return;
        }
        std::memcpy(reinterpret_cast<uint8_t*>(obj) + field->offset, value, field->size);
    }

    static void ApiFieldStaticSetValue(FieldInfo* field, void* value) {
        Impl* self = Active();
        if (!self || !field || !value) {
            return;
        }
        std::scoped_lock lock(self->mutex);
        if (field->isStatic && !field->staticStorage.empty()) {
            std::memcpy(field->staticStorage.data(), value, field->size);
        }
    }

    static const char* ApiMethodGetName(const MethodInfo* method) {
        return method ? method->name : nullptr;
    }

    static Il2CppClass* ApiMethodGetClass(const MethodInfo* method) {
        return method ? method->klass : nullptr;
    }

    static uint32_t ApiMethodGetParamCount(const MethodInfo* method) {
        Impl* self = Active();
        if (!self || !method) {
            return 0;
        }
        std::scoped_lock lock(self->mutex);
        const MethodRecord* rec = self->FindMethodRecordLocked(method);
        return rec ? static_cast<uint32_t>(rec->paramTypes.size()) : 0u;
    }

    static const Il2CppType* ApiMethodGetParam(const MethodInfo* method, uint32_t index) {
        Impl* self = Active();
        if (!self || !method) {
            return nullptr;
        }
        std::scoped_lock lock(self->mutex);
        const MethodRecord* rec = self->FindMethodRecordLocked(method);
        if (!rec || index >= rec->paramTypes.size()) {
            return nullptr;
        }
        return rec->paramTypes[index];
    }

    static const char* ApiMethodGetParamName(const MethodInfo* method, uint32_t index) {
        Impl* self = Active();
        if (!self || !method) {
            return nullptr;
        }
        std::scoped_lock lock(self->mutex);
        const MethodRecord* rec = self->FindMethodRecordLocked(method);
        if (!rec || index >= rec->paramNames.size()) {
            return nullptr;
        }
        return rec->paramNames[index].c_str();
    }

    static const Il2CppType* ApiMethodGetReturnType(const MethodInfo* method) {
        Impl* self = Active();
        if (!self || !method) {
            return nullptr;
        }
        std::scoped_lock lock(self->mutex);
        const MethodRecord* rec = self->FindMethodRecordLocked(method);
        return rec ? rec->returnType : nullptr;
    }

    static uint32_t ApiMethodGetFlags(const MethodInfo* method, uint32_t* iflags) {
        Impl* self = Active();
        if (!self || !method) {
            if (iflags) {
                *iflags = 0;
            }
            return 0;
        }
        std::scoped_lock lock(self->mutex);
        const MethodRecord* rec = self->FindMethodRecordLocked(method);
        if (!rec) {
            if (iflags) {
                *iflags = 0;
            }
            return 0;
        }
        if (iflags) {
            *iflags = rec->iflags;
        }
        return rec->flags;
    }

    static bool ApiMethodIsGeneric(const MethodInfo* method) {
        Impl* self = Active();
        if (!self || !method) {
            return false;
        }
        std::scoped_lock lock(self->mutex);
        const MethodRecord* rec = self->FindMethodRecordLocked(method);
        return rec && rec->isGeneric;
    }

    static char* ApiTypeGetName(const Il2CppType* type) {
        Impl* self = Active();
        if (!self || !type) {
            return nullptr;
        }
        const size_t len = type->name.size();
        char* copy = static_cast<char*>(std::malloc(len + 1));
        if (!copy) {
            return nullptr;
        }
        std::memcpy(copy, type->name.c_str(), len + 1);
        {
            std::scoped_lock lock(self->mutex);
            self->allocatedTypeNames.insert(copy);
        }
        self->typeNameAllocs.fetch_add(1, std::memory_order_relaxed);
        return copy;
    }

    static Il2CppObject* ApiTypeGetObject(const Il2CppType* type) {
        Impl* self = Active();
        if (!self || !type || !type->klass) {
            return nullptr;
        }
        std::scoped_lock lock(self->mutex);
        return self->GetOrCreateSystemTypeLocked(type->klass);
    }

    static Il2CppString* ApiStringNew(const char* str) {
        if (!str) {
            return ApiStringNewUtf16(u"", 0);
        }
        return ApiStringNewLen(str, static_cast<uint32_t>(std::strlen(str)));
    }

    static Il2CppString* ApiStringNewLen(const char* str, uint32_t length) {
        Impl* self = Active();
        if (!self) {
            return nullptr;
        }
        const std::wstring wide = (str && length > 0)
            ? Utf8ToWideLocal(std::string_view(str, length))
            : std::wstring{};
        std::scoped_lock lock(self->mutex);
        return self->AllocateStringUtf16Locked(
            reinterpret_cast<const Il2CppChar*>(wide.data()),
            static_cast<int32_t>(wide.size())
        );
    }

    static Il2CppString* ApiStringNewUtf16(const Il2CppChar* text, int32_t len) {
        Impl* self = Active();
        if (!self) {
            return nullptr;
        }
        std::scoped_lock lock(self->mutex);
        return self->AllocateStringUtf16Locked(text, len);
    }

    static Il2CppChar* ApiStringChars(Il2CppString* str) {
        return str ? str->chars : nullptr;
    }

    static int32_t ApiStringLength(Il2CppString* str) {
        return str ? str->length : 0;
    }

    static Il2CppObject* ApiObjectNew(const Il2CppClass* klass) {
        Impl* self = Active();
        if (!self || !klass) {
            return nullptr;
        }
        std::scoped_lock lock(self->mutex);
        return self->AllocateRawLocked(
            self->EffectiveInstanceSizeLocked(klass),
            const_cast<Il2CppClass*>(klass)
        );
    }

    static Il2CppClass* ApiObjectGetClass(Il2CppObject* obj) {
        return obj ? obj->klass : nullptr;
    }

    static const MethodInfo* ApiObjectGetVirtualMethod(Il2CppObject* obj, const MethodInfo* method) {
        Impl* self = Active();
        if (!self || !obj || !obj->klass || !method) {
            return method;
        }
        std::scoped_lock lock(self->mutex);
        const MethodRecord* baseRec = self->FindMethodRecordLocked(method);
        if (!baseRec) {
            return method;
        }
        for (Il2CppClass* cur = obj->klass; cur != nullptr; cur = cur->parent) {
            for (const auto& candidate : cur->methods) {
                if (candidate->nameStorage != baseRec->nameStorage) {
                    continue;
                }
                if (candidate->paramTypes.size() != baseRec->paramTypes.size()) {
                    continue;
                }
                bool paramsMatch = true;
                for (size_t i = 0; i < candidate->paramTypes.size(); ++i) {
                    const std::string_view a = candidate->paramTypes[i] ? candidate->paramTypes[i]->name : "";
                    const std::string_view b = baseRec->paramTypes[i] ? baseRec->paramTypes[i]->name : "";
                    if (a != b) {
                        paramsMatch = false;
                        break;
                    }
                }
                if (paramsMatch) {
                    return &candidate->info;
                }
            }
        }
        return method;
    }

    static void* ApiObjectUnbox(Il2CppObject* obj) {
        if (!obj) {
            return nullptr;
        }
        return reinterpret_cast<uint8_t*>(obj) + sizeof(Il2CppObject);
    }

    static Il2CppObject* ApiValueBox(Il2CppClass* klass, void* data) {
        Impl* self = Active();
        if (!self || !klass) {
            return nullptr;
        }
        std::scoped_lock lock(self->mutex);
        const size_t payloadSize = klass->valueSize > 0
            ? static_cast<size_t>(klass->valueSize)
            : (self->EffectiveInstanceSizeLocked(klass) > sizeof(Il2CppObject)
                ? self->EffectiveInstanceSizeLocked(klass) - sizeof(Il2CppObject)
                : sizeof(void*));
        Il2CppObject* boxed = self->AllocateRawLocked(sizeof(Il2CppObject) + payloadSize, klass);
        if (boxed && data && payloadSize > 0) {
            std::memcpy(reinterpret_cast<uint8_t*>(boxed) + sizeof(Il2CppObject), data, payloadSize);
        }
        return boxed;
    }

    static Il2CppClass* ApiArrayClassGet(Il2CppClass* elementClass, uint32_t rank) {
        Impl* self = Active();
        if (!self) {
            return nullptr;
        }
        std::scoped_lock lock(self->mutex);
        return self->GetOrCreateArrayClassLocked(elementClass, rank);
    }

    static Il2CppArray* ApiArrayNew(Il2CppClass* elementTypeInfo, uintptr_t length) {
        Impl* self = Active();
        if (!self) {
            return nullptr;
        }
        std::scoped_lock lock(self->mutex);
        Il2CppClass* arrayKlass = self->GetOrCreateArrayClassLocked(elementTypeInfo, 1);
        const auto elemSize = static_cast<size_t>(self->EffectiveElementSizeLocked(elementTypeInfo));
        const size_t dataBytes = std::max<size_t>(static_cast<size_t>(length), 1u) * elemSize;
        const size_t totalBytes = offsetof(Il2CppArray, vector) + dataBytes;
        void* raw = std::calloc(1, totalBytes);
        if (!raw) {
            return nullptr;
        }
        auto* arr = static_cast<Il2CppArray*>(raw);
        arr->object.klass = arrayKlass;
        arr->object.monitor = nullptr;
        arr->bounds = nullptr;
        arr->maxLength = length;
        self->heapBlocks.emplace_back(raw);
        self->nativeAlive.emplace(&arr->object, true);
        return arr;
    }

    static uint32_t ApiArrayLength(Il2CppArray* array) {
        return array ? static_cast<uint32_t>(array->maxLength) : 0u;
    }

    static int ApiArrayElementSize(const Il2CppClass* arrayClass) {
        Impl* self = Active();
        if (!self || !arrayClass) {
            return static_cast<int>(sizeof(void*));
        }
        std::scoped_lock lock(self->mutex);
        if (arrayClass->isArray && arrayClass->elementSize > 0) {
            return arrayClass->elementSize;
        }
        if (arrayClass->isArray && arrayClass->elementClass) {
            return self->EffectiveElementSizeLocked(arrayClass->elementClass);
        }
        return self->EffectiveElementSizeLocked(arrayClass);
    }

    static Il2CppObject* ApiRuntimeInvoke(
        const MethodInfo* method,
        void* obj,
        void** params,
        Il2CppException** exc
    ) {
        if (exc) {
            *exc = nullptr;
        }
        Impl* self = Active();
        if (!self || !method) {
            return nullptr;
        }
        InvokeHandler handler;
        {
            std::scoped_lock lock(self->mutex);
            if (const MethodRecord* rec = self->FindMethodRecordLocked(method)) {
                handler = rec->invokeHandler;
            }
        }
        if (!handler) {
            return nullptr;
        }
        return handler(static_cast<Il2CppObject*>(obj), params, exc, method);
    }

    static void ApiRuntimeClassInit(Il2CppClass* klass) {
        Impl* self = Active();
        if (!self || !klass) {
            return;
        }
        ClassInitHandler handler;
        {
            std::scoped_lock lock(self->mutex);
            ++klass->initCount;
            handler = klass->initHandler;
        }
        if (handler) {
            handler(klass);
        }
    }

    static Il2CppMethodPointer ApiResolveIcall(const char* name) {
        Impl* self = Active();
        if (!self || !name) {
            return nullptr;
        }
        std::scoped_lock lock(self->mutex);
        const auto it = self->icalls.find(name);
        return it != self->icalls.end() ? it->second : nullptr;
    }

    static Il2CppThread* ApiThreadAttach(Il2CppDomain*) {
        Impl* self = Active();
        if (!self) {
            return nullptr;
        }
        std::scoped_lock lock(self->mutex);
        auto thread = std::make_unique<Il2CppThread>();
        thread->threadId = GetCurrentThreadId();
        Il2CppThread* raw = thread.get();
        self->threads.push_back(std::move(thread));
        return raw;
    }

    static void ApiThreadDetach(Il2CppThread*) {}

    static void ApiFree(void* ptr) {
        if (!ptr) {
            return;
        }
        Impl* self = Active();
        if (self) {
            self->freeCalls.fetch_add(1, std::memory_order_relaxed);
            std::scoped_lock lock(self->mutex);
            self->allocatedTypeNames.erase(ptr);
        }
        std::free(ptr);
    }

    static Il2CppGcHandle ApiGcHandleNew(Il2CppObject* obj, bool pinned) {
        Impl* self = Active();
        if (!self) {
            return 0;
        }
        std::scoped_lock lock(self->mutex);
        const Il2CppGcHandle handle = self->nextHandle++;
        self->gcHandles.emplace(handle, HandleEntry{
            .target = obj,
            .isWeak = false,
            .pinned = pinned,
            .trackResurrection = false,
        });
        return handle;
    }

    static Il2CppGcHandle ApiGcHandleNewWeakRef(Il2CppObject* obj, bool trackResurrection) {
        Impl* self = Active();
        if (!self) {
            return 0;
        }
        std::scoped_lock lock(self->mutex);
        const Il2CppGcHandle handle = self->nextHandle++;
        self->gcHandles.emplace(handle, HandleEntry{
            .target = obj,
            .isWeak = true,
            .pinned = false,
            .trackResurrection = trackResurrection,
        });
        return handle;
    }

    static void ApiGcHandleFree(Il2CppGcHandle gchandle) {
        Impl* self = Active();
        if (!self || gchandle == 0) {
            return;
        }
        std::scoped_lock lock(self->mutex);
        if (self->gcHandles.erase(gchandle) > 0) {
            ++self->freedHandles;
        }
    }

    static Il2CppObject* ApiGcHandleGetTarget(Il2CppGcHandle gchandle) {
        Impl* self = Active();
        if (!self || gchandle == 0) {
            return nullptr;
        }
        std::scoped_lock lock(self->mutex);
        const auto it = self->gcHandles.find(gchandle);
        return it != self->gcHandles.end() ? it->second.target : nullptr;
    }

    static void ApiGcWbarrierSetField(Il2CppObject*, void** targetAddress, void* value) {
        if (targetAddress) {
            *targetAddress = value;
        }
        Impl* self = Active();
        if (self) {
            std::scoped_lock lock(self->mutex);
            ++self->writeBarriers;
        }
    }

    void InitApiTable() {
        apiTable.domain_get = &ApiDomainGet;
        apiTable.domain_get_assemblies = &ApiDomainGetAssemblies;
        apiTable.domain_assembly_open = &ApiDomainAssemblyOpen;
        apiTable.assembly_get_image = &ApiAssemblyGetImage;
        apiTable.image_get_name = &ApiImageGetName;
        apiTable.image_get_class_count = &ApiImageGetClassCount;
        apiTable.image_get_class = &ApiImageGetClass;

        apiTable.class_from_name = &ApiClassFromName;
        apiTable.class_from_type = &ApiClassFromType;
        apiTable.class_from_system_type = &ApiClassFromSystemType;
        apiTable.class_get_image = &ApiClassGetImage;
        apiTable.class_get_name = &ApiClassGetName;
        apiTable.class_get_namespace = &ApiClassGetNamespace;
        apiTable.class_get_parent = &ApiClassGetParent;
        apiTable.class_get_nested_types = &ApiClassGetNestedTypes;
        apiTable.class_get_interfaces = &ApiClassGetInterfaces;
        apiTable.class_is_valuetype = &ApiClassIsValueType;
        apiTable.class_is_enum = &ApiClassIsEnum;
        apiTable.class_is_assignable_from = &ApiClassIsAssignableFrom;
        apiTable.class_value_size = &ApiClassValueSize;
        apiTable.class_for_each = &ApiClassForEach;
        apiTable.class_get_type = &ApiClassGetType;

        apiTable.class_get_methods = &ApiClassGetMethods;
        apiTable.class_get_method_from_name = &ApiClassGetMethodFromName;
        apiTable.class_get_fields = &ApiClassGetFields;
        apiTable.class_get_field_from_name = &ApiClassGetFieldFromName;

        apiTable.field_get_name = &ApiFieldGetName;
        apiTable.field_get_type = &ApiFieldGetType;
        apiTable.field_get_flags = &ApiFieldGetFlags;
        apiTable.field_get_offset = &ApiFieldGetOffset;
        apiTable.field_get_value = &ApiFieldGetValue;
        apiTable.field_set_value = &ApiFieldSetValue;
        apiTable.field_static_get_value = &ApiFieldStaticGetValue;
        apiTable.field_static_set_value = &ApiFieldStaticSetValue;

        apiTable.method_get_name = &ApiMethodGetName;
        apiTable.method_get_class = &ApiMethodGetClass;
        apiTable.method_get_param_count = &ApiMethodGetParamCount;
        apiTable.method_get_param = &ApiMethodGetParam;
        apiTable.method_get_param_name = &ApiMethodGetParamName;
        apiTable.method_get_return_type = &ApiMethodGetReturnType;
        apiTable.method_get_flags = &ApiMethodGetFlags;
        apiTable.method_is_generic = &ApiMethodIsGeneric;

        apiTable.type_get_name = &ApiTypeGetName;
        apiTable.type_get_object = &ApiTypeGetObject;

        apiTable.string_new = &ApiStringNew;
        apiTable.string_new_len = &ApiStringNewLen;
        apiTable.string_new_utf16 = &ApiStringNewUtf16;
        apiTable.string_chars = &ApiStringChars;
        apiTable.string_length = &ApiStringLength;

        apiTable.object_new = &ApiObjectNew;
        apiTable.object_get_class = &ApiObjectGetClass;
        apiTable.object_get_virtual_method = &ApiObjectGetVirtualMethod;
        apiTable.object_unbox = &ApiObjectUnbox;
        apiTable.value_box = &ApiValueBox;

        apiTable.array_class_get = &ApiArrayClassGet;
        apiTable.array_new = &ApiArrayNew;
        apiTable.array_length = &ApiArrayLength;
        apiTable.array_element_size = &ApiArrayElementSize;

        apiTable.runtime_invoke = &ApiRuntimeInvoke;
        apiTable.runtime_class_init = &ApiRuntimeClassInit;
        apiTable.resolve_icall = &ApiResolveIcall;

        apiTable.thread_attach = &ApiThreadAttach;
        apiTable.thread_detach = &ApiThreadDetach;

        apiTable.free_mem = &ApiFree;

        apiTable.gchandle_new = &ApiGcHandleNew;
        apiTable.gchandle_new_weakref = &ApiGcHandleNewWeakRef;
        apiTable.gchandle_free = &ApiGcHandleFree;
        apiTable.gchandle_get_target = &ApiGcHandleGetTarget;
        apiTable.gc_wbarrier_set_field = &ApiGcWbarrierSetField;
    }
};

// ---- FakeRuntime public methods ----

FakeRuntime::FakeRuntime()
    : impl_(std::make_unique<Impl>()) {}

FakeRuntime::~FakeRuntime() {
    Uninstall();
}

void FakeRuntime::Install() {
    activeRuntimeImpl.store(impl_.get(), std::memory_order_release);
    Il2Cpp::SetApiTableForTest(&impl_->apiTable);
}

void FakeRuntime::Uninstall() {
    Impl* expected = impl_.get();
    if (activeRuntimeImpl.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel)) {
        Il2Cpp::SetApiTableForTest(nullptr);
    }
}

const Il2CppApi& FakeRuntime::GetApiTable() const noexcept {
    return impl_->apiTable;
}

const Il2CppImage* FakeRuntime::AddAssembly(std::string_view assemblyName) {
    std::scoped_lock lock(impl_->mutex);
    return impl_->EnsureImageLocked(assemblyName);
}

const Il2CppImage* FakeRuntime::FindImage(std::string_view assemblyName) const {
    std::scoped_lock lock(impl_->mutex);
    const std::string key = StripDllExtLower(assemblyName);
    const auto it = impl_->imageByKey.find(key);
    return it != impl_->imageByKey.end() ? it->second : nullptr;
}

Il2CppClass* FakeRuntime::AddClass(
    std::string_view assemblyName,
    std::string_view namespaze,
    std::string_view className,
    Il2CppClass* parent
) {
    std::scoped_lock lock(impl_->mutex);
    return impl_->EnsureClassLocked(assemblyName, namespaze, className, parent);
}

Il2CppClass* FakeRuntime::AddValueType(
    std::string_view assemblyName,
    std::string_view namespaze,
    std::string_view className,
    int32_t valueSize,
    uint32_t alignment
) {
    std::scoped_lock lock(impl_->mutex);
    Il2CppClass* klass = impl_->EnsureClassLocked(
        assemblyName,
        namespaze,
        className,
        impl_->valueTypeClass
    );
    klass->isValueType = true;
    klass->valueSize = valueSize;
    klass->alignment = alignment > 0 ? alignment : static_cast<uint32_t>(std::clamp(valueSize, 1, 8));
    klass->elementSize = valueSize;
    klass->instanceSize = sizeof(Il2CppObject) + static_cast<size_t>(std::max(valueSize, 0));
    return klass;
}

Il2CppClass* FakeRuntime::AddEnum(
    std::string_view assemblyName,
    std::string_view namespaze,
    std::string_view className,
    int32_t valueSize
) {
    std::scoped_lock lock(impl_->mutex);
    Il2CppClass* klass = impl_->EnsureClassLocked(
        assemblyName,
        namespaze,
        className,
        impl_->enumClass
    );
    klass->isValueType = true;
    klass->isEnum = true;
    klass->valueSize = valueSize;
    klass->alignment = static_cast<uint32_t>(std::clamp(valueSize, 1, 8));
    klass->elementSize = valueSize;
    klass->instanceSize = sizeof(Il2CppObject) + static_cast<size_t>(std::max(valueSize, 0));
    return klass;
}

Il2CppClass* FakeRuntime::FindClass(
    std::string_view assemblyName,
    std::string_view namespaze,
    std::string_view className
) const {
    std::scoped_lock lock(impl_->mutex);
    const std::string key = StripDllExtLower(assemblyName);
    const auto it = impl_->imageByKey.find(key);
    if (it == impl_->imageByKey.end()) {
        return nullptr;
    }
    return impl_->FindClassLocked(it->second, namespaze, className);
}

void FakeRuntime::SetClassParent(Il2CppClass* klass, Il2CppClass* parent) {
    if (!klass) {
        return;
    }
    std::scoped_lock lock(impl_->mutex);
    klass->parent = parent;
}

void FakeRuntime::AddNestedClass(Il2CppClass* declaringClass, Il2CppClass* nestedClass) {
    if (!declaringClass || !nestedClass) {
        return;
    }
    std::scoped_lock lock(impl_->mutex);
    declaringClass->nestedTypes.push_back(nestedClass);
}

void FakeRuntime::AddInterface(Il2CppClass* klass, Il2CppClass* iface) {
    if (!klass || !iface) {
        return;
    }
    std::scoped_lock lock(impl_->mutex);
    klass->interfaces.push_back(iface);
}

void FakeRuntime::SetClassValueType(
    Il2CppClass* klass,
    bool isValueType,
    int32_t valueSize,
    uint32_t alignment
) {
    if (!klass) {
        return;
    }
    std::scoped_lock lock(impl_->mutex);
    klass->isValueType = isValueType;
    if (valueSize > 0) {
        klass->valueSize = valueSize;
        klass->elementSize = valueSize;
        klass->instanceSize = std::max(
            klass->instanceSize,
            sizeof(Il2CppObject) + static_cast<size_t>(valueSize)
        );
    }
    if (alignment > 0) {
        klass->alignment = alignment;
    }
}

void FakeRuntime::SetClassEnum(Il2CppClass* klass, bool isEnum) {
    if (!klass) {
        return;
    }
    std::scoped_lock lock(impl_->mutex);
    klass->isEnum = isEnum;
    if (isEnum) {
        klass->isValueType = true;
    }
}

void FakeRuntime::SetClassElementSize(Il2CppClass* klass, int32_t elementSize) {
    if (!klass) {
        return;
    }
    std::scoped_lock lock(impl_->mutex);
    klass->elementSize = elementSize;
}

void FakeRuntime::SetClassInitHandler(Il2CppClass* klass, ClassInitHandler handler) {
    if (!klass) {
        return;
    }
    std::scoped_lock lock(impl_->mutex);
    klass->initHandler = std::move(handler);
}

uint32_t FakeRuntime::GetClassInitCount(Il2CppClass* klass) const {
    if (!klass) {
        return 0;
    }
    std::scoped_lock lock(impl_->mutex);
    return klass->initCount;
}

const Il2CppType* FakeRuntime::GetOrCreateType(std::string_view typeName, Il2CppClass* klass) {
    std::scoped_lock lock(impl_->mutex);
    return impl_->EnsureTypeLocked(typeName, klass);
}

Il2CppObject* FakeRuntime::GetOrCreateSystemTypeObject(Il2CppClass* klass) {
    std::scoped_lock lock(impl_->mutex);
    return impl_->GetOrCreateSystemTypeLocked(klass);
}

Il2CppClass* FakeRuntime::ObjectClass() const noexcept { return impl_->objectClass; }
Il2CppClass* FakeRuntime::StringClass() const noexcept { return impl_->stringClass; }
Il2CppClass* FakeRuntime::ArrayClass() const noexcept { return impl_->arrayClass; }
Il2CppClass* FakeRuntime::TypeClass() const noexcept { return impl_->typeClass; }
Il2CppClass* FakeRuntime::Int32Class() const noexcept { return impl_->int32Class; }
Il2CppClass* FakeRuntime::SingleClass() const noexcept { return impl_->singleClass; }
Il2CppClass* FakeRuntime::BooleanClass() const noexcept { return impl_->booleanClass; }

FieldInfo* FakeRuntime::AddField(Il2CppClass* klass, const FieldSpec& spec) {
    if (!klass || spec.name.empty()) {
        return nullptr;
    }
    std::scoped_lock lock(impl_->mutex);
    const bool isStatic = spec.isStatic || ((spec.flags & kFieldAttributeStatic) != 0);
    const size_t fieldSize = spec.size > 0 ? spec.size : impl_->DeduceFieldSizeLocked(spec.typeName);
    const size_t align = std::clamp<size_t>(fieldSize, 1, 8);

    auto field = std::make_unique<FieldInfo>();
    field->name = spec.name;
    field->type = impl_->EnsureTypeLocked(spec.typeName, nullptr);
    field->parent = klass;
    field->flags = isStatic ? (spec.flags | kFieldAttributeStatic) : spec.flags;
    field->size = fieldSize;
    field->isStatic = isStatic;

    if (isStatic) {
        field->offset = spec.offset == kAutoOffset ? 0 : spec.offset;
        field->staticStorage.assign(fieldSize, 0);
    } else {
        if (spec.offset == kAutoOffset) {
            field->offset = AlignUp(impl_->EffectiveInstanceSizeLocked(klass), align);
        } else {
            field->offset = spec.offset;
        }
        const size_t required = AlignUp(field->offset + fieldSize, 8);
        if (required > klass->instanceSize) {
            klass->instanceSize = required;
        }
    }

    FieldInfo* raw = field.get();
    klass->fields.push_back(std::move(field));
    return raw;
}

FieldInfo* FakeRuntime::AddField(
    Il2CppClass* klass,
    std::string_view name,
    std::string_view typeName,
    size_t offset,
    size_t size,
    int flags
) {
    return AddField(klass, FieldSpec{
        .name = std::string(name),
        .typeName = std::string(typeName),
        .offset = offset,
        .size = size,
        .flags = flags,
        .isStatic = (flags & kFieldAttributeStatic) != 0,
    });
}

FieldInfo* FakeRuntime::AddStaticField(
    Il2CppClass* klass,
    std::string_view name,
    std::string_view typeName,
    size_t size,
    int flags
) {
    return AddField(klass, FieldSpec{
        .name = std::string(name),
        .typeName = std::string(typeName),
        .offset = 0,
        .size = size,
        .flags = flags | kFieldAttributeStatic,
        .isStatic = true,
    });
}

const MethodInfo* FakeRuntime::AddMethod(Il2CppClass* klass, const MethodSpec& spec) {
    if (!klass || spec.name.empty()) {
        return nullptr;
    }
    std::scoped_lock lock(impl_->mutex);
    const bool isStatic = spec.isStatic || ((spec.flags & kMethodAttributeStatic) != 0u);

    auto rec = std::make_unique<MethodRecord>();
    rec->nameStorage = spec.name;
    rec->returnType = impl_->EnsureTypeLocked(spec.returnType, nullptr);
    rec->paramTypes.reserve(spec.paramTypes.size());
    for (const auto& pType : spec.paramTypes) {
        rec->paramTypes.push_back(impl_->EnsureTypeLocked(pType, nullptr));
    }
    rec->paramNames = spec.paramNames;
    rec->flags = isStatic ? (spec.flags | kMethodAttributeStatic) : spec.flags;
    rec->iflags = spec.iflags;
    rec->isStatic = isStatic;
    rec->isGeneric = spec.isGeneric;
    rec->invokeHandler = spec.invokeHandler;

    rec->info.methodPointer = reinterpret_cast<Il2CppMethodPointer>(spec.methodPointer);
    rec->info.virtualMethodPointer = spec.virtualMethodPointer
        ? reinterpret_cast<Il2CppMethodPointer>(spec.virtualMethodPointer)
        : reinterpret_cast<Il2CppMethodPointer>(spec.methodPointer);
    rec->info.invokerMethod = nullptr;
    rec->info.name = rec->nameStorage.c_str();
    rec->info.klass = klass;

    const MethodInfo* raw = &rec->info;
    klass->methodLookup.emplace(raw, rec.get());
    impl_->globalMethodMap.emplace(raw, rec.get());
    klass->methods.push_back(std::move(rec));
    return raw;
}

void FakeRuntime::SetMethodPointer(const MethodInfo* method, void* pointer) {
    if (!method) {
        return;
    }
    std::scoped_lock lock(impl_->mutex);
    if (MethodRecord* rec = impl_->FindMethodRecordLocked(method)) {
        rec->info.methodPointer = reinterpret_cast<Il2CppMethodPointer>(pointer);
        if (!rec->info.virtualMethodPointer) {
            rec->info.virtualMethodPointer = reinterpret_cast<Il2CppMethodPointer>(pointer);
        }
    }
}

void FakeRuntime::SetMethodVirtualPointer(const MethodInfo* method, void* pointer) {
    if (!method) {
        return;
    }
    std::scoped_lock lock(impl_->mutex);
    if (MethodRecord* rec = impl_->FindMethodRecordLocked(method)) {
        rec->info.virtualMethodPointer = reinterpret_cast<Il2CppMethodPointer>(pointer);
    }
}

void FakeRuntime::SetMethodInvokeHandler(const MethodInfo* method, InvokeHandler handler) {
    if (!method) {
        return;
    }
    std::scoped_lock lock(impl_->mutex);
    if (MethodRecord* rec = impl_->FindMethodRecordLocked(method)) {
        rec->invokeHandler = std::move(handler);
    }
}

void FakeRuntime::SetMethodFlags(const MethodInfo* method, uint32_t flags, uint32_t iflags) {
    if (!method) {
        return;
    }
    std::scoped_lock lock(impl_->mutex);
    if (MethodRecord* rec = impl_->FindMethodRecordLocked(method)) {
        rec->flags = flags;
        rec->iflags = iflags;
        rec->isStatic = (flags & kMethodAttributeStatic) != 0u;
    }
}

void FakeRuntime::SetMethodGeneric(const MethodInfo* method, bool isGeneric) {
    if (!method) {
        return;
    }
    std::scoped_lock lock(impl_->mutex);
    if (MethodRecord* rec = impl_->FindMethodRecordLocked(method)) {
        rec->isGeneric = isGeneric;
    }
}

void FakeRuntime::RegisterIcall(std::string_view name, Il2CppMethodPointer fn) {
    if (name.empty()) {
        return;
    }
    std::scoped_lock lock(impl_->mutex);
    impl_->icalls[std::string(name)] = fn;
}

Il2CppObject* FakeRuntime::NewObject(Il2CppClass* klass) {
    if (!klass) {
        return nullptr;
    }
    std::scoped_lock lock(impl_->mutex);
    return impl_->AllocateRawLocked(impl_->EffectiveInstanceSizeLocked(klass), klass);
}

Il2CppString* FakeRuntime::NewString(std::string_view utf8) {
    const std::wstring wide = Utf8ToWideLocal(utf8);
    std::scoped_lock lock(impl_->mutex);
    return impl_->AllocateStringUtf16Locked(
        reinterpret_cast<const Il2CppChar*>(wide.data()),
        static_cast<int32_t>(wide.size())
    );
}

Il2CppString* FakeRuntime::NewStringUtf16(std::u16string_view utf16) {
    std::scoped_lock lock(impl_->mutex);
    return impl_->AllocateStringUtf16Locked(utf16.data(), static_cast<int32_t>(utf16.size()));
}

std::string FakeRuntime::ReadStringUtf8(const Il2CppString* str) const {
    if (!str || str->length <= 0) {
        return {};
    }
    return WideToUtf8Local(std::u16string_view(str->chars, static_cast<size_t>(str->length)));
}

Il2CppArray* FakeRuntime::NewArray(Il2CppClass* elementClass, size_t length) {
    std::scoped_lock lock(impl_->mutex);
    Il2CppClass* arrayKlass = impl_->GetOrCreateArrayClassLocked(elementClass, 1);
    const auto elemSize = static_cast<size_t>(impl_->EffectiveElementSizeLocked(elementClass));
    const size_t dataBytes = std::max<size_t>(length, 1u) * elemSize;
    const size_t totalBytes = offsetof(Il2CppArray, vector) + dataBytes;
    void* raw = std::calloc(1, totalBytes);
    if (!raw) {
        return nullptr;
    }
    auto* arr = static_cast<Il2CppArray*>(raw);
    arr->object.klass = arrayKlass;
    arr->object.monitor = nullptr;
    arr->bounds = nullptr;
    arr->maxLength = length;
    impl_->heapBlocks.emplace_back(raw);
    impl_->nativeAlive.emplace(&arr->object, true);
    return arr;
}

Il2CppObject* FakeRuntime::BoxRaw(Il2CppClass* valueClass, const void* data) {
    if (!valueClass) {
        return nullptr;
    }
    std::scoped_lock lock(impl_->mutex);
    const size_t payloadSize = valueClass->valueSize > 0
        ? static_cast<size_t>(valueClass->valueSize)
        : (impl_->EffectiveInstanceSizeLocked(valueClass) > sizeof(Il2CppObject)
            ? impl_->EffectiveInstanceSizeLocked(valueClass) - sizeof(Il2CppObject)
            : sizeof(void*));
    Il2CppObject* boxed = impl_->AllocateRawLocked(sizeof(Il2CppObject) + payloadSize, valueClass);
    if (boxed && data && payloadSize > 0) {
        std::memcpy(reinterpret_cast<uint8_t*>(boxed) + sizeof(Il2CppObject), data, payloadSize);
    }
    return boxed;
}

bool FakeRuntime::GetFieldValueRaw(
    Il2CppObject* obj,
    FieldInfo* field,
    void* outValue,
    size_t maxBytes
) const {
    if (!field || !outValue) {
        return false;
    }
    std::scoped_lock lock(impl_->mutex);
    const size_t copyBytes = maxBytes > 0 ? std::min(field->size, maxBytes) : field->size;
    if (field->isStatic) {
        if (field->staticStorage.empty()) {
            return false;
        }
        std::memcpy(outValue, field->staticStorage.data(), std::min(copyBytes, field->staticStorage.size()));
        return true;
    }
    if (!obj) {
        return false;
    }
    std::memcpy(outValue, reinterpret_cast<const uint8_t*>(obj) + field->offset, copyBytes);
    return true;
}

bool FakeRuntime::SetFieldValueRaw(
    Il2CppObject* obj,
    FieldInfo* field,
    const void* value,
    size_t maxBytes
) {
    if (!field || !value) {
        return false;
    }
    std::scoped_lock lock(impl_->mutex);
    const size_t copyBytes = maxBytes > 0 ? std::min(field->size, maxBytes) : field->size;
    if (field->isStatic) {
        if (field->staticStorage.empty()) {
            return false;
        }
        std::memcpy(field->staticStorage.data(), value, std::min(copyBytes, field->staticStorage.size()));
        return true;
    }
    if (!obj) {
        return false;
    }
    std::memcpy(reinterpret_cast<uint8_t*>(obj) + field->offset, value, copyBytes);
    return true;
}

bool FakeRuntime::GetStaticFieldValueRaw(FieldInfo* field, void* outValue, size_t maxBytes) const {
    if (!field || !field->isStatic || !outValue) {
        return false;
    }
    std::scoped_lock lock(impl_->mutex);
    if (field->staticStorage.empty()) {
        return false;
    }
    const size_t copyBytes = maxBytes > 0 ? std::min(field->size, maxBytes) : field->size;
    std::memcpy(outValue, field->staticStorage.data(), std::min(copyBytes, field->staticStorage.size()));
    return true;
}

bool FakeRuntime::SetStaticFieldValueRaw(FieldInfo* field, const void* value, size_t maxBytes) {
    if (!field || !field->isStatic || !value) {
        return false;
    }
    std::scoped_lock lock(impl_->mutex);
    if (field->staticStorage.empty()) {
        return false;
    }
    const size_t copyBytes = maxBytes > 0 ? std::min(field->size, maxBytes) : field->size;
    std::memcpy(field->staticStorage.data(), value, std::min(copyBytes, field->staticStorage.size()));
    return true;
}

void FakeRuntime::SimulateCollectWeak(bool includeTrackResurrection) {
    std::scoped_lock lock(impl_->mutex);
    for (auto& [handle, entry] : impl_->gcHandles) {
        if (entry.isWeak && (includeTrackResurrection || !entry.trackResurrection)) {
            entry.target = nullptr;
        }
    }
}

void FakeRuntime::SimulateCollectWeakForObject(Il2CppObject* target) {
    if (!target) {
        return;
    }
    std::scoped_lock lock(impl_->mutex);
    for (auto& [handle, entry] : impl_->gcHandles) {
        if (entry.isWeak && entry.target == target) {
            entry.target = nullptr;
        }
    }
}

void FakeRuntime::SetNativeAlive(Il2CppObject* obj, bool alive) {
    if (!obj) {
        return;
    }
    std::scoped_lock lock(impl_->mutex);
    impl_->nativeAlive[obj] = alive;
    impl_->SyncCachedPtrLocked(obj, alive);
}

bool FakeRuntime::IsNativeAlive(Il2CppObject* obj) const {
    if (!obj) {
        return false;
    }
    std::scoped_lock lock(impl_->mutex);
    const auto it = impl_->nativeAlive.find(obj);
    return it == impl_->nativeAlive.end() ? true : it->second;
}

size_t FakeRuntime::GetLiveHandleCount() const {
    std::scoped_lock lock(impl_->mutex);
    return impl_->gcHandles.size();
}

size_t FakeRuntime::GetFreedHandleCount() const {
    std::scoped_lock lock(impl_->mutex);
    return impl_->freedHandles;
}

size_t FakeRuntime::GetWriteBarrierCount() const {
    std::scoped_lock lock(impl_->mutex);
    return impl_->writeBarriers;
}

size_t FakeRuntime::GetFreeCallCount() const {
    return impl_->freeCalls.load(std::memory_order_relaxed);
}

size_t FakeRuntime::GetOutstandingTypeNameAllocs() const {
    std::scoped_lock lock(impl_->mutex);
    return impl_->allocatedTypeNames.size();
}

FieldInfo* FakeRuntime::FindFieldOnClass(Il2CppClass* klass, std::string_view fieldName) const {
    std::scoped_lock lock(impl_->mutex);
    return impl_->FindFieldLocked(klass, fieldName);
}

void FakeRuntime::EnsureListFields(Il2CppClass* listClass) {
    if (!listClass) {
        return;
    }
    if (!FindFieldOnClass(listClass, "_items")) {
        AddField(listClass, "_items", "System.Array", 0x10, sizeof(void*));
    }
    if (!FindFieldOnClass(listClass, "_size")) {
        AddField(listClass, "_size", "System.Int32", 0x18, sizeof(int32_t));
    }
}

// ---- FakeHost implementation ----

struct FakeHost::Impl {
    mutable std::mutex mutex;
    std::vector<LogEntry> logs;
    std::vector<NotifyEntry> notifications;
    std::vector<ToastEntry> toasts;
    std::vector<ConfirmEntry> confirms;
    std::vector<HookRecord> hooks;
    std::unordered_map<void*, size_t> hookIndexByTarget;
    size_t duplicateHookCount = 0;

    static void OnLog(void* ctx, int32_t level, const char* message) {
        auto* self = static_cast<Impl*>(ctx);
        if (!self) {
            return;
        }
        std::scoped_lock lock(self->mutex);
        self->logs.push_back(LogEntry{
            .level = static_cast<GkmPluginLogLevel>(level),
            .message = message ? message : "",
        });
    }

    static int32_t OnRegisterHook(
        void* ctx,
        const char* name,
        void* target,
        void* detour,
        void** originalOut
    ) {
        auto* self = static_cast<Impl*>(ctx);
        if (!self || !name || name[0] == '\0' || !target || !detour || !originalOut) {
            return GKM_PLUGIN_INVALID_ARGUMENT;
        }
        std::scoped_lock lock(self->mutex);
        if (self->hookIndexByTarget.find(target) != self->hookIndexByTarget.end()) {
            ++self->duplicateHookCount;
            return GKM_PLUGIN_DUPLICATE;
        }
        *originalOut = target;
        const size_t idx = self->hooks.size();
        self->hooks.push_back(HookRecord{
            .name = name,
            .target = target,
            .detour = detour,
            .originalOut = originalOut,
        });
        self->hookIndexByTarget.emplace(target, idx);
        return GKM_PLUGIN_OK;
    }

    static void OnNotify(
        void* ctx,
        const char* title,
        const char* message,
        const char* okText,
        const char* warning
    ) {
        auto* self = static_cast<Impl*>(ctx);
        if (!self) {
            return;
        }
        std::scoped_lock lock(self->mutex);
        self->notifications.push_back(NotifyEntry{
            .title = title ? title : "",
            .message = message ? message : "",
            .okText = okText ? okText : "",
            .warning = warning ? warning : "",
        });
    }

    static void OnToast(
        void* ctx,
        const char* tag,
        const char* message,
        int32_t tone,
        uint32_t durationMs
    ) {
        auto* self = static_cast<Impl*>(ctx);
        if (!self) {
            return;
        }
        std::scoped_lock lock(self->mutex);
        self->toasts.push_back(ToastEntry{
            .tag = tag ? tag : "",
            .message = message ? message : "",
            .tone = static_cast<GkmPluginTone>(tone),
            .durationMs = durationMs,
        });
    }

    static void OnConfirm(
        void* ctx,
        const char* title,
        const char* message,
        const char* warning,
        const char* okText,
        const char* cancelText,
        GkmPluginCallback onConfirm,
        GkmPluginCallback onDismiss,
        void* userData
    ) {
        auto* self = static_cast<Impl*>(ctx);
        if (!self) {
            return;
        }
        std::scoped_lock lock(self->mutex);
        self->confirms.push_back(ConfirmEntry{
            .title = title ? title : "",
            .message = message ? message : "",
            .warning = warning ? warning : "",
            .okText = okText ? okText : "",
            .cancelText = cancelText ? cancelText : "",
            .onConfirm = onConfirm,
            .onDismiss = onDismiss,
            .userData = userData,
            .resolved = false,
        });
    }
};

FakeHost::FakeHost()
    : impl_(std::make_unique<Impl>()) {}

FakeHost::~FakeHost() = default;

GkmPluginHost FakeHost::GetHost() noexcept {
    return GkmPluginHost{
        .abiVersion = GKM_PLUGIN_ABI_VERSION,
        .structSize = sizeof(GkmPluginHost),
        .context = impl_.get(),
        .log = &Impl::OnLog,
        .registerHook = &Impl::OnRegisterHook,
        .notify = &Impl::OnNotify,
        .toast = &Impl::OnToast,
        .confirm = &Impl::OnConfirm,
    };
}

std::vector<FakeHost::LogEntry> FakeHost::GetLogs() const {
    std::scoped_lock lock(impl_->mutex);
    return impl_->logs;
}

std::vector<FakeHost::LogEntry> FakeHost::FilterLogs(
    std::optional<GkmPluginLogLevel> level,
    std::string_view substring
) const {
    std::scoped_lock lock(impl_->mutex);
    std::vector<LogEntry> filtered;
    for (const auto& entry : impl_->logs) {
        if (level && entry.level != *level) {
            continue;
        }
        if (!substring.empty() && entry.message.find(substring) == std::string::npos) {
            continue;
        }
        filtered.push_back(entry);
    }
    return filtered;
}

bool FakeHost::HasLogContaining(
    std::string_view substring,
    std::optional<GkmPluginLogLevel> level
) const {
    return !FilterLogs(level, substring).empty();
}

void FakeHost::ClearLogs() {
    std::scoped_lock lock(impl_->mutex);
    impl_->logs.clear();
}

std::vector<FakeHost::NotifyEntry> FakeHost::GetNotifications() const {
    std::scoped_lock lock(impl_->mutex);
    return impl_->notifications;
}

std::vector<FakeHost::ToastEntry> FakeHost::GetToasts() const {
    std::scoped_lock lock(impl_->mutex);
    return impl_->toasts;
}

std::vector<FakeHost::ConfirmEntry> FakeHost::GetConfirms() const {
    std::scoped_lock lock(impl_->mutex);
    return impl_->confirms;
}

bool FakeHost::TriggerConfirm(size_t index) {
    GkmPluginCallback cb = nullptr;
    void* userData = nullptr;
    {
        std::scoped_lock lock(impl_->mutex);
        if (index >= impl_->confirms.size() || impl_->confirms[index].resolved) {
            return false;
        }
        impl_->confirms[index].resolved = true;
        cb = impl_->confirms[index].onConfirm;
        userData = impl_->confirms[index].userData;
    }
    if (cb) {
        cb(userData);
    }
    return true;
}

bool FakeHost::TriggerDismiss(size_t index) {
    GkmPluginCallback cb = nullptr;
    void* userData = nullptr;
    {
        std::scoped_lock lock(impl_->mutex);
        if (index >= impl_->confirms.size() || impl_->confirms[index].resolved) {
            return false;
        }
        impl_->confirms[index].resolved = true;
        cb = impl_->confirms[index].onDismiss;
        userData = impl_->confirms[index].userData;
    }
    if (cb) {
        cb(userData);
    }
    return true;
}

bool FakeHost::TriggerLastConfirm() {
    size_t idx = 0;
    {
        std::scoped_lock lock(impl_->mutex);
        if (impl_->confirms.empty()) {
            return false;
        }
        idx = impl_->confirms.size() - 1;
    }
    return TriggerConfirm(idx);
}

bool FakeHost::TriggerLastDismiss() {
    size_t idx = 0;
    {
        std::scoped_lock lock(impl_->mutex);
        if (impl_->confirms.empty()) {
            return false;
        }
        idx = impl_->confirms.size() - 1;
    }
    return TriggerDismiss(idx);
}

void FakeHost::ClearUiEvents() {
    std::scoped_lock lock(impl_->mutex);
    impl_->notifications.clear();
    impl_->toasts.clear();
    impl_->confirms.clear();
}

std::vector<FakeHost::HookRecord> FakeHost::GetHooks() const {
    std::scoped_lock lock(impl_->mutex);
    return impl_->hooks;
}

std::optional<FakeHost::HookRecord> FakeHost::FindHookByName(std::string_view name) const {
    std::scoped_lock lock(impl_->mutex);
    for (const auto& hook : impl_->hooks) {
        if (hook.name == name) {
            return hook;
        }
    }
    return std::nullopt;
}

std::optional<FakeHost::HookRecord> FakeHost::FindHookByTarget(void* target) const {
    std::scoped_lock lock(impl_->mutex);
    const auto it = impl_->hookIndexByTarget.find(target);
    if (it == impl_->hookIndexByTarget.end()) {
        return std::nullopt;
    }
    return impl_->hooks[it->second];
}

bool FakeHost::HasHook(std::string_view name) const {
    return FindHookByName(name).has_value();
}

size_t FakeHost::GetDuplicateHookCount() const {
    std::scoped_lock lock(impl_->mutex);
    return impl_->duplicateHookCount;
}

void FakeHost::ClearHooks() {
    std::scoped_lock lock(impl_->mutex);
    impl_->hooks.clear();
    impl_->hookIndexByTarget.clear();
    impl_->duplicateHookCount = 0;
}

// ---- FakeIl2CppFixture implementation ----

FakeIl2CppFixture::FakeIl2CppFixture(std::string_view tempSubdirName) {
    const uint64_t seq = fixtureCounter.fetch_add(1, std::memory_order_relaxed);
    const std::string leaf = std::string(tempSubdirName)
        + "_" + std::to_string(GetCurrentProcessId())
        + "_" + std::to_string(seq);
    tempDir_ = std::filesystem::temp_directory_path() / "gkms_loc_fake" / leaf;
    localFilesDir_ = tempDir_ / "local-files";

    std::error_code ec;
    std::filesystem::remove_all(tempDir_, ec);
    std::filesystem::create_directories(localFilesDir_, ec);

    Config::ResetToDefaults();
    HookBridge::ResetDiagnostics();

    const std::string rootUtf8 = WideToUtf8Local(
        std::u16string_view(
            reinterpret_cast<const char16_t*>(tempDir_.wstring().data()),
            tempDir_.wstring().size()
        )
    );
    GkmLocalization::Runtime::Initialize(host_.GetHost(), rootUtf8);
    runtime_.Install();
}

FakeIl2CppFixture::~FakeIl2CppFixture() {
    runtime_.Uninstall();
    HookBridge::ResetDiagnostics();
    GkmLocalization::Runtime::Shutdown();
    Config::ResetToDefaults();

    std::error_code ec;
    std::filesystem::remove_all(tempDir_, ec);
}

void FakeIl2CppFixture::WriteFile(std::string_view relativePath, std::string_view contents) const {
    const std::filesystem::path target = tempDir_ / std::filesystem::path(Utf8ToWideLocal(relativePath));
    std::error_code ec;
    std::filesystem::create_directories(target.parent_path(), ec);
    std::ofstream out(target, std::ios::binary | std::ios::trunc);
    out.write(contents.data(), static_cast<std::streamsize>(contents.size()));
}

void FakeIl2CppFixture::WriteLocalFile(std::string_view relativePath, std::string_view contents) const {
    const std::filesystem::path target = localFilesDir_ / std::filesystem::path(Utf8ToWideLocal(relativePath));
    std::error_code ec;
    std::filesystem::create_directories(target.parent_path(), ec);
    std::ofstream out(target, std::ios::binary | std::ios::trunc);
    out.write(contents.data(), static_cast<std::streamsize>(contents.size()));
}

} // namespace GkmLocalization::FakeIl2Cpp
