/**
 * @file runtime.cpp
 * @brief Plugin shell runtime state, logging, UI host forwarding, and managed worker registry.
 *
 * Key Mechanisms:
 * - Lifetime Safety: Stores host callbacks under a mutex and guards shutdown transitions with atomics.
 * - Managed Workers: Tracks every background std::jthread so Shutdown() requests stop and joins cleanly.
 */

#include "shell/host/runtime.hpp"

#include "shell/host/text_util.hpp"

#include <windows.h>

#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace GkmLocalization::Runtime {
namespace {

struct WorkerEntry {
    std::atomic<bool> done{false};
    std::jthread thread;
};

std::mutex stateMutex;
GkmPluginHost currentHost{};
std::filesystem::path rootDirPath;
std::string rootDirUtf8Str;
std::filesystem::path localFilesDirPath;
std::string localFilesDirUtf8Str;

std::atomic<bool> hostReady{false};
std::atomic<bool> shuttingDown{false};
std::atomic<int32_t> currentState{GKM_PLUGIN_STATE_UNINITIALIZED};

std::mutex workerMutex;
std::vector<std::shared_ptr<WorkerEntry>> activeWorkers;

void ReapFinishedWorkersLocked(std::vector<std::jthread>& finishedThreads) {
    for (auto it = activeWorkers.begin(); it != activeWorkers.end();) {
        if ((*it)->done.load(std::memory_order_acquire)) {
            if ((*it)->thread.joinable()) {
                finishedThreads.push_back(std::move((*it)->thread));
            }
            it = activeWorkers.erase(it);
        } else {
            ++it;
        }
    }
}

void WriteDebugFallback(GkmPluginLogLevel level, std::string_view message) {
    std::string_view tag = "INFO";
    switch (level) {
        case GKM_PLUGIN_LOG_DEBUG: tag = "DEBUG"; break;
        case GKM_PLUGIN_LOG_INFO: tag = "INFO"; break;
        case GKM_PLUGIN_LOG_WARN: tag = "WARN"; break;
        case GKM_PLUGIN_LOG_ERROR: tag = "ERROR"; break;
    }
    std::string line = "[gkms-localization][";
    line.append(tag);
    line.append("] ");
    line.append(message);
    line.push_back('\n');
    OutputDebugStringW(TextUtil::Utf8ToWide(line).c_str());
}

} // namespace

void Initialize(const GkmPluginHost& host, std::string_view rootDirUtf8) {
    const std::wstring wideRoot = TextUtil::Utf8ToWide(rootDirUtf8);
    {
        std::scoped_lock lock(stateMutex);
        currentHost = host;
        rootDirPath = std::filesystem::path(wideRoot);
        rootDirUtf8Str.assign(rootDirUtf8);
        localFilesDirPath = rootDirPath / L"local-files";
        localFilesDirUtf8Str = TextUtil::WideToUtf8(localFilesDirPath.wstring());
    }
    shuttingDown.store(false, std::memory_order_release);
    hostReady.store(true, std::memory_order_release);
    currentState.store(GKM_PLUGIN_STATE_LOADING, std::memory_order_release);
}

void Shutdown() {
    shuttingDown.store(true, std::memory_order_release);
    JoinAllWorkers();
    hostReady.store(false, std::memory_order_release);
    {
        std::scoped_lock lock(stateMutex);
        currentHost = {};
    }
    currentState.store(GKM_PLUGIN_STATE_UNINITIALIZED, std::memory_order_release);
}

bool IsHostReady() noexcept {
    return hostReady.load(std::memory_order_acquire);
}

bool IsShuttingDown() noexcept {
    return shuttingDown.load(std::memory_order_acquire);
}

GkmPluginHost GetHost() noexcept {
    std::scoped_lock lock(stateMutex);
    return currentHost;
}

const std::filesystem::path& GetRootDir() {
    return rootDirPath;
}

const std::string& GetRootDirUtf8() {
    return rootDirUtf8Str;
}

const std::filesystem::path& GetLocalFilesDir() {
    return localFilesDirPath;
}

const std::string& GetLocalFilesDirUtf8() {
    return localFilesDirUtf8Str;
}

GkmPluginState GetState() noexcept {
    return static_cast<GkmPluginState>(currentState.load(std::memory_order_acquire));
}

void SetState(GkmPluginState state) noexcept {
    currentState.store(static_cast<int32_t>(state), std::memory_order_release);
}

