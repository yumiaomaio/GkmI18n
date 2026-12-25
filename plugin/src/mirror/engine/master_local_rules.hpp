#pragma once

#include "mapped_input.hpp"
#include "string_hash.hpp"
#include "vfs.hpp"
#include <atomic>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <vector>

namespace GakumasLocal::MasterLocal {
    enum class JsonValueType {
        JVT_String,
        JVT_Int,
        JVT_Object,
        JVT_ArrayObject,
        JVT_ArrayString,
        JVT_Unsupported,
        JVT_NeedMore_EmptyArray
    };

    struct ItemRule {
        std::vector<std::string> mainPrimaryKey;
        std::map<std::string, std::vector<std::string>> subPrimaryKey;

        std::vector<std::string> mainLocalKey;
        std::map<std::string, std::vector<std::string>> subLocalKey;
    };

    struct TableLocalData {
        ItemRule itemRule;

        TextMap<JsonValueType> mainKeyType;
        TextMap<TextMap<JsonValueType>> subKeyType;

        TextSet pending;
        TextMap<std::string_view> transData;
        TextMap<std::vector<std::string>> transStrListData;

        void Add(const std::string& key, const nlohmann::json& value);
        void Publish(TextSet& pool);

        [[nodiscard]] JsonValueType GetMainKeyType(std::string_view mainKey) const;
        [[nodiscard]] JsonValueType GetSubKeyType(std::string_view parentKey, std::string_view subKey) const;
    };

    struct TranslationTables {
        // LOCAL PATCH: TransparentStringHash so IsTranslated(string_view) performs zero allocation.
        TextSet pool;
        TextMap<TableLocalData> tables;
    };

    using Table = TableLocalData;
    using Snapshot = TranslationTables;

    [[nodiscard]] JsonValueType CheckJsonValueType(const nlohmann::json& j) noexcept;
    bool LoadTable(std::string_view jsonBytes, TableLocalData& table, bool batch = true);
    bool LoadTable(const MappedInput& input, TableLocalData& table, bool batch = true);

    class Dictionary {
    public:
        Dictionary() = default;

        // Loads all *.json files under masterTransDir using MappedInput + 256-row batch parser.
        bool Load(const std::filesystem::path& masterTransDir, bool batch = true);
        // Loads all masterTrans/*.json entries from an OverlayVfs (overrides -> local-files -> local-files.zip).
        bool LoadFromVfs(const Vfs::OverlayVfs& vfs, bool batch = true);
        void Clear() noexcept;

        // LOCAL PATCH: Zero-allocation lookup using transparent hash on TranslationTables::pool.
        [[nodiscard]] bool IsTranslated(std::string_view text) const;

        [[nodiscard]] std::shared_ptr<const TranslationTables> GetSnapshot() const noexcept {
            return currentTables.load(std::memory_order_acquire);
        }

        [[nodiscard]] std::size_t TableCount() const noexcept {
            const auto snap = currentTables.load(std::memory_order_acquire);
            return snap ? snap->tables.size() : 0;
        }

        [[nodiscard]] std::string GetTransString(std::string_view key, const TableLocalData& localData) const;
        [[nodiscard]] std::vector<std::string> GetTransArrayString(std::string_view key, const TableLocalData& localData) const;

    private:
        std::atomic<std::shared_ptr<const TranslationTables>> currentTables{};
        std::mutex loadMutex;
    };
}
