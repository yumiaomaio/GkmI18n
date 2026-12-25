/**
 * @file mirror_hooks_entry.cpp
 * @brief Registry storage for mirror lifecycle callbacks.
 */

#include "shell/host/mirror_entry.hpp"

#include <mutex>

namespace GkmLocalization::MirrorEntry {
namespace {

std::mutex registryMutex;
MirrorCallbacks registeredCallbacks{};

} // namespace

void RegisterCallbacks(const MirrorCallbacks& callbacks) noexcept {
    std::scoped_lock lock(registryMutex);
    registeredCallbacks = callbacks;
}

const MirrorCallbacks& GetCallbacks() noexcept {
    return registeredCallbacks;
}

} // namespace GkmLocalization::MirrorEntry
