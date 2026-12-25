#pragma once

/**
 * @file fake_il2cpp_runtime.hpp
 * @brief Reusable offline Fake-IL2CPP runtime, FakeHost, and RAII fixture for L2 hook tests.
 *
 * Key Mechanisms:
 * - Complete Il2CppApi Mock: Implements all exports bound in src/shell/il2cpp_api.hpp in memory
 *   with pointer-stable metadata records and thread-safe allocation tracking.
 * - Real Managed Memory Layouts: Allocates Il2CppObject, Il2CppString (UTF-16), Il2CppArray,
 *   List<T> backing buffers, and boxed value types compatible with il2cpp_managed.hpp helpers.
 * - Lifetime Simulation: Supports strong/weak GCHandles (uintptr_t), weak collection simulation,
 *   and Unity native object alive/destroyed state.
 * - FakeHost: Captures logs, notifications, toasts, and confirms, and performs target-address
 *   deduplication in registerHook returning GKM_PLUGIN_DUPLICATE on collisions.
 */

#include <gkm_plugin/abi.h>
#include "shell/il2cpp/api.hpp"
#include "shell/il2cpp/types.hpp"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace GkmLocalization::FakeIl2Cpp {

inline constexpr size_t kAutoOffset = static_cast<size_t>(-1);

// Standard ECMA-335 attribute flags commonly checked by IL2CPP consumers.
inline constexpr int kFieldAttributeStatic = 0x0010;
inline constexpr uint32_t kMethodAttributeStatic = 0x0010u;
inline constexpr uint32_t kMethodAttributeVirtual = 0x0040u;

using InvokeHandler = std::function<Il2Cpp::Il2CppObject*(
    Il2Cpp::Il2CppObject* self,
    void** params,
    Il2Cpp::Il2CppException** exc,
    const Il2Cpp::MethodInfo* method
)>;

using ClassInitHandler = std::function<void(Il2Cpp::Il2CppClass* klass)>;

struct FieldSpec {
    std::string name;
    std::string typeName = "System.Object";
    size_t offset = kAutoOffset;
    size_t size = 0;
    int flags = 0;
    bool isStatic = false;
};

struct MethodSpec {
    std::string name;
    std::string returnType = "System.Void";
    std::vector<std::string> paramTypes;
    std::vector<std::string> paramNames;
    void* methodPointer = nullptr;
    void* virtualMethodPointer = nullptr;
    uint32_t flags = 0;
    uint32_t iflags = 0;
    bool isStatic = false;
    bool isGeneric = false;
    InvokeHandler invokeHandler;
};

class FakeRuntime {
public:
    FakeRuntime();
    ~FakeRuntime();

    FakeRuntime(const FakeRuntime&) = delete;
    FakeRuntime& operator=(const FakeRuntime&) = delete;
    FakeRuntime(FakeRuntime&&) = delete;
    FakeRuntime& operator=(FakeRuntime&&) = delete;

    // Installs this runtime's table into GkmLocalization::Il2Cpp via SetApiTableForTest.
    void Install();
    // Clears the installed table if this runtime is currently active.
    void Uninstall();

    [[nodiscard]] const Il2Cpp::Il2CppApi& GetApiTable() const noexcept;

    // ---- Assemblies, Images, Classes, Types ----
    const Il2Cpp::Il2CppImage* AddAssembly(std::string_view assemblyName);
    [[nodiscard]] const Il2Cpp::Il2CppImage* FindImage(std::string_view assemblyName) const;

    Il2Cpp::Il2CppClass* AddClass(
        std::string_view assemblyName,
        std::string_view namespaze,
        std::string_view className,
        Il2Cpp::Il2CppClass* parent = nullptr
    );
    Il2Cpp::Il2CppClass* AddValueType(
        std::string_view assemblyName,
        std::string_view namespaze,
        std::string_view className,
        int32_t valueSize,
        uint32_t alignment = 0
    );
    Il2Cpp::Il2CppClass* AddEnum(
        std::string_view assemblyName,
        std::string_view namespaze,
        std::string_view className,
        int32_t valueSize = static_cast<int32_t>(sizeof(int32_t))
    );

    [[nodiscard]] Il2Cpp::Il2CppClass* FindClass(
        std::string_view assemblyName,
        std::string_view namespaze,
        std::string_view className
    ) const;

