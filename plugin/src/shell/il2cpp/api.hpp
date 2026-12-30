#pragma once

#include "shell/il2cpp/types.hpp"

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace GkmLocalization::Il2Cpp {

struct Il2CppApi {
    Il2CppDomain* (*domain_get)() = nullptr;
    const Il2CppAssembly** (*domain_get_assemblies)(const Il2CppDomain* domain, size_t* size) = nullptr;
    const Il2CppAssembly* (*domain_assembly_open)(Il2CppDomain* domain, const char* name) = nullptr;
    const Il2CppImage* (*assembly_get_image)(const Il2CppAssembly* assembly) = nullptr;
    const char* (*image_get_name)(const Il2CppImage* image) = nullptr;
    size_t (*image_get_class_count)(const Il2CppImage* image) = nullptr;
    const Il2CppClass* (*image_get_class)(const Il2CppImage* image, size_t index) = nullptr;

    Il2CppClass* (*class_from_name)(const Il2CppImage* image, const char* namespaze, const char* name) = nullptr;
    Il2CppClass* (*class_from_type)(const Il2CppType* type) = nullptr;
    Il2CppClass* (*class_from_system_type)(Il2CppObject* type) = nullptr;
    const Il2CppImage* (*class_get_image)(Il2CppClass* klass) = nullptr;
    const char* (*class_get_name)(Il2CppClass* klass) = nullptr;
    const char* (*class_get_namespace)(Il2CppClass* klass) = nullptr;
    Il2CppClass* (*class_get_parent)(Il2CppClass* klass) = nullptr;
    Il2CppClass* (*class_get_nested_types)(Il2CppClass* klass, void** iter) = nullptr;
    Il2CppClass* (*class_get_interfaces)(Il2CppClass* klass, void** iter) = nullptr;
    bool (*class_is_valuetype)(const Il2CppClass* klass) = nullptr;
    bool (*class_is_enum)(const Il2CppClass* klass) = nullptr;
    bool (*class_is_assignable_from)(Il2CppClass* klass, Il2CppClass* oklass) = nullptr;
    int32_t (*class_value_size)(Il2CppClass* klass, uint32_t* align) = nullptr;
    void (*class_for_each)(void (*klassReportFunc)(Il2CppClass* klass, void* userData), void* userData) = nullptr;
    const Il2CppType* (*class_get_type)(Il2CppClass* klass) = nullptr;

    const MethodInfo* (*class_get_methods)(Il2CppClass* klass, void** iter) = nullptr;
    const MethodInfo* (*class_get_method_from_name)(Il2CppClass* klass, const char* name, int argsCount) = nullptr;
    FieldInfo* (*class_get_fields)(Il2CppClass* klass, void** iter) = nullptr;
    FieldInfo* (*class_get_field_from_name)(Il2CppClass* klass, const char* name) = nullptr;

    const char* (*field_get_name)(FieldInfo* field) = nullptr;
    const Il2CppType* (*field_get_type)(FieldInfo* field) = nullptr;
    int (*field_get_flags)(FieldInfo* field) = nullptr;
    size_t (*field_get_offset)(FieldInfo* field) = nullptr;
    void (*field_get_value)(Il2CppObject* obj, FieldInfo* field, void* value) = nullptr;
    void (*field_set_value)(Il2CppObject* obj, FieldInfo* field, void* value) = nullptr;
    void (*field_static_get_value)(FieldInfo* field, void* value) = nullptr;
    void (*field_static_set_value)(FieldInfo* field, void* value) = nullptr;

    const char* (*method_get_name)(const MethodInfo* method) = nullptr;
    Il2CppClass* (*method_get_class)(const MethodInfo* method) = nullptr;
    uint32_t (*method_get_param_count)(const MethodInfo* method) = nullptr;
    const Il2CppType* (*method_get_param)(const MethodInfo* method, uint32_t index) = nullptr;
    const char* (*method_get_param_name)(const MethodInfo* method, uint32_t index) = nullptr;
    const Il2CppType* (*method_get_return_type)(const MethodInfo* method) = nullptr;
    uint32_t (*method_get_flags)(const MethodInfo* method, uint32_t* iflags) = nullptr;
    bool (*method_is_generic)(const MethodInfo* method) = nullptr;

    char* (*type_get_name)(const Il2CppType* type) = nullptr;
    Il2CppObject* (*type_get_object)(const Il2CppType* type) = nullptr;

    Il2CppString* (*string_new)(const char* str) = nullptr;
    Il2CppString* (*string_new_len)(const char* str, uint32_t length) = nullptr;
    Il2CppString* (*string_new_utf16)(const Il2CppChar* text, int32_t len) = nullptr;
    Il2CppChar* (*string_chars)(Il2CppString* str) = nullptr;
    int32_t (*string_length)(Il2CppString* str) = nullptr;

    Il2CppObject* (*object_new)(const Il2CppClass* klass) = nullptr;
    Il2CppClass* (*object_get_class)(Il2CppObject* obj) = nullptr;
    const MethodInfo* (*object_get_virtual_method)(Il2CppObject* obj, const MethodInfo* method) = nullptr;
    void* (*object_unbox)(Il2CppObject* obj) = nullptr;
    Il2CppObject* (*value_box)(Il2CppClass* klass, void* data) = nullptr;

    Il2CppClass* (*array_class_get)(Il2CppClass* elementClass, uint32_t rank) = nullptr;
    Il2CppArray* (*array_new)(Il2CppClass* elementTypeInfo, uintptr_t length) = nullptr;
    uint32_t (*array_length)(Il2CppArray* array) = nullptr;
    int (*array_element_size)(const Il2CppClass* arrayClass) = nullptr;

    Il2CppObject* (*runtime_invoke)(
        const MethodInfo* method,
        void* obj,
        void** params,
        Il2CppException** exc
    ) = nullptr;
    void (*runtime_class_init)(Il2CppClass* klass) = nullptr;
    Il2CppMethodPointer (*resolve_icall)(const char* name) = nullptr;

    Il2CppThread* (*thread_attach)(Il2CppDomain* domain) = nullptr;
    void (*thread_detach)(Il2CppThread* thread) = nullptr;

    // Explicitly bound to "il2cpp_free".
    void (*free_mem)(void* ptr) = nullptr;

    // Unity 6 GC handles are pointer-sized (Il2CppGcHandle == uintptr_t).
    Il2CppGcHandle (*gchandle_new)(Il2CppObject* obj, bool pinned) = nullptr;
    Il2CppGcHandle (*gchandle_new_weakref)(Il2CppObject* obj, bool trackResurrection) = nullptr;
    void (*gchandle_free)(Il2CppGcHandle gchandle) = nullptr;
    Il2CppObject* (*gchandle_get_target)(Il2CppGcHandle gchandle) = nullptr;
    void (*gc_wbarrier_set_field)(Il2CppObject* obj, void** targetAddress, void* value) = nullptr;
};

[[nodiscard]] bool BindFromModule(HMODULE module);
void SetApiTableForTest(const Il2CppApi* apiTable);
void ResetImageCache();

[[nodiscard]] bool IsReady() noexcept;
[[nodiscard]] const Il2CppApi& GetApi() noexcept;

[[nodiscard]] const Il2CppImage* FindImage(std::string_view assemblyName);
[[nodiscard]] Il2CppClass* FindClass(
    std::string_view assemblyName,
    std::string_view namespaze,
    std::string_view className
);

// Supports wildcard "*" entries in argTypes and warns whenever multiple overloads match.
[[nodiscard]] const MethodInfo* FindMethod(
    Il2CppClass* klass,
    std::string_view methodName,
    int argCount,
    std::span<const char* const> argTypes = {}
);

[[nodiscard]] const MethodInfo* FindMethod(
    std::string_view assemblyName,
    std::string_view namespaze,
    std::string_view className,
    std::string_view methodName,
    int argCount,
    std::span<const char* const> argTypes = {}
);

[[nodiscard]] FieldInfo* FindField(Il2CppClass* klass, std::string_view fieldName);
[[nodiscard]] size_t FieldOffset(Il2CppClass* klass, std::string_view fieldName);

[[nodiscard]] inline void* MethodPointer(const MethodInfo* method) noexcept {
    return method ? reinterpret_cast<void*>(method->methodPointer) : nullptr;
}

} // namespace GkmLocalization::Il2Cpp
