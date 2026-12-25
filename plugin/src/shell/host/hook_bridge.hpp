#pragma once

#include <gkm_plugin/abi.h>

#include <cstdint>
#include <string_view>

namespace GkmLocalization::HookBridge {

struct MethodHookSpec {
    std::string_view name;
    const char* assembly;
    const char* namespaze;
    const char* className;
    const char* methodName;
    int argCount;
    const char* const* argTypes;
    void* detour;
    void** originalOut;
};

// Installs a detour directly on a resolved target address through host.registerHook.
[[nodiscard]] int32_t RegisterTargetHook(
    std::string_view name,
    void* target,
    void* detour,
    void** originalOut
);

// Resolves a managed method and installs a detour, logging ICF-folding collisions clearly.
[[nodiscard]] int32_t RegisterMethodHook(const MethodHookSpec& spec);

// Clears local target-to-name diagnostics tracking on shutdown.
void ResetDiagnostics();

} // namespace GkmLocalization::HookBridge