    void SetClassParent(Il2Cpp::Il2CppClass* klass, Il2Cpp::Il2CppClass* parent);
    void AddNestedClass(Il2Cpp::Il2CppClass* declaringClass, Il2Cpp::Il2CppClass* nestedClass);
    void AddInterface(Il2Cpp::Il2CppClass* klass, Il2Cpp::Il2CppClass* iface);
    void SetClassValueType(
        Il2Cpp::Il2CppClass* klass,
        bool isValueType,
        int32_t valueSize = 0,
        uint32_t alignment = 0
    );
    void SetClassEnum(Il2Cpp::Il2CppClass* klass, bool isEnum);
    void SetClassElementSize(Il2Cpp::Il2CppClass* klass, int32_t elementSize);
    void SetClassInitHandler(Il2Cpp::Il2CppClass* klass, ClassInitHandler handler);
    [[nodiscard]] uint32_t GetClassInitCount(Il2Cpp::Il2CppClass* klass) const;

    const Il2Cpp::Il2CppType* GetOrCreateType(
        std::string_view typeName,
        Il2Cpp::Il2CppClass* klass = nullptr
    );
    Il2Cpp::Il2CppObject* GetOrCreateSystemTypeObject(Il2Cpp::Il2CppClass* klass);

    // Pre-populated core classes in mscorlib.dll.
    [[nodiscard]] Il2Cpp::Il2CppClass* ObjectClass() const noexcept;
    [[nodiscard]] Il2Cpp::Il2CppClass* StringClass() const noexcept;
    [[nodiscard]] Il2Cpp::Il2CppClass* ArrayClass() const noexcept;
    [[nodiscard]] Il2Cpp::Il2CppClass* TypeClass() const noexcept;
    [[nodiscard]] Il2Cpp::Il2CppClass* Int32Class() const noexcept;
    [[nodiscard]] Il2Cpp::Il2CppClass* SingleClass() const noexcept;
    [[nodiscard]] Il2Cpp::Il2CppClass* BooleanClass() const noexcept;

    // ---- Fields & Methods ----
    Il2Cpp::FieldInfo* AddField(Il2Cpp::Il2CppClass* klass, const FieldSpec& spec);
    Il2Cpp::FieldInfo* AddField(
        Il2Cpp::Il2CppClass* klass,
        std::string_view name,
        std::string_view typeName = "System.Object",
        size_t offset = kAutoOffset,
        size_t size = 0,
        int flags = 0
    );
    Il2Cpp::FieldInfo* AddStaticField(
        Il2Cpp::Il2CppClass* klass,
        std::string_view name,
        std::string_view typeName = "System.Object",
        size_t size = 0,
        int flags = 0
    );

    const Il2Cpp::MethodInfo* AddMethod(Il2Cpp::Il2CppClass* klass, const MethodSpec& spec);
    void SetMethodPointer(const Il2Cpp::MethodInfo* method, void* pointer);
    void SetMethodVirtualPointer(const Il2Cpp::MethodInfo* method, void* pointer);
    void SetMethodInvokeHandler(const Il2Cpp::MethodInfo* method, InvokeHandler handler);
    void SetMethodFlags(const Il2Cpp::MethodInfo* method, uint32_t flags, uint32_t iflags = 0);
    void SetMethodGeneric(const Il2Cpp::MethodInfo* method, bool isGeneric);

    void RegisterIcall(std::string_view name, Il2Cpp::Il2CppMethodPointer fn);

    // ---- Managed Heap, Strings, Arrays, Lists, Boxing ----
    Il2Cpp::Il2CppObject* NewObject(Il2Cpp::Il2CppClass* klass);
    Il2Cpp::Il2CppString* NewString(std::string_view utf8);
    Il2Cpp::Il2CppString* NewStringUtf16(std::u16string_view utf16);
    [[nodiscard]] std::string ReadStringUtf8(const Il2Cpp::Il2CppString* str) const;

    Il2Cpp::Il2CppArray* NewArray(Il2Cpp::Il2CppClass* elementClass, size_t length);

    template <typename T>
    Il2Cpp::Il2CppArray* NewArrayFrom(Il2Cpp::Il2CppClass* elementClass, std::span<const T> values) {
        static_assert(std::is_trivially_copyable_v<T>);
        Il2Cpp::Il2CppArray* array = NewArray(elementClass, values.size());
        if (array && !values.empty()) {
            std::memcpy(array->vector, values.data(), values.size() * sizeof(T));
        }
        return array;
    }

    // Creates a List<T> instance with _items (0x10) and _size (0x18), registering fields if absent.
    template <typename T>
    Il2Cpp::Il2CppObject* NewList(
        Il2Cpp::Il2CppClass* listClass,
        Il2Cpp::Il2CppClass* elementClass,
        std::span<const T> values
    ) {
        static_assert(std::is_trivially_copyable_v<T>);
        EnsureListFields(listClass);
        Il2Cpp::Il2CppObject* listObj = NewObject(listClass);
        if (!listObj) {
            return nullptr;
        }
        Il2Cpp::Il2CppArray* backing = NewArrayFrom<T>(elementClass, values);
        const auto count = static_cast<int32_t>(values.size());
        WriteField<Il2Cpp::Il2CppArray*>(listObj, "_items", backing);
        WriteField<int32_t>(listObj, "_size", count);
        return listObj;
    }

