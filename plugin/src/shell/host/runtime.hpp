#pragma once

#include <gkm_plugin/abi.h>

#include <atomic>
#include <filesystem>
#include <format>
#include <functional>
#include <stop_token>
#include <string>
#include <string_view>

namespace GkmLocalization::Runtime {

void Initialize(const GkmPluginHost& host, std::string_view rootDirUtf8);
void Shutdown();

[[nodiscard]] bool IsHostReady() noexcept;
[[nodiscard]] bool IsShuttingDown() noexcept;

[[nodiscard]] GkmPluginHost GetHost() noexcept;
[[nodiscard]] const std::filesystem::path& GetRootDir();
[[nodiscard]] const std::string& GetRootDirUtf8();
[[nodiscard]] const std::filesystem::path& GetLocalFilesDir();
[[nodiscard]] const std::string& GetLocalFilesDirUtf8();

[[nodiscard]] GkmPluginState GetState() noexcept;
void SetState(GkmPluginState state) noexcept;

void LogRaw(GkmPluginLogLevel level, std::string_view message);

template <typename... Args>
void Log(GkmPluginLogLevel level, std::format_string<Args...> fmt, Args&&... args) {
    LogRaw(level, std::format(fmt, std::forward<Args>(args)...));
}

void Notify(
    std::string_view title,
    std::string_view message,
    std::string_view okText = {},
    std::string_view warning = {}
);

void Toast(
    std::string_view tag,
    std::string_view message,
    GkmPluginTone tone = GKM_PLUGIN_TONE_NEUTRAL,
    uint32_t durationMs = 0
);

// Invokes onDismiss immediately if the host cannot display a confirmation dialog.
void Confirm(
    std::string_view title,
    std::string_view message,
    std::string_view warning,
    std::string_view okText,
    std::string_view cancelText,
    GkmPluginCallback onConfirm,
    GkmPluginCallback onDismiss,
    void* userData
);

// Managed worker registry: all spawned tasks are stop-requested and joined on Shutdown().
[[nodiscard]] bool SpawnWorker(std::function<void(std::stop_token)> task);

// Requests stop on all active workers and joins them (called by Shutdown and tests).
void JoinAllWorkers();

} // namespace GkmLocalization::Runtime
