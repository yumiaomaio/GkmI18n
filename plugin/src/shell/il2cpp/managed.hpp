#pragma once

#include "shell/il2cpp/api.hpp"
#include "shell/il2cpp/types.hpp"
#include "shell/host/text_util.hpp"

#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <string_view>

namespace GkmLocalization::Il2Cpp {

constexpr int32_t kMaxSaneStringLength = 1024 * 1024;
constexpr uintptr_t kMaxSaneArrayLength = 16 * 1024 * 1024;

inline std::u16string_view ManagedStringView(const Il2CppString* str) noexcept {
    if (!str || str->length <= 0 || str->length > kMaxSaneStringLength) {
        return {};
    }
    return std::u16string_view(str->chars, static_cast<size_t>(str->length));
}

inline std::string ManagedStringToUtf8(const Il2CppString* str) {
    const std::u16string_view view = ManagedStringView(str);
    if (view.empty()) {
        return {};
    }
    static_assert(sizeof(Il2CppChar) == sizeof(wchar_t));
    return TextUtil::WideToUtf8(std::wstring_view(reinterpret_cast<const wchar_t*>(view.data()), view.size()));
}

inline std::wstring ManagedStringToWide(const Il2CppString* str) {
    const std::u16string_view view = ManagedStringView(str);
    if (view.empty()) {
        return {};
    }
    static_assert(sizeof(Il2CppChar) == sizeof(wchar_t));
    return std::wstring(reinterpret_cast<const wchar_t*>(view.data()), view.size());
}

inline Il2CppString* NewStringUtf8(std::string_view utf8) {
    const Il2CppApi& api = GetApi();
    if (!api.string_new_utf16 && !api.string_new_len && !api.string_new) {
        return nullptr;
    }
    if (api.string_new_utf16) {
        const std::wstring wide = TextUtil::Utf8ToWide(utf8);
        static_assert(sizeof(Il2CppChar) == sizeof(wchar_t));
        return api.string_new_utf16(
            reinterpret_cast<const Il2CppChar*>(wide.data()),
            static_cast<int32_t>(wide.size())
        );
    }
    if (api.string_new_len) {
        return api.string_new_len(utf8.data(), static_cast<uint32_t>(utf8.size()));
    }
    const std::string nullTerminated(utf8);
    return api.string_new(nullTerminated.c_str());
}

inline Il2CppString* NewStringWide(std::wstring_view wide) {
    const Il2CppApi& api = GetApi();
    if (!api.string_new_utf16) {
        return NewStringUtf8(TextUtil::WideToUtf8(wide));
    }
    static_assert(sizeof(Il2CppChar) == sizeof(wchar_t));
    return api.string_new_utf16(
        reinterpret_cast<const Il2CppChar*>(wide.data()),
        static_cast<int32_t>(wide.size())
    );
}

template <typename T>
inline std::span<T> GetArraySpan(Il2CppArray* array) noexcept {
    if (!array || array->maxLength == 0 || array->maxLength > kMaxSaneArrayLength) {
        return {};
    }
    return std::span<T>(reinterpret_cast<T*>(array->vector), static_cast<size_t>(array->maxLength));
}

// Reads backing _items array and _size count from a System.Collections.Generic.List<T>.
template <typename T>
inline std::span<T> GetListSpan(Il2CppObject* listObj) noexcept {
    if (!listObj || !listObj->klass) {
        return {};
    }
    const size_t itemsOffset = FieldOffset(listObj->klass, "_items");
    const size_t sizeOffset = FieldOffset(listObj->klass, "_size");
    if (itemsOffset == 0 || sizeOffset == 0) {
        return {};
    }
    auto* base = reinterpret_cast<const uint8_t*>(listObj);
    Il2CppArray* items = nullptr;
    int32_t count = 0;
    std::memcpy(&items, base + itemsOffset, sizeof(items));
    std::memcpy(&count, base + sizeOffset, sizeof(count));
    if (!items || count <= 0) {
        return {};
    }
    const std::span<T> capacitySpan = GetArraySpan<T>(items);
    const size_t clamped = static_cast<size_t>(count) <= capacitySpan.size()
        ? static_cast<size_t>(count)
        : capacitySpan.size();
    return capacitySpan.subspan(0, clamped);
}

// Calls a managed instance method directly via its IL2CPP methodPointer.
template <typename Ret, typename... Args>
inline Ret CallInstance(const MethodInfo* method, void* self, Args... args) {
    using FnPtr = Ret (*)(void*, Args..., const MethodInfo*);
    auto* fn = reinterpret_cast<FnPtr>(MethodPointer(method));
    return fn(self, args..., method);
}

// Calls a managed static method directly via its IL2CPP methodPointer (no self parameter).
template <typename Ret, typename... Args>
inline Ret CallStatic(const MethodInfo* method, Args... args) {
    using FnPtr = Ret (*)(Args..., const MethodInfo*);
    auto* fn = reinterpret_cast<FnPtr>(MethodPointer(method));
    return fn(args..., method);
}

} // namespace GkmLocalization::Il2Cpp