    Il2Cpp::Il2CppObject* BoxRaw(Il2Cpp::Il2CppClass* valueClass, const void* data);

    template <typename T>
    Il2Cpp::Il2CppObject* BoxValue(Il2Cpp::Il2CppClass* valueClass, const T& value) {
        static_assert(std::is_trivially_copyable_v<T>);
        return BoxRaw(valueClass, &value);
    }

    template <typename T>
    [[nodiscard]] T UnboxValue(Il2Cpp::Il2CppObject* boxedObj) const {
        static_assert(std::is_trivially_copyable_v<T>);
        T out{};
        if (boxedObj) {
            const auto* payload = reinterpret_cast<const uint8_t*>(boxedObj) + sizeof(Il2Cpp::Il2CppObject);
            std::memcpy(&out, payload, sizeof(T));
        }
        return out;
    }

    // ---- Field Read / Write Helpers ----
    bool GetFieldValueRaw(
        Il2Cpp::Il2CppObject* obj,
        Il2Cpp::FieldInfo* field,
        void* outValue,
        size_t maxBytes = 0
    ) const;
    bool SetFieldValueRaw(
        Il2Cpp::Il2CppObject* obj,
        Il2Cpp::FieldInfo* field,
        const void* value,
        size_t maxBytes = 0
    );
    bool GetStaticFieldValueRaw(
        Il2Cpp::FieldInfo* field,
        void* outValue,
        size_t maxBytes = 0
    ) const;
    bool SetStaticFieldValueRaw(
        Il2Cpp::FieldInfo* field,
        const void* value,
        size_t maxBytes = 0
    );

    template <typename T>
    [[nodiscard]] T ReadField(Il2Cpp::Il2CppObject* obj, std::string_view fieldName) const {
        static_assert(std::is_trivially_copyable_v<T>);
        T out{};
        if (!obj || !obj->klass) {
            return out;
        }
        Il2Cpp::FieldInfo* field = FindFieldOnClass(obj->klass, fieldName);
        if (field) {
            GetFieldValueRaw(obj, field, &out, sizeof(T));
        }
        return out;
    }

    template <typename T>
    bool WriteField(Il2Cpp::Il2CppObject* obj, std::string_view fieldName, const T& value) {
        static_assert(std::is_trivially_copyable_v<T>);
        if (!obj || !obj->klass) {
            return false;
        }
        Il2Cpp::FieldInfo* field = FindFieldOnClass(obj->klass, fieldName);
        if (!field) {
            return false;
        }
        return SetFieldValueRaw(obj, field, &value, sizeof(T));
    }

    template <typename T>
    [[nodiscard]] T ReadStaticField(Il2Cpp::Il2CppClass* klass, std::string_view fieldName) const {
        static_assert(std::is_trivially_copyable_v<T>);
        T out{};
        Il2Cpp::FieldInfo* field = FindFieldOnClass(klass, fieldName);
        if (field) {
            GetStaticFieldValueRaw(field, &out, sizeof(T));
        }
        return out;
    }

    template <typename T>
    bool WriteStaticField(Il2Cpp::Il2CppClass* klass, std::string_view fieldName, const T& value) {
        static_assert(std::is_trivially_copyable_v<T>);
        Il2Cpp::FieldInfo* field = FindFieldOnClass(klass, fieldName);
        if (!field) {
            return false;
        }
        return SetStaticFieldValueRaw(field, &value, sizeof(T));
    }

    // ---- GC Handles & Native Lifetime Simulation ----
    // Clears weak handles (leaving strong handles intact).
    void SimulateCollectWeak(bool includeTrackResurrection = true);
    // Clears only weak handles targeting the specified object.
    void SimulateCollectWeakForObject(Il2Cpp::Il2CppObject* target);

    // Marks a managed wrapper's underlying Unity native object alive or destroyed.
    // Also updates m_CachedPtr if that field is registered on the object's class.
    void SetNativeAlive(Il2Cpp::Il2CppObject* obj, bool alive);
    [[nodiscard]] bool IsNativeAlive(Il2Cpp::Il2CppObject* obj) const;

    // ---- Diagnostics ----
    [[nodiscard]] size_t GetLiveHandleCount() const;
    [[nodiscard]] size_t GetFreedHandleCount() const;
    [[nodiscard]] size_t GetWriteBarrierCount() const;
    [[nodiscard]] size_t GetFreeCallCount() const;
    [[nodiscard]] size_t GetOutstandingTypeNameAllocs() const;

