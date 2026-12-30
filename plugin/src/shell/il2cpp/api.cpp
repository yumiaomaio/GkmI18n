/**
 * @file api.cpp
 * @brief Injectable IL2CPP runtime export table and metadata lookup helpers.
 *
 * Key Mechanisms:
 * - Injectable Dispatch: Supports both BindFromModule(GameAssembly.dll) and SetApiTableForTest().
 * - Image Caching: Caches assembly-to-image resolution and clears it via ResetImageCache().
 * - Ambiguity Detection: Logs warnings when multiple method overloads match, even with argTypes.
 */

#include "shell/il2cpp/api.hpp"

#include "shell/host/runtime.hpp"
#include "shell/host/text_util.hpp"

#include <mutex>
#include <string>
#include <unordered_map>

namespace GkmLocalization::Il2Cpp {
namespace {

Il2CppApi activeApi{};
std::atomic<bool> apiReady{false};

std::mutex cacheMutex;
std::unordered_map<std::string, const Il2CppImage*, TextUtil::TransparentStringHash, TextUtil::TransparentStringEqual>
    imageCache;

template <typename FnPtr>
bool ResolveSymbol(HMODULE module, const char* symbolName, FnPtr& outPtr) {
    const FARPROC proc = GetProcAddress(module, symbolName);
    outPtr = reinterpret_cast<FnPtr>(proc);
    if (!outPtr) {
        Runtime::Log(GKM_PLUGIN_LOG_ERROR, "Missing IL2CPP export: {}", symbolName);
        return false;
    }
    return true;
}

template <typename FnPtr>
void ResolveOptionalSymbol(HMODULE module, const char* symbolName, FnPtr& outPtr) {
    outPtr = reinterpret_cast<FnPtr>(GetProcAddress(module, symbolName));
}

bool ValidateRequiredSymbols(const Il2CppApi& api) {
    return api.domain_get != nullptr
        && api.domain_get_assemblies != nullptr
        && api.assembly_get_image != nullptr
        && api.image_get_name != nullptr
        && api.class_from_name != nullptr
        && api.class_get_methods != nullptr
        && api.class_get_field_from_name != nullptr
        && api.field_get_offset != nullptr
        && api.method_get_name != nullptr
        && api.method_get_param_count != nullptr
        && api.method_get_param != nullptr
        && api.type_get_name != nullptr
        && api.free_mem != nullptr;
}

std::string StripDllExtension(std::string_view name) {
    if (name.size() > 4 && TextUtil::EqualsIgnoreCaseAscii(name.substr(name.size() - 4), ".dll")) {
        return std::string(name.substr(0, name.size() - 4));
    }
    return std::string(name);
}

bool ParamTypeMatches(const Il2CppType* paramType, std::string_view expectedType) {
    if (expectedType.empty() || expectedType == "*") {
        return true;
    }
    if (!paramType || !activeApi.type_get_name) {
        return false;
    }
    char* rawTypeName = activeApi.type_get_name(paramType);
    if (!rawTypeName) {
        return false;
    }
    const std::string_view actual(rawTypeName);
    bool matches = false;
    const bool leadWild = expectedType.front() == '*';
    const bool trailWild = expectedType.size() > 1 && expectedType.back() == '*';
    if (leadWild && trailWild) {
        matches = actual.find(expectedType.substr(1, expectedType.size() - 2)) != std::string_view::npos;
    } else if (leadWild) {
        matches = actual.ends_with(expectedType.substr(1));
    } else if (trailWild) {
        matches = actual.starts_with(expectedType.substr(0, expectedType.size() - 1));
    } else {
        matches = (actual == expectedType);
    }
    if (activeApi.free_mem) {
        activeApi.free_mem(rawTypeName);
    }
    return matches;
}

std::string DescribeClass(Il2CppClass* klass) {
    if (!klass) {
        return "<null>";
    }
    const char* ns = activeApi.class_get_namespace ? activeApi.class_get_namespace(klass) : "";
    const char* name = activeApi.class_get_name ? activeApi.class_get_name(klass) : "<unknown>";
    if (ns && ns[0] != '\0') {
        return std::string(ns) + "." + name;
    }
    return name ? std::string(name) : "<unknown>";
}

} // namespace

bool BindFromModule(HMODULE module) {
    ResetImageCache();
    if (!module) {
        activeApi = {};
        apiReady.store(false, std::memory_order_release);
        Runtime::LogRaw(GKM_PLUGIN_LOG_ERROR, "BindFromModule called with null module handle.");
        return false;
    }

    Il2CppApi table{};
    bool ok = true;
    ok &= ResolveSymbol(module, "il2cpp_domain_get", table.domain_get);
    ok &= ResolveSymbol(module, "il2cpp_domain_get_assemblies", table.domain_get_assemblies);
    ResolveOptionalSymbol(module, "il2cpp_domain_assembly_open", table.domain_assembly_open);
    ok &= ResolveSymbol(module, "il2cpp_assembly_get_image", table.assembly_get_image);
    ok &= ResolveSymbol(module, "il2cpp_image_get_name", table.image_get_name);
    ResolveOptionalSymbol(module, "il2cpp_image_get_class_count", table.image_get_class_count);
    ResolveOptionalSymbol(module, "il2cpp_image_get_class", table.image_get_class);

    ok &= ResolveSymbol(module, "il2cpp_class_from_name", table.class_from_name);
    ResolveOptionalSymbol(module, "il2cpp_class_from_type", table.class_from_type);
    ResolveOptionalSymbol(module, "il2cpp_class_from_system_type", table.class_from_system_type);
    ResolveOptionalSymbol(module, "il2cpp_class_get_image", table.class_get_image);
    ResolveOptionalSymbol(module, "il2cpp_class_get_name", table.class_get_name);
    ResolveOptionalSymbol(module, "il2cpp_class_get_namespace", table.class_get_namespace);
    ResolveOptionalSymbol(module, "il2cpp_class_get_parent", table.class_get_parent);
    ResolveOptionalSymbol(module, "il2cpp_class_get_nested_types", table.class_get_nested_types);
    ResolveOptionalSymbol(module, "il2cpp_class_get_interfaces", table.class_get_interfaces);
    ResolveOptionalSymbol(module, "il2cpp_class_is_valuetype", table.class_is_valuetype);
    ResolveOptionalSymbol(module, "il2cpp_class_is_enum", table.class_is_enum);
    ResolveOptionalSymbol(module, "il2cpp_class_is_assignable_from", table.class_is_assignable_from);
    ResolveOptionalSymbol(module, "il2cpp_class_value_size", table.class_value_size);
    ResolveOptionalSymbol(module, "il2cpp_class_for_each", table.class_for_each);
    ResolveOptionalSymbol(module, "il2cpp_class_get_type", table.class_get_type);

    ok &= ResolveSymbol(module, "il2cpp_class_get_methods", table.class_get_methods);
    ResolveOptionalSymbol(module, "il2cpp_class_get_method_from_name", table.class_get_method_from_name);
    ResolveOptionalSymbol(module, "il2cpp_class_get_fields", table.class_get_fields);
    ok &= ResolveSymbol(module, "il2cpp_class_get_field_from_name", table.class_get_field_from_name);

    ResolveOptionalSymbol(module, "il2cpp_field_get_name", table.field_get_name);
    ResolveOptionalSymbol(module, "il2cpp_field_get_type", table.field_get_type);
    ResolveOptionalSymbol(module, "il2cpp_field_get_flags", table.field_get_flags);
    ok &= ResolveSymbol(module, "il2cpp_field_get_offset", table.field_get_offset);
    ResolveOptionalSymbol(module, "il2cpp_field_get_value", table.field_get_value);
    ResolveOptionalSymbol(module, "il2cpp_field_set_value", table.field_set_value);
    ResolveOptionalSymbol(module, "il2cpp_field_static_get_value", table.field_static_get_value);
    ResolveOptionalSymbol(module, "il2cpp_field_static_set_value", table.field_static_set_value);

    ok &= ResolveSymbol(module, "il2cpp_method_get_name", table.method_get_name);
    ResolveOptionalSymbol(module, "il2cpp_method_get_class", table.method_get_class);
    ok &= ResolveSymbol(module, "il2cpp_method_get_param_count", table.method_get_param_count);
    ok &= ResolveSymbol(module, "il2cpp_method_get_param", table.method_get_param);
    ResolveOptionalSymbol(module, "il2cpp_method_get_param_name", table.method_get_param_name);
    ResolveOptionalSymbol(module, "il2cpp_method_get_return_type", table.method_get_return_type);
    ResolveOptionalSymbol(module, "il2cpp_method_get_flags", table.method_get_flags);
    ResolveOptionalSymbol(module, "il2cpp_method_is_generic", table.method_is_generic);

    ok &= ResolveSymbol(module, "il2cpp_type_get_name", table.type_get_name);
    ResolveOptionalSymbol(module, "il2cpp_type_get_object", table.type_get_object);

    ResolveOptionalSymbol(module, "il2cpp_string_new", table.string_new);
    ResolveOptionalSymbol(module, "il2cpp_string_new_len", table.string_new_len);
    ResolveOptionalSymbol(module, "il2cpp_string_new_utf16", table.string_new_utf16);
    ResolveOptionalSymbol(module, "il2cpp_string_chars", table.string_chars);
    ResolveOptionalSymbol(module, "il2cpp_string_length", table.string_length);

    ResolveOptionalSymbol(module, "il2cpp_object_new", table.object_new);
    ResolveOptionalSymbol(module, "il2cpp_object_get_class", table.object_get_class);
    ResolveOptionalSymbol(module, "il2cpp_object_get_virtual_method", table.object_get_virtual_method);
    ResolveOptionalSymbol(module, "il2cpp_object_unbox", table.object_unbox);
    ResolveOptionalSymbol(module, "il2cpp_value_box", table.value_box);

    ResolveOptionalSymbol(module, "il2cpp_array_class_get", table.array_class_get);
    ResolveOptionalSymbol(module, "il2cpp_array_new", table.array_new);
    ResolveOptionalSymbol(module, "il2cpp_array_length", table.array_length);
    ResolveOptionalSymbol(module, "il2cpp_array_element_size", table.array_element_size);

    ResolveOptionalSymbol(module, "il2cpp_runtime_invoke", table.runtime_invoke);
    ResolveOptionalSymbol(module, "il2cpp_runtime_class_init", table.runtime_class_init);
    ResolveOptionalSymbol(module, "il2cpp_resolve_icall", table.resolve_icall);

    ResolveOptionalSymbol(module, "il2cpp_thread_attach", table.thread_attach);
    ResolveOptionalSymbol(module, "il2cpp_thread_detach", table.thread_detach);

    ok &= ResolveSymbol(module, "il2cpp_free", table.free_mem);

    ResolveOptionalSymbol(module, "il2cpp_gchandle_new", table.gchandle_new);
    ResolveOptionalSymbol(module, "il2cpp_gchandle_new_weakref", table.gchandle_new_weakref);
    ResolveOptionalSymbol(module, "il2cpp_gchandle_free", table.gchandle_free);
    ResolveOptionalSymbol(module, "il2cpp_gchandle_get_target", table.gchandle_get_target);
    ResolveOptionalSymbol(module, "il2cpp_gc_wbarrier_set_field", table.gc_wbarrier_set_field);

    if (!ok) {
        activeApi = {};
        apiReady.store(false, std::memory_order_release);
        return false;
    }

    activeApi = table;
    apiReady.store(true, std::memory_order_release);
    return true;
}

void SetApiTableForTest(const Il2CppApi* apiTable) {
    ResetImageCache();
    if (!apiTable) {
        activeApi = {};
        apiReady.store(false, std::memory_order_release);
        return;
    }
    activeApi = *apiTable;
    apiReady.store(ValidateRequiredSymbols(activeApi), std::memory_order_release);
}

void ResetImageCache() {
    std::scoped_lock lock(cacheMutex);
    imageCache.clear();
}

bool IsReady() noexcept {
    return apiReady.load(std::memory_order_acquire);
}

const Il2CppApi& GetApi() noexcept {
    return activeApi;
}

const Il2CppImage* FindImage(std::string_view assemblyName) {
    if (!IsReady() || assemblyName.empty()) {
        return nullptr;
    }

    const std::string normalizedKey = TextUtil::AsciiToLower(StripDllExtension(assemblyName));
    {
        std::scoped_lock lock(cacheMutex);
        if (const auto it = imageCache.find(normalizedKey); it != imageCache.end()) {
            return it->second;
        }
    }

    Il2CppDomain* domain = activeApi.domain_get();
    if (!domain) {
        return nullptr;
    }

    size_t count = 0;
    const Il2CppAssembly** assemblies = activeApi.domain_get_assemblies(domain, &count);
    if (!assemblies || count == 0) {
        return nullptr;
    }

    const Il2CppImage* matched = nullptr;
    for (size_t i = 0; i < count; ++i) {
        const Il2CppAssembly* assembly = assemblies[i];
        if (!assembly) {
            continue;
        }
        const Il2CppImage* image = activeApi.assembly_get_image(assembly);
        if (!image) {
            continue;
        }
        const char* rawName = activeApi.image_get_name(image);
        if (!rawName) {
            continue;
        }
        const std::string candidateKey = TextUtil::AsciiToLower(StripDllExtension(rawName));
        if (candidateKey == normalizedKey) {
            matched = image;
            break;
        }
    }

    if (matched) {
        std::scoped_lock lock(cacheMutex);
        imageCache.emplace(normalizedKey, matched);
    }
    return matched;
}

Il2CppClass* FindClass(
    std::string_view assemblyName,
    std::string_view namespaze,
    std::string_view className
) {
    const Il2CppImage* image = FindImage(assemblyName);
    if (!image || className.empty()) {
        return nullptr;
    }
    const std::string ns(namespaze);
    const std::string name(className);
    return activeApi.class_from_name(image, ns.c_str(), name.c_str());
}

const MethodInfo* FindMethod(
    Il2CppClass* klass,
    std::string_view methodName,
    int argCount,
    std::span<const char* const> argTypes
) {
    if (!IsReady() || !klass || methodName.empty()) {
        return nullptr;
    }

    const MethodInfo* firstMatch = nullptr;
    int matchCount = 0;

    void* iter = nullptr;
    while (const MethodInfo* method = activeApi.class_get_methods(klass, &iter)) {
        const char* name = activeApi.method_get_name(method);
        if (!name || std::string_view(name) != methodName) {
            continue;
        }
        const uint32_t paramCount = activeApi.method_get_param_count(method);
        if (argCount >= 0 && static_cast<int>(paramCount) != argCount) {
            continue;
        }
        if (!argTypes.empty()) {
            if (argTypes.size() != paramCount) {
                continue;
            }
            bool paramsMatch = true;
            for (uint32_t i = 0; i < paramCount; ++i) {
                const char* expected = argTypes[i];
                if (!expected) {
                    continue;
                }
                const Il2CppType* paramType = activeApi.method_get_param(method, i);
                if (!ParamTypeMatches(paramType, expected)) {
                    paramsMatch = false;
                    break;
                }
            }
            if (!paramsMatch) {
                continue;
            }
        }

        if (!firstMatch) {
            firstMatch = method;
        }
        ++matchCount;
    }

    if (matchCount > 1) {
        Runtime::Log(
            GKM_PLUGIN_LOG_WARN,
            "Ambiguous IL2CPP method lookup: {}.{} (argCount={}, matches={}, argTypesProvided={}); using first match.",
            DescribeClass(klass),
            methodName,
            argCount,
            matchCount,
            !argTypes.empty()
        );
    }

    return firstMatch;
}

const MethodInfo* FindMethod(
    std::string_view assemblyName,
    std::string_view namespaze,
    std::string_view className,
    std::string_view methodName,
    int argCount,
    std::span<const char* const> argTypes
) {
    Il2CppClass* klass = FindClass(assemblyName, namespaze, className);
    if (!klass) {
        return nullptr;
    }
    return FindMethod(klass, methodName, argCount, argTypes);
}

FieldInfo* FindField(Il2CppClass* klass, std::string_view fieldName) {
    if (!IsReady() || !klass || fieldName.empty()) {
        return nullptr;
    }
    const std::string name(fieldName);
    return activeApi.class_get_field_from_name(klass, name.c_str());
}

size_t FieldOffset(Il2CppClass* klass, std::string_view fieldName) {
    FieldInfo* field = FindField(klass, fieldName);
    if (!field) {
        return 0;
    }
    return activeApi.field_get_offset(field);
}

} // namespace GkmLocalization::Il2Cpp