void LogRaw(GkmPluginLogLevel level, std::string_view message) {
    GkmPluginHost host{};
    if (IsHostReady()) {
        std::scoped_lock lock(stateMutex);
        host = currentHost;
    }
    if (host.log) {
        const std::string nullTerminated(message);
        host.log(host.context, static_cast<int32_t>(level), nullTerminated.c_str());
        return;
    }
    WriteDebugFallback(level, message);
}

void Notify(
    std::string_view title,
    std::string_view message,
    std::string_view okText,
    std::string_view warning
) {
    GkmPluginHost host{};
    if (!IsHostReady() || IsShuttingDown()) {
        return;
    }
    {
        std::scoped_lock lock(stateMutex);
        host = currentHost;
    }
    if (!host.notify) {
        return;
    }
    const std::string titleStr(title);
    const std::string messageStr(message);
    const std::string okStr(okText);
    const std::string warningStr(warning);
    host.notify(
        host.context,
        titleStr.c_str(),
        messageStr.c_str(),
        okText.empty() ? nullptr : okStr.c_str(),
        warning.empty() ? nullptr : warningStr.c_str()
    );
}

void Toast(
    std::string_view tag,
    std::string_view message,
    GkmPluginTone tone,
    uint32_t durationMs
) {
    GkmPluginHost host{};
    if (!IsHostReady() || IsShuttingDown()) {
        return;
    }
    {
        std::scoped_lock lock(stateMutex);
        host = currentHost;
    }
    if (!host.toast) {
        return;
    }
    const std::string tagStr(tag);
    const std::string messageStr(message);
    host.toast(
        host.context,
        tag.empty() ? nullptr : tagStr.c_str(),
        messageStr.c_str(),
        static_cast<int32_t>(tone),
        durationMs
    );
}

void Confirm(
    std::string_view title,
    std::string_view message,
    std::string_view warning,
    std::string_view okText,
    std::string_view cancelText,
    GkmPluginCallback onConfirm,
    GkmPluginCallback onDismiss,
    void* userData
) {
    GkmPluginHost host{};
    if (IsHostReady() && !IsShuttingDown()) {
        std::scoped_lock lock(stateMutex);
        host = currentHost;
    }
    if (!host.confirm) {
        if (onDismiss) {
            onDismiss(userData);
        }
        return;
    }
    try {
        const std::string titleStr(title);
        const std::string messageStr(message);
        const std::string warningStr(warning);
        const std::string okStr(okText);
        const std::string cancelStr(cancelText);
        host.confirm(
            host.context,
            titleStr.c_str(),
            messageStr.c_str(),
            warning.empty() ? nullptr : warningStr.c_str(),
            okText.empty() ? nullptr : okStr.c_str(),
            cancelText.empty() ? nullptr : cancelStr.c_str(),
            onConfirm,
            onDismiss,
            userData
        );
    } catch (...) {
        if (onDismiss) {
            onDismiss(userData);
        }
    }
}

bool SpawnWorker(std::function<void(std::stop_token)> task) {
    if (!task || IsShuttingDown()) {
        return false;
    }
    std::vector<std::jthread> finishedThreads;
    auto entry = std::make_shared<WorkerEntry>();
    {
        std::scoped_lock lock(workerMutex);
        if (IsShuttingDown()) {
            return false;
        }
        ReapFinishedWorkersLocked(finishedThreads);
        entry->thread = std::jthread([entry, fn = std::move(task)](std::stop_token stopToken) {
            try {
                fn(stopToken);
            } catch (const std::exception& ex) {
                Log(GKM_PLUGIN_LOG_ERROR, "Background worker exception: {}", ex.what());
            } catch (...) {
                LogRaw(GKM_PLUGIN_LOG_ERROR, "Background worker threw an unknown exception.");
            }
            entry->done.store(true, std::memory_order_release);
        });
        activeWorkers.push_back(entry);
    }
    for (auto& thread : finishedThreads) {
        if (thread.joinable()) {
            thread.join();
        }
    }
    return true;
}

void JoinAllWorkers() {
    std::vector<std::shared_ptr<WorkerEntry>> snapshot;
    {
        std::scoped_lock lock(workerMutex);
        snapshot = std::move(activeWorkers);
        activeWorkers.clear();
    }
    for (auto& entry : snapshot) {
        if (entry->thread.joinable()) {
            entry->thread.request_stop();
        }
    }
    for (auto& entry : snapshot) {
        if (entry->thread.joinable()) {
            entry->thread.join();
        }
    }
}

} // namespace GkmLocalization::Runtime
