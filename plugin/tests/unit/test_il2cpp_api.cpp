/**
 * @file test_il2cpp_api.cpp
 * @brief Unit tests for injectable IL2CPP API table, method overload resolution, and managed helpers.
 */

#include "shell/il2cpp/api.hpp"
#include "shell/il2cpp/managed.hpp"
#include "shell/host/runtime.hpp"

#include <array>
#include <cstdlib>
#include <cstring>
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

namespace GkmLocalization::Il2Cpp {

struct Il2CppDomain {
    int dummy = 0;
};

struct Il2CppAssembly {
    const Il2CppImage* image = nullptr;
};

struct Il2CppImage {
    const char* name = nullptr;
    Il2CppClass* klass = nullptr;
};

struct Il2CppType {
    const char* name = nullptr;
};

struct FieldInfo {
    const char* name = nullptr;
    size_t offset = 0;
};

struct Il2CppClass {
    const char* namespaze = nullptr;
    const char* name = nullptr;
    std::vector<MethodInfo> methods;
    std::vector<std::vector<Il2CppType>> methodParams;
    std::vector<FieldInfo> fields;
};

} // namespace GkmLocalization::Il2Cpp

namespace {

using namespace GkmLocalization::Il2Cpp;

Il2CppDomain mockDomain{};
Il2CppImage mockImage{};
Il2CppAssembly mockAssembly{};
const Il2CppAssembly* mockAssemblies[1]{&mockAssembly};
Il2CppClass mockClass{};
int domainGetCalls = 0;
int freeMemCalls = 0;
int warnLogCount = 0;

void MockLog(void*, int32_t level, const char*) {
    if (level == GKM_PLUGIN_LOG_WARN) {
        ++warnLogCount;
    }
}

int MockInstanceAdd(void* self, int value, const MethodInfo*) {
    return *static_cast<int*>(self) + value;
}

int MockStaticDouble(int value, const MethodInfo*) {
    return value * 2;
}

Il2CppDomain* MockDomainGet() {
    ++domainGetCalls;
    return &mockDomain;
}

const Il2CppAssembly** MockDomainGetAssemblies(const Il2CppDomain*, size_t* size) {
    *size = 1;
    return mockAssemblies;
}

const Il2CppImage* MockAssemblyGetImage(const Il2CppAssembly* asmPtr) {
    return asmPtr->image;
}

const char* MockImageGetName(const Il2CppImage* img) {
    return img->name;
}

Il2CppClass* MockClassFromName(const Il2CppImage* img, const char* ns, const char* name) {
    if (!img || !img->klass) {
        return nullptr;
    }
    if (std::string(img->klass->namespaze) == ns && std::string(img->klass->name) == name) {
        return img->klass;
    }
    return nullptr;
}

const char* MockClassGetName(Il2CppClass* klass) {
    return klass->name;
}

const char* MockClassGetNamespace(Il2CppClass* klass) {
    return klass->namespaze;
}

const MethodInfo* MockClassGetMethods(Il2CppClass* klass, void** iter) {
    size_t idx = *iter ? reinterpret_cast<size_t>(*iter) : 0;
    if (idx >= klass->methods.size()) {
        return nullptr;
    }
    *iter = reinterpret_cast<void*>(idx + 1);
    return &klass->methods[idx];
}

FieldInfo* MockClassGetFieldFromName(Il2CppClass* klass, const char* name) {
    for (auto& field : klass->fields) {
        if (std::string(field.name) == name) {
            return &field;
        }
    }
    return nullptr;
}

size_t MockFieldGetOffset(FieldInfo* field) {
    return field->offset;
}

const char* MockMethodGetName(const MethodInfo* method) {
    return method->name;
}

size_t IndexOfMethod(const MethodInfo* method) {
    const auto base = mockClass.methods.data();
    return static_cast<size_t>(method - base);
}

uint32_t MockMethodGetParamCount(const MethodInfo* method) {
    return static_cast<uint32_t>(mockClass.methodParams[IndexOfMethod(method)].size());
}

const Il2CppType* MockMethodGetParam(const MethodInfo* method, uint32_t index) {
    return &mockClass.methodParams[IndexOfMethod(method)][index];
}

char* MockTypeGetName(const Il2CppType* type) {
    const size_t len = std::strlen(type->name);
    char* copy = static_cast<char*>(std::malloc(len + 1));
    std::memcpy(copy, type->name, len + 1);
    return copy;
}

void MockFree(void* ptr) {
    ++freeMemCalls;
    std::free(ptr);
}

Il2CppString* MockStringNewUtf16(const Il2CppChar* text, int32_t len) {
    const size_t bytes = sizeof(Il2CppString) + static_cast<size_t>(len) * sizeof(Il2CppChar);
    auto* str = static_cast<Il2CppString*>(std::calloc(1, bytes));
    str->length = len;
    std::memcpy(str->chars, text, static_cast<size_t>(len) * sizeof(Il2CppChar));
    return str;
}

} // namespace

