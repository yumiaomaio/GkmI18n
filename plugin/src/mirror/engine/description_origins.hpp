#pragma once

#include "description_order.hpp"
#include <atomic>
#include <cstdint>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace GakumasLocal::DescriptionOrigins {
    using DescriptionOrder::Source;
    using Handle = std::uintptr_t;

    // LOCAL PATCH: Decoupled from UnityResolve/IL2CPP via injectable RuntimeOps callbacks.
    struct RuntimeOps {
        Handle (*weakNew)(void* object, bool pin) = nullptr;
        void* (*weakTarget)(Handle handle) = nullptr;
        void (*weakRelease)(Handle handle) = nullptr;
        void* (*readTextField)(void* object) = nullptr; // Optional: reads protobuf "text_" field.
    };

    // The same managed object may pass through multiple readers. A weak
    // handle validates its identity, even if the GC reused its address.
    // An empty owner marks conflicting observations of the same live object.
    class Registry {
        struct Tag {
            Handle weak = 0;
            Source source;
        };

        std::atomic<bool> enabled{false};
        std::mutex mutex;
        std::set<std::string> owners;
        RuntimeOps ops{};
        std::map<void*, Tag> tags;
        void* cursor = nullptr;
        bool hasText = false;

        void ClearLocked();
        void SweepLocked();
        Tag* LiveLocked(void* object);
        void RecordLocked(void* object, const Source& source);
        Source LookupLocked(void* object);

    public:
        Registry() = default;
        ~Registry();
        Registry(const Registry&) = delete;
        Registry& operator=(const Registry&) = delete;

        [[nodiscard]] bool Enabled() const noexcept {
            return enabled.load(std::memory_order_acquire);
        }

        void Configure(const std::set<std::string>& nextOwners, const RuntimeOps& runtimeOps);
        void Reset() noexcept;
        [[nodiscard]] bool Wants(const std::string& owner);
        void Register(const std::string& owner, const std::vector<void*>& objects,
                      const std::vector<void*>& texts = {}) noexcept;
        void Inherit(void* original, void* copy) noexcept;
        [[nodiscard]] std::vector<Source> Resolve(const std::vector<void*>& objects) noexcept;
    };

    Registry& DefaultRegistry() noexcept;

    [[nodiscard]] bool Enabled() noexcept;
    void Configure(const std::set<std::string>& owners, const RuntimeOps& ops);
    void Reset() noexcept;
    [[nodiscard]] bool Wants(const std::string& owner);
    void Register(const std::string& owner, const std::vector<void*>& objects,
                  const std::vector<void*>& texts = {}) noexcept;
    void Inherit(void* original, void* copy) noexcept;
    [[nodiscard]] std::vector<Source> Resolve(const std::vector<void*>& objects) noexcept;
}
