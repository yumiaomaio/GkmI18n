#pragma once

#include <cstdint>

namespace GkmLocalization::MirrorEntry {

struct MirrorStats {
    uint32_t i18nCount = 0;
    uint32_t genericCount = 0;
    uint32_t masterTableCount = 0;
    uint32_t voiceLineCount = 0;
    uint32_t descriptionRuleCount = 0;
    uint32_t replacedTextureCount = 0;
};

// Lifecycle callbacks implemented by the mirror layer and registered into the shell.
struct MirrorCallbacks {
    bool (*init)() = nullptr;
    void (*shutdown)() = nullptr;
    bool (*reload)() = nullptr;
    void (*onAdvPlay)(void* advEngine) = nullptr;
    void (*onAdvStop)(void* advEngine) = nullptr;
    void (*onTextureDataUpdated)() = nullptr;
    MirrorStats (*getStats)() = nullptr;
};

void RegisterCallbacks(const MirrorCallbacks& callbacks) noexcept;
const MirrorCallbacks& GetCallbacks() noexcept;

struct AutoRegister {
    explicit AutoRegister(const MirrorCallbacks& callbacks) noexcept {
        RegisterCallbacks(callbacks);
    }
};

} // namespace GkmLocalization::MirrorEntry