    struct Impl;

private:
    Il2Cpp::FieldInfo* FindFieldOnClass(Il2Cpp::Il2CppClass* klass, std::string_view fieldName) const;
    void EnsureListFields(Il2Cpp::Il2CppClass* listClass);

    std::unique_ptr<Impl> impl_;
};

class FakeHost {
public:
    struct LogEntry {
        GkmPluginLogLevel level = GKM_PLUGIN_LOG_INFO;
        std::string message;
    };

    struct NotifyEntry {
        std::string title;
        std::string message;
        std::string okText;
        std::string warning;
    };

    struct ToastEntry {
        std::string tag;
        std::string message;
        GkmPluginTone tone = GKM_PLUGIN_TONE_NEUTRAL;
        uint32_t durationMs = 0;
    };

    struct ConfirmEntry {
        std::string title;
        std::string message;
        std::string warning;
        std::string okText;
        std::string cancelText;
        GkmPluginCallback onConfirm = nullptr;
        GkmPluginCallback onDismiss = nullptr;
        void* userData = nullptr;
        bool resolved = false;
    };

    struct HookRecord {
        std::string name;
        void* target = nullptr;
        void* detour = nullptr;
        void** originalOut = nullptr;
    };

    FakeHost();
    ~FakeHost();

    FakeHost(const FakeHost&) = delete;
    FakeHost& operator=(const FakeHost&) = delete;

    [[nodiscard]] GkmPluginHost GetHost() noexcept;

    // ---- Logs ----
    [[nodiscard]] std::vector<LogEntry> GetLogs() const;
    [[nodiscard]] std::vector<LogEntry> FilterLogs(
        std::optional<GkmPluginLogLevel> level,
        std::string_view substring = {}
    ) const;
    [[nodiscard]] bool HasLogContaining(
        std::string_view substring,
        std::optional<GkmPluginLogLevel> level = std::nullopt
    ) const;
    void ClearLogs();

    // ---- UI Events ----
    [[nodiscard]] std::vector<NotifyEntry> GetNotifications() const;
    [[nodiscard]] std::vector<ToastEntry> GetToasts() const;
    [[nodiscard]] std::vector<ConfirmEntry> GetConfirms() const;
    bool TriggerConfirm(size_t index);
    bool TriggerDismiss(size_t index);
    bool TriggerLastConfirm();
    bool TriggerLastDismiss();
    void ClearUiEvents();

    // ---- Hook Registry ----
    [[nodiscard]] std::vector<HookRecord> GetHooks() const;
    [[nodiscard]] std::optional<HookRecord> FindHookByName(std::string_view name) const;
    [[nodiscard]] std::optional<HookRecord> FindHookByTarget(void* target) const;
    [[nodiscard]] bool HasHook(std::string_view name) const;
    [[nodiscard]] size_t GetDuplicateHookCount() const;
    void ClearHooks();

    template <typename FnPtr>
    [[nodiscard]] FnPtr GetDetour(std::string_view name) const {
        const auto rec = FindHookByName(name);
        if (!rec) {
            return nullptr;
        }
        return reinterpret_cast<FnPtr>(rec->detour);
    }

    struct Impl;

private:
    std::unique_ptr<Impl> impl_;
};

class FakeIl2CppFixture {
public:
    explicit FakeIl2CppFixture(std::string_view tempSubdirName = "fake_il2cpp_test");
    ~FakeIl2CppFixture();

    FakeIl2CppFixture(const FakeIl2CppFixture&) = delete;
    FakeIl2CppFixture& operator=(const FakeIl2CppFixture&) = delete;

    [[nodiscard]] FakeRuntime& Il2Cpp() noexcept { return runtime_; }
    [[nodiscard]] const FakeRuntime& Il2Cpp() const noexcept { return runtime_; }

    [[nodiscard]] FakeHost& Host() noexcept { return host_; }
    [[nodiscard]] const FakeHost& Host() const noexcept { return host_; }

    [[nodiscard]] const std::filesystem::path& TempDir() const noexcept { return tempDir_; }
    [[nodiscard]] const std::filesystem::path& LocalFilesDir() const noexcept { return localFilesDir_; }

    void WriteFile(std::string_view relativePath, std::string_view contents) const;
    void WriteLocalFile(std::string_view relativePath, std::string_view contents) const;

private:
    FakeRuntime runtime_;
    FakeHost host_;
    std::filesystem::path tempDir_;
    std::filesystem::path localFilesDir_;
};

} // namespace GkmLocalization::FakeIl2Cpp
