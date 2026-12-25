#pragma once

#include <cstddef>
#include <cstdint>

namespace GkmLocalization::Il2Cpp {

using Il2CppChar = char16_t;
using Il2CppMethodPointer = void (*)();
// Unity 6 IL2CPP GC handles are pointer-sized.
using Il2CppGcHandle = uintptr_t;

struct Il2CppDomain;
struct Il2CppAssembly;
struct Il2CppImage;
struct Il2CppClass;
struct Il2CppType;
struct FieldInfo;
struct Il2CppException;
struct Il2CppThread;

struct Il2CppObject {
    Il2CppClass* klass;
    void* monitor;
};

struct Il2CppString {
    Il2CppObject object;
    int32_t length;
    Il2CppChar chars[1];
};

struct Il2CppArrayBounds {
    uintptr_t length;
    int32_t lowerBound;
};

struct Il2CppArray {
    Il2CppObject object;
    Il2CppArrayBounds* bounds;
    uintptr_t maxLength;
    void* vector[1];
};

// Matches the leading fields of Unity 6 / IL2CPP MethodInfo.
struct MethodInfo {
    Il2CppMethodPointer methodPointer;
    Il2CppMethodPointer virtualMethodPointer;
    void* invokerMethod;
    const char* name;
    Il2CppClass* klass;
};

} // namespace GkmLocalization::Il2Cpp
