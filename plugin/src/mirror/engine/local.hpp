#pragma once

#include "string_hash.hpp"
#include "vfs.hpp"
#include <atomic>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace GakumasLocal::Local {
    constexpr std::string_view splitTextPrefix = "[__split__]";

    enum class SplitTagsTranslationStat {
        NO_TRANS,
        PART_TRANS,
        FULL_TRANS,
        NO_SPLIT,
        NO_SPLIT_AND_EMPTY
    };

    // Pure dictionary helpers exposed for parity and differential testing.
    [[nodiscard]] bool IsPureStringValue(std::string_view str) noexcept;
    [[nodiscard]] std::vector<std::string> SplitByTags(const std::string& origText);
    void ProcessGenericTextLabels(TextMap<std::string>& genericText);
    void ReplaceNumberComma(std::string* orig);
    SplitTagsTranslationStat GetSplitTagsTranslationFull(
        std::string_view origTextIn,
        const TextMap<std::string>& genericSplitText,
        std::string* newText,
        std::vector<std::string>* unTransResultRet = nullptr);

    // LOCAL PATCH: Lock-free immutable snapshot dictionary with transparent string hashing
    // and function-pointer external predicate hook (avoids mutex-locked std::function).
    class TextDictionary {
    public:
        using ExternalTranslatedFn = bool (*)(std::string_view text);

        struct Snapshot {
            TextMap<std::string> i18nData;
            TextMap<std::string> genericText;
            TextMap<std::string> genericSplitText;
            TextMap<std::string> genericFmtText;
            TextSet translatedText;
        };

        TextDictionary() = default;

        void SetExternalTranslatedPredicate(ExternalTranslatedFn predicate) noexcept {
            externalTranslated.store(predicate, std::memory_order_release);
        }

        // Expects basePath containing local-files/{localization.json, generic.json, generic.split.json, genericTrans/}.
        bool Load(const std::filesystem::path& basePath);
        bool LoadFromLocalFiles(const std::filesystem::path& localFilesDir);
        bool LoadFromVfs(const Vfs::OverlayVfs& vfs);
        void Clear() noexcept;

        [[nodiscard]] std::shared_ptr<const Snapshot> GetSnapshot() const noexcept {
            return current.load(std::memory_order_acquire);
        }

        [[nodiscard]] bool IsTranslated(std::string_view text) const;
        [[nodiscard]] bool GetI18n(std::string_view key, std::string* ret) const;
        [[nodiscard]] bool GetGenericText(std::string_view origText, std::string* newStr) const;

    private:
        std::atomic<std::shared_ptr<const Snapshot>> current{};
        std::atomic<ExternalTranslatedFn> externalTranslated{nullptr};
        std::mutex loadMutex;
    };

    // LOCAL PATCH: Scans local-files/resource/ once at load time so ADV resource misses
    // perform zero filesystem syscalls on the hot path.
    class ResourceIndex {
    public:
        struct Snapshot {
            std::filesystem::path resourceDir;
            std::shared_ptr<const Vfs::OverlayVfs> vfs;
            TextSet files; // Normalized forward-slash relative paths (lowercased on Windows).
        };

        std::size_t Build(const std::filesystem::path& localFilesDir);
        std::size_t BuildFromVfs(const std::shared_ptr<const Vfs::OverlayVfs>& vfs);
        void Clear() noexcept;

        [[nodiscard]] bool Contains(std::string_view name) const;
        [[nodiscard]] bool ReadResourceText(std::string_view name, std::string* ret) const;
        [[nodiscard]] std::shared_ptr<const Snapshot> GetSnapshot() const noexcept {
            return current.load(std::memory_order_acquire);
        }

    private:
        std::atomic<std::shared_ptr<const Snapshot>> current{};
        std::mutex buildMutex;
    };
}