int main() {
    GkmPluginHost host{
        .abiVersion = GKM_PLUGIN_ABI_VERSION,
        .structSize = sizeof(GkmPluginHost),
        .context = nullptr,
        .log = &MockLog,
        .registerHook = nullptr,
        .notify = nullptr,
        .toast = nullptr,
        .confirm = nullptr,
    };
    GkmLocalization::Runtime::Initialize(host, "C:\\dummy");

    mockClass.namespaze = "Demo";
    mockClass.name = "Sample";
    mockClass.fields = {{"_items", 0x10}, {"_size", 0x18}};
    mockClass.methods = {
        MethodInfo{
            .methodPointer = reinterpret_cast<Il2CppMethodPointer>(&MockInstanceAdd),
            .virtualMethodPointer = nullptr,
            .invokerMethod = nullptr,
            .name = "Compute",
            .klass = &mockClass,
        },
        MethodInfo{
            .methodPointer = reinterpret_cast<Il2CppMethodPointer>(&MockStaticDouble),
            .virtualMethodPointer = nullptr,
            .invokerMethod = nullptr,
            .name = "Compute",
            .klass = &mockClass,
        },
    };
    mockClass.methodParams = {
        {Il2CppType{"System.Int32"}},
        {Il2CppType{"System.Int32"}},
    };

    mockImage.name = "Demo.Assembly.dll";
    mockImage.klass = &mockClass;
    mockAssembly.image = &mockImage;

    Il2CppApi mockApi{};
    mockApi.domain_get = &MockDomainGet;
    mockApi.domain_get_assemblies = &MockDomainGetAssemblies;
    mockApi.assembly_get_image = &MockAssemblyGetImage;
    mockApi.image_get_name = &MockImageGetName;
    mockApi.class_from_name = &MockClassFromName;
    mockApi.class_get_name = &MockClassGetName;
    mockApi.class_get_namespace = &MockClassGetNamespace;
    mockApi.class_get_methods = &MockClassGetMethods;
    mockApi.class_get_field_from_name = &MockClassGetFieldFromName;
    mockApi.field_get_offset = &MockFieldGetOffset;
    mockApi.method_get_name = &MockMethodGetName;
    mockApi.method_get_param_count = &MockMethodGetParamCount;
    mockApi.method_get_param = &MockMethodGetParam;
    mockApi.type_get_name = &MockTypeGetName;
    mockApi.free_mem = &MockFree;
    mockApi.string_new_utf16 = &MockStringNewUtf16;

    SetApiTableForTest(&mockApi);
    CHECK(IsReady());

    CHECK(FindImage("Demo.Assembly.dll") == &mockImage);
    CHECK(FindImage("Demo.Assembly") == &mockImage);
    CHECK(domainGetCalls == 1);
    ResetImageCache();
    CHECK(FindImage("Demo.Assembly.dll") == &mockImage);
    CHECK(domainGetCalls == 2);

    const std::array<const char*, 1> exactArgs{"System.Int32"};
    const MethodInfo* found = FindMethod("Demo.Assembly", "Demo", "Sample", "Compute", 1, exactArgs);
    CHECK(found == &mockClass.methods[0]);
    CHECK(warnLogCount == 1);
    CHECK(freeMemCalls == 2);

    const std::array<const char*, 1> wildArgs{"*"};
    const MethodInfo* foundWild = FindMethod(&mockClass, "Compute", 1, wildArgs);
    CHECK(foundWild == &mockClass.methods[0]);
    CHECK(warnLogCount == 2);

    // Wildcard substring / prefix / suffix matching (e.g. MergeFrom ReadOnlySpan overloads).
    Il2CppClass mergeClass{};
    mergeClass.namespaze = "Google.Protobuf";
    mergeClass.name = "MessageExtensions";
    const char* argTypesList[] = {
        "System.Byte[]",
        "Google.Protobuf.ByteString",
        "System.IO.Stream",
        "System.Buffers.ReadOnlySequence<System.Byte>",
        "System.ReadOnlySpan<System.Byte>",
    };
    for (int i = 0; i < 5; ++i) {
        mergeClass.methods.push_back(MethodInfo{
            .methodPointer = reinterpret_cast<Il2CppMethodPointer>(&MockStaticDouble),
            .virtualMethodPointer = nullptr,
            .invokerMethod = nullptr,
            .name = "MergeFrom",
            .klass = &mergeClass,
        });
        mergeClass.methodParams.push_back({Il2CppType{argTypesList[i]}});
    }
    // Temporarily swap mockClass content via a local lookup helper using mockClass itself.
    const auto savedMethods = mockClass.methods;
    const auto savedParams = mockClass.methodParams;
    mockClass.methods = mergeClass.methods;
    mockClass.methodParams = mergeClass.methodParams;
    for (auto& m : mockClass.methods) {
        m.klass = &mockClass;
    }

    const int warnBefore = warnLogCount;
    const std::array<const char*, 1> spanSub{"*ReadOnlySpan*"};
    CHECK(FindMethod(&mockClass, "MergeFrom", 1, spanSub) == &mockClass.methods[4]);
    CHECK(warnLogCount == warnBefore);

    const std::array<const char*, 1> prefixMatch{"System.IO.*"};
    CHECK(FindMethod(&mockClass, "MergeFrom", 1, prefixMatch) == &mockClass.methods[2]);
    CHECK(warnLogCount == warnBefore);

    const std::array<const char*, 1> suffixMatch{"*.ByteString"};
    CHECK(FindMethod(&mockClass, "MergeFrom", 1, suffixMatch) == &mockClass.methods[1]);
    CHECK(warnLogCount == warnBefore);

    // Also verify backtick generic formatting: System.ReadOnlySpan`1<System.Byte>.
    mockClass.methodParams[4][0] = Il2CppType{"System.ReadOnlySpan`1<System.Byte>"};
    CHECK(FindMethod(&mockClass, "MergeFrom", 1, spanSub) == &mockClass.methods[4]);
    CHECK(warnLogCount == warnBefore);

    mockClass.methods = savedMethods;
    mockClass.methodParams = savedParams;

    int selfVal = 10;
    CHECK((CallInstance<int, int>(&mockClass.methods[0], &selfVal, 5) == 15));
    CHECK((CallStatic<int, int>(&mockClass.methods[1], 7) == 14));

    Il2CppString* managed = NewStringUtf8("你好, GKM");
    CHECK(managed != nullptr);
    CHECK(ManagedStringToUtf8(managed) == "你好, GKM");
    CHECK(ManagedStringView(managed).size() == 7);
    std::free(managed);

    struct MockList {
        Il2CppObject obj;
        Il2CppArray* items;
        int32_t size;
    };
    alignas(Il2CppArray) uint8_t arrBuf[sizeof(Il2CppArray) + sizeof(int32_t) * 4]{};
    auto* arr = reinterpret_cast<Il2CppArray*>(arrBuf);
    arr->maxLength = 4;
    auto* elems = reinterpret_cast<int32_t*>(arr->vector);
    elems[0] = 10;
    elems[1] = 20;
    elems[2] = 30;
    elems[3] = 40;
    CHECK(GetArraySpan<int32_t>(arr).size() == 4);

    MockList list{.obj = {.klass = &mockClass, .monitor = nullptr}, .items = arr, .size = 2};
    const auto span = GetListSpan<int32_t>(&list.obj);
    CHECK(span.size() == 2);
    CHECK(span[0] == 10 && span[1] == 20);

    GkmLocalization::Runtime::Shutdown();
    std::cout << "loc_unit_il2cpp_api PASS\n";
    return 0;
}
