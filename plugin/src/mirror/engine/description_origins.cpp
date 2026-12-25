#include "description_origins.hpp"

namespace GakumasLocal::DescriptionOrigins {
    Registry::~Registry() {
        Reset();
    }

    void Registry::ClearLocked() {
        if (ops.weakRelease) {
            for (const auto& [addr, tag] : tags) {
                (void)addr;
                ops.weakRelease(tag.weak);
            }
        }
        tags.clear();
        owners.clear();
        cursor = nullptr;
        hasText = false;
    }

    // Amortize cleanup over new registrations, not every draw call.
    // A full collection cannot cause a full-table scan in one frame.
    void Registry::SweepLocked() {
        auto it = tags.upper_bound(cursor);
        for (int n = 0; n < 3 && !tags.empty(); ++n) {
            if (it == tags.end()) {
                cursor = nullptr;
                break;
            }
            cursor = it->first;
            if (ops.weakTarget(it->second.weak) != it->first) {
                ops.weakRelease(it->second.weak);
                it = tags.erase(it);
            } else {
                ++it;
            }
        }
    }

    Registry::Tag* Registry::LiveLocked(void* object) {
        if (!object) return nullptr;
        auto it = tags.find(object);
        if (it == tags.end()) return nullptr;
        if (ops.weakTarget(it->second.weak) == object) return &it->second;
        ops.weakRelease(it->second.weak);
        tags.erase(it);
        return nullptr;
    }

    void Registry::RecordLocked(void* object, const Source& source) {
        if (!object || !ops.weakNew || !ops.weakTarget || !ops.weakRelease) return;
        if (auto old = LiveLocked(object)) {
            if (old->source.owner != source.owner || old->source.index != source.index) {
                old->source = {};
            }
            return;
        }
        SweepLocked();
        const auto handle = ops.weakNew(object, false);
        if (!handle) return;
        try {
            tags.emplace(object, Tag{handle, source});
        } catch (...) {
            ops.weakRelease(handle);
            throw;
        }
    }

    Source Registry::LookupLocked(void* object) {
        if (!object) return {};
        if (auto direct = LiveLocked(object)) return direct->source;
        // A protobuf copy constructor can retain the exact managed
        // String created by MasterLocal. Never match its text value.
        if (hasText && !tags.empty() && ops.readTextField) {
            try {
                void* text = ops.readTextField(object);
                if (auto inherited = LiveLocked(text)) return inherited->source;
            } catch (...) {
                // No field: this slot alone remains unknown.
            }
        }
        return {};
    }

    void Registry::Configure(const std::set<std::string>& nextOwners, const RuntimeOps& runtimeOps) {
        std::scoped_lock lock(mutex);
        enabled.store(false, std::memory_order_release);
        ClearLocked();
        if (nextOwners.empty() || !runtimeOps.weakNew || !runtimeOps.weakTarget || !runtimeOps.weakRelease) {
            ops = {};
            return;
        }
        ops = runtimeOps;
        owners = nextOwners;
        enabled.store(true, std::memory_order_release);
    }

    void Registry::Reset() noexcept {
        std::scoped_lock lock(mutex);
        enabled.store(false, std::memory_order_release);
        ClearLocked();
        ops = {};
    }

    bool Registry::Wants(const std::string& owner) {
        if (!Enabled()) return false;
        std::scoped_lock lock(mutex);
        return owners.contains(owner);
    }

    void Registry::Register(const std::string& owner, const std::vector<void*>& objects,
                            const std::vector<void*>& texts) noexcept {
        if (!Enabled() || objects.empty()) return;
        try {
            std::scoped_lock lock(mutex);
            if (!owners.contains(owner)) return;
            for (size_t i = 0; i < objects.size(); ++i) {
                if (!objects[i]) continue;
                const Source source{owner, i};
                RecordLocked(objects[i], source);
                // Only freshly allocated, nonempty translated strings are
                // eligible. Getter observations never register shared literals.
                if (texts.size() == objects.size() && texts[i]) {
                    RecordLocked(texts[i], source);
                    hasText = true;
                }
            }
        } catch (...) {
            // Provenance is optional; never interrupt Master reads.
        }
    }

    void Registry::Inherit(void* original, void* copy) noexcept {
        if (!Enabled() || !original || !copy || original == copy) return;
        try {
            std::scoped_lock lock(mutex);
            const auto source = LookupLocked(original);
            if (!source.owner.empty()) RecordLocked(copy, source);
        } catch (...) {
        }
    }

    std::vector<Source> Registry::Resolve(const std::vector<void*>& objects) noexcept {
        if (!Enabled()) return {};
        try {
            std::vector<Source> result;
            result.reserve(objects.size());
            std::scoped_lock lock(mutex);
            for (auto object : objects) result.push_back(LookupLocked(object));
            return result;
        } catch (...) {
            return {};
        }
    }

    Registry& DefaultRegistry() noexcept {
        static Registry instance;
        return instance;
    }

    bool Enabled() noexcept {
        return DefaultRegistry().Enabled();
    }

    void Configure(const std::set<std::string>& owners, const RuntimeOps& ops) {
        DefaultRegistry().Configure(owners, ops);
    }

    void Reset() noexcept {
        DefaultRegistry().Reset();
    }

    bool Wants(const std::string& owner) {
        return DefaultRegistry().Wants(owner);
    }

    void Register(const std::string& owner, const std::vector<void*>& objects,
                  const std::vector<void*>& texts) noexcept {
        DefaultRegistry().Register(owner, objects, texts);
    }

    void Inherit(void* original, void* copy) noexcept {
        DefaultRegistry().Inherit(original, copy);
    }

    std::vector<Source> Resolve(const std::vector<void*>& objects) noexcept {
        return DefaultRegistry().Resolve(objects);
    }
}
