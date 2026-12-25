/**
 * @file hook_bridge.cpp
 * @brief Hook registration wrapper forwarding to GkmPluginHost::registerHook.
 *
 * Key Mechanisms:
 * - ICF-Folding Diagnostics: Tracks hooked target addresses locally so duplicate or folded
 *   addresses report both the existing and incoming method names clearly.
 */

#include "shell/host/hook_bridge.hpp"

#include "shell/il2cpp/api.hpp"
#include "shell/host/runtime.hpp"

#include <mutex>
#include <string>
#include <unordered_map>

namespace GkmLocalization::HookBridge {
namespace {

std::mutex diagMutex;
std::unordered_map<void*, std::string> hookedTargets;

} // namespace

int32_t RegisterTargetHook(
    std::string_view name,
    void* target,
    void* detour,
    void** originalOut
) {
    if (name.empty() || !target || !detour || !originalOut) {
        return GKM_PLUGIN_INVALID_ARGUMENT;
    }

    const GkmPluginHost host = Runtime::GetHost();
    if (!Runtime::IsHostReady() || !host.registerHook) {
        Runtime::Log(GKM_PLUGIN_LOG_ERROR, "Cannot register hook '{}': host.registerHook unavailable.", name);
        return GKM_PLUGIN_NOT_INITIALIZED;
    }

    const std::string nameStr(name);
    const int32_t status = host.registerHook(host.context, nameStr.c_str(), target, detour, originalOut);
    if (status == GKM_PLUGIN_OK) {
        std::scoped_lock lock(diagMutex);
        hookedTargets.emplace(target, nameStr);
        Runtime::Log(GKM_PLUGIN_LOG_DEBUG, "Hook registered: {} @ {}", name, target);
        return GKM_PLUGIN_OK;
    }

    if (status == GKM_PLUGIN_DUPLICATE) {
        std::string existingName;
        {
            std::scoped_lock lock(diagMutex);
            if (const auto it = hookedTargets.find(target); it != hookedTargets.end()) {
                existingName = it->second;
            }
        }
        if (!existingName.empty()) {
            Runtime::Log(
                GKM_PLUGIN_LOG_WARN,
                "Hook target collision (possible ICF folding): '{}' shares address {} with '{}'.",
                name,
                target,
                existingName
            );
        } else {
            Runtime::Log(
                GKM_PLUGIN_LOG_WARN,
                "Hook target already hooked by host: '{}' @ {}.",
                name,
                target
            );
        }
        return GKM_PLUGIN_DUPLICATE;
    }

    Runtime::Log(GKM_PLUGIN_LOG_ERROR, "Failed to register hook '{}' @ {}: status={}", name, target, status);
    return status;
}

int32_t RegisterMethodHook(const MethodHookSpec& spec) {
    if (!spec.assembly || !spec.className || !spec.methodName || !spec.detour || !spec.originalOut) {
        return GKM_PLUGIN_INVALID_ARGUMENT;
    }

    const std::span<const char* const> argSpan = (spec.argTypes && spec.argCount > 0)
        ? std::span<const char* const>(spec.argTypes, static_cast<size_t>(spec.argCount))
        : std::span<const char* const>{};

    const Il2Cpp::MethodInfo* method = Il2Cpp::FindMethod(
        spec.assembly,
        spec.namespaze ? spec.namespaze : "",
        spec.className,
        spec.methodName,
        spec.argCount,
        argSpan
    );
    if (!method) {
        Runtime::Log(
            GKM_PLUGIN_LOG_WARN,
            "Failed to resolve IL2CPP method for hook '{}': [{}/{}]{}.{} ({} args).",
            spec.name,
            spec.assembly,
            spec.namespaze ? spec.namespaze : "",
            spec.className,
            spec.methodName,
            spec.argCount
        );
        return GKM_PLUGIN_NOT_FOUND;
    }

    void* target = Il2Cpp::MethodPointer(method);
    if (!target) {
        Runtime::Log(GKM_PLUGIN_LOG_WARN, "Resolved method '{}' has null methodPointer.", spec.name);
        return GKM_PLUGIN_FAILED;
    }

    return RegisterTargetHook(spec.name, target, spec.detour, spec.originalOut);
}

void ResetDiagnostics() {
    std::scoped_lock lock(diagMutex);
    hookedTargets.clear();
}

} // namespace GkmLocalization::HookBridge
