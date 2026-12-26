#include "master_local_rules.hpp"

#include "engine_log.hpp"
#include "string_parser.hpp"
#include <algorithm>
#include <ranges>

namespace GakumasLocal::MasterLocal {
    void TableLocalData::Add(const std::string& key, const nlohmann::json& value) {
        if (!transData.contains(key)) {
            transData.emplace(key, *pending.emplace(value.get<std::string>()).first);
        }
    }

    void TableLocalData::Publish(TextSet& pool) {
        // The shared set owns these strings until the last snapshot reader exits.
        // Rehashing does not invalidate references to its elements.
        pool.merge(pending);
        // LOCAL PATCH: Zero-allocation transparent lookup into pool during Publish.
        for (auto& [key, value] : transData) {
            (void)key;
            if (const auto it = pool.find(value); it != pool.end()) {
                value = *it;
            }
        }
        TextSet{}.swap(pending);
        for (const auto& [key, list] : transStrListData) {
            (void)key;
            pool.insert(list.begin(), list.end());
        }
    }

    JsonValueType TableLocalData::GetMainKeyType(std::string_view mainKey) const {
        if (const auto it = mainKeyType.find(mainKey); it != mainKeyType.end()) {
            return it->second;
        }
        return JsonValueType::JVT_Unsupported;
    }

    JsonValueType TableLocalData::GetSubKeyType(std::string_view parentKey, std::string_view subKey) const {
        if (const auto it = subKeyType.find(parentKey); it != subKeyType.end()) {
            if (const auto subIt = it->second.find(subKey); subIt != it->second.end()) {
                return subIt->second;
            }
        }
        return JsonValueType::JVT_Unsupported;
    }

    JsonValueType CheckJsonValueType(const nlohmann::json& j) noexcept {
        if (j.is_string()) return JsonValueType::JVT_String;
        if (j.is_number_integer()) return JsonValueType::JVT_Int;
        if (j.is_object()) return JsonValueType::JVT_Object;
        if (j.is_array()) {
            if (!j.empty()) {
                if (j.begin()->is_object()) {
                    return JsonValueType::JVT_ArrayObject;
                }
                if (j.begin()->is_string()) {
                    return JsonValueType::JVT_ArrayString;
                }
            } else {
                return JsonValueType::JVT_NeedMore_EmptyArray;
            }
        }
        return JsonValueType::JVT_Unsupported;
    }

    namespace {
        using Json = nlohmann::json;

        std::vector<std::string> ArrayStrJsonToVec(const Json& data) {
            return data.get<std::vector<std::string>>();
        }

        bool BuildObjectItemLocalRule(Json& transData, ItemRule& itemRule) {
            bool hasSuccess = false;
            for (auto& data : transData) {
                if (!data.is_object()) continue;
                for (auto& [key, value] : data.items()) {
                    const auto valueType = CheckJsonValueType(value);
                    switch (valueType) {
                        case JsonValueType::JVT_String:
                        case JsonValueType::JVT_ArrayString: {
                            if (std::find(itemRule.mainPrimaryKey.begin(), itemRule.mainPrimaryKey.end(), key) !=
                                itemRule.mainPrimaryKey.end()) {
                                continue;
                            }
                            if (std::find(itemRule.mainLocalKey.begin(), itemRule.mainLocalKey.end(), key) ==
                                itemRule.mainLocalKey.end()) {
                                itemRule.mainLocalKey.emplace_back(key);
                            }
                            hasSuccess = true;
                        } break;

                        case JsonValueType::JVT_Object: {
                            ItemRule currRule{.mainPrimaryKey = itemRule.subPrimaryKey[key]};
                            auto vJson = Json::array();
                            vJson.push_back(value);
                            if (BuildObjectItemLocalRule(vJson, currRule)) {
                                itemRule.subLocalKey.emplace(key, currRule.mainLocalKey);
                                hasSuccess = true;
                            }
                        } break;

                        case JsonValueType::JVT_ArrayObject: {
                            ItemRule currRule{.mainPrimaryKey = itemRule.subPrimaryKey[key]};
                            if (BuildObjectItemLocalRule(value, currRule)) {
                                itemRule.subLocalKey.emplace(key, currRule.mainLocalKey);
                                hasSuccess = true;
                            }
                        } break;

                        case JsonValueType::JVT_Unsupported:
                        default:
                            break;
                    }
                }
                if (hasSuccess) break;
            }
            return hasSuccess;
        }

        bool GetItemRule(Json& fullData, ItemRule& itemRule) {
            if (!fullData.is_object() || !fullData.contains("rules") || !fullData["rules"].is_object() ||
                !fullData["rules"].contains("primaryKeys") || !fullData.contains("data")) {
                return false;
            }
            auto& primaryKeys = fullData["rules"]["primaryKeys"];
            auto& transData = fullData["data"];
            if (!primaryKeys.is_array()) return false;
            if (!transData.is_array()) return false;

            for (auto& pkItem : primaryKeys) {
                if (!pkItem.is_string()) {
                    return false;
                }
                const std::string pk = pkItem.get<std::string>();
                const auto dotCount = std::ranges::count(pk, '.');
                if (dotCount == 0) {
                    itemRule.mainPrimaryKey.emplace_back(pk);
                } else if (dotCount == 1) {
                    auto [parentKey, subKey] = Misc::StringFormat::split_once(pk, ".");
                    if (itemRule.subPrimaryKey.contains(parentKey)) {
                        itemRule.subPrimaryKey[parentKey].emplace_back(subKey);
                    } else {
                        itemRule.subPrimaryKey.emplace(parentKey, std::vector<std::string>{subKey});
                    }
                } else {
                    EngineLog::ErrorFmt("Unsupported depth: {}", dotCount);
                    continue;
                }
            }
            return BuildObjectItemLocalRule(transData, itemRule);
        }

        std::string BuildBaseMainUniqueKey(const Json& data, const TableLocalData& tableLocalData) {
            try {
                std::string mainBaseUniqueKey;
                for (const auto& mainPrimaryKey : tableLocalData.itemRule.mainPrimaryKey) {
                    if (!data.contains(mainPrimaryKey)) {
                        return {};
                    }
                    const auto& value = data[mainPrimaryKey];
                    if (value.is_number_integer()) {
                        mainBaseUniqueKey.append(std::to_string(value.get<int>()));
                    } else {
                        mainBaseUniqueKey.append(value.get<std::string>());
                    }
                    mainBaseUniqueKey.push_back('|');
                }
                return mainBaseUniqueKey;
            } catch (const std::exception& e) {
                EngineLog::ErrorFmt("LoadData - BuildBaseMainUniqueKey failed: {}", e.what());
                throw;
            }
        }

        bool BuildUniqueKeyValue(const Json& data, TableLocalData& tableLocalData) {
            const std::string mainBaseUniqueKey = BuildBaseMainUniqueKey(data, tableLocalData);
            if (mainBaseUniqueKey.empty()) return false;

            for (const auto& mainLocalKey : tableLocalData.itemRule.mainLocalKey) {
                if (!data.contains(mainLocalKey)) continue;
                const auto& currLocalValue = data[mainLocalKey];
                const auto currUniqueKey = mainBaseUniqueKey + mainLocalKey;
                if (tableLocalData.GetMainKeyType(mainLocalKey) == JsonValueType::JVT_ArrayString) {
                    if (currLocalValue.is_array()) {
                        tableLocalData.transStrListData.emplace(currUniqueKey, ArrayStrJsonToVec(currLocalValue));
                    }
                } else if (currLocalValue.is_string()) {
                    tableLocalData.Add(currUniqueKey, currLocalValue);
                }
            }

            for (const auto& [subLocalParentKey, subLocalSubKeys] : tableLocalData.itemRule.subLocalKey) {
                if (!data.contains(subLocalParentKey)) continue;
                const auto& subParentValue = data[subLocalParentKey];
                const std::string subBaseUniqueKey = mainBaseUniqueKey + subLocalParentKey + '|';
                const auto subValueType = CheckJsonValueType(subParentValue);
                if (subValueType != JsonValueType::JVT_NeedMore_EmptyArray) {
                    tableLocalData.mainKeyType.emplace(subLocalParentKey, subValueType);
                }
                switch (subValueType) {
                    case JsonValueType::JVT_Object: {
                        for (const auto& localSubKey : subLocalSubKeys) {
                            if (!subParentValue.contains(localSubKey)) continue;
                            const auto& subVal = subParentValue[localSubKey];
                            const std::string currLocalUniqueKey = subBaseUniqueKey + localSubKey;
                            if (tableLocalData.GetSubKeyType(subLocalParentKey, localSubKey) ==
                                JsonValueType::JVT_ArrayString) {
                                if (subVal.is_array()) {
                                    tableLocalData.transStrListData.emplace(
                                        currLocalUniqueKey,
                                        ArrayStrJsonToVec(subVal));
                                }
                            } else if (subVal.is_string()) {
                                tableLocalData.Add(currLocalUniqueKey, subVal);
                            }
                        }
                    } break;
                    case JsonValueType::JVT_ArrayObject: {
                        int currIndex = 0;
                        for (const auto& obj : subParentValue) {
                            if (obj.is_object()) {
                                for (const auto& localSubKey : subLocalSubKeys) {
                                    if (!obj.contains(localSubKey)) continue;
                                    const auto& subVal = obj[localSubKey];
                                    std::string currLocalUniqueKey = subBaseUniqueKey;
                                    currLocalUniqueKey.push_back('[');
                                    currLocalUniqueKey.append(std::to_string(currIndex));
                                    currLocalUniqueKey.append("]|");
                                    currLocalUniqueKey.append(localSubKey);

                                    if (tableLocalData.GetSubKeyType(subLocalParentKey, localSubKey) ==
                                        JsonValueType::JVT_ArrayString) {
                                        if (subVal.is_array()) {
                                            tableLocalData.transStrListData.emplace(
                                                currLocalUniqueKey, ArrayStrJsonToVec(subVal));
                                        }
                                    } else if (subVal.is_string()) {
                                        tableLocalData.Add(currLocalUniqueKey, subVal);
                                    }
                                }
                            }
                            currIndex++;
                        }
                    } break;
                    default:
                        break;
                }
            }
            return true;
        }

        enum class RowTypeStatus { Ok, NeedMore, Failed };

        RowTypeStatus ProcessMainKeys(const Json& data, const std::vector<std::string>& keys,
                                      TableLocalData& tableLocalData) {
            for (const auto& key : keys) {
                if (!data.contains(key)) {
                    EngineLog::ErrorFmt("mainPrimaryKey: {} not found", key);
                    return RowTypeStatus::Failed;
                }
                const auto currType = CheckJsonValueType(data[key]);
                if (currType == JsonValueType::JVT_NeedMore_EmptyArray) {
                    return RowTypeStatus::NeedMore;
                }
                tableLocalData.mainKeyType[key] = currType;
            }
            return RowTypeStatus::Ok;
        }

        RowTypeStatus ProcessSubKeys(const Json& data,
                                     const std::map<std::string, std::vector<std::string>>& subMap,
                                     TableLocalData& tableLocalData) {
            for (const auto& [subKeyParent, subKeys] : subMap) {
                if (!data.contains(subKeyParent)) {
                    EngineLog::ErrorFmt("subKeyParent: {} not found", subKeyParent);
                    return RowTypeStatus::Failed;
                }
                const auto& subKeyValue = data[subKeyParent];
                for (const auto& subKey : subKeys) {
                    if (subKeyValue.is_object()) {
                        if (!subKeyValue.contains(subKey)) {
                            EngineLog::ErrorFmt("subKey: {} not in subKeyParent: {}", subKey, subKeyParent);
                            return RowTypeStatus::Failed;
                        }
                        const auto currType = CheckJsonValueType(subKeyValue[subKey]);
                        if (currType == JsonValueType::JVT_NeedMore_EmptyArray) {
                            return RowTypeStatus::NeedMore;
                        }
                        tableLocalData.subKeyType[subKeyParent].emplace(subKey, currType);
                    } else if (subKeyValue.is_array()) {
                        if (subKeyValue.empty()) return RowTypeStatus::NeedMore;
                        for (const auto& i : subKeyValue) {
                            if (!i.is_object()) continue;
                            if (!i.contains(subKey)) continue;
                            const auto currType = CheckJsonValueType(i[subKey]);
                            if (currType == JsonValueType::JVT_NeedMore_EmptyArray) {
                                return RowTypeStatus::NeedMore;
                            }
                            tableLocalData.subKeyType[subKeyParent].emplace(subKey, currType);
                            break;
                        }
                    } else {
                        return RowTypeStatus::NeedMore;
                    }
                }
            }
            return RowTypeStatus::Ok;
        }

        bool GetTableLocalData(const Json& fullData, TableLocalData& tableLocalData) {
            bool isFailed = false;
            for (const auto& data : fullData["data"]) {
                if (!data.is_object()) continue;

                auto status = ProcessMainKeys(data, tableLocalData.itemRule.mainPrimaryKey, tableLocalData);
                if (status == RowTypeStatus::Failed) {
                    isFailed = true;
                    break;
                }
                if (status == RowTypeStatus::NeedMore) continue;

                status = ProcessMainKeys(data, tableLocalData.itemRule.mainLocalKey, tableLocalData);
                if (status == RowTypeStatus::Failed) {
                    isFailed = true;
                    break;
                }
                if (status == RowTypeStatus::NeedMore) continue;

                status = ProcessSubKeys(data, tableLocalData.itemRule.subPrimaryKey, tableLocalData);
                if (status == RowTypeStatus::Failed) {
                    isFailed = true;
                    break;
                }
                if (status == RowTypeStatus::NeedMore) continue;

                status = ProcessSubKeys(data, tableLocalData.itemRule.subLocalKey, tableLocalData);
                if (status == RowTypeStatus::Failed) {
                    isFailed = true;
                    break;
                }
                if (status == RowTypeStatus::NeedMore) continue;

                break;
            }

            if (isFailed) return false;

            bool hasSuccess = false;
            for (const auto& data : fullData["data"]) {
                if (!data.is_object()) continue;
                if (BuildUniqueKeyValue(data, tableLocalData)) {
                    hasSuccess = true;
                }
            }
            if (!hasSuccess) {
                EngineLog::Error("BuildUniqueKeyValue failed.");
            }
            return hasSuccess;
        }
    }

    bool LoadTable(std::string_view jsonBytes, TableLocalData& table, bool batch) {
        if (jsonBytes.empty()) return false;
        const auto first = jsonBytes.data();
        const auto last = first + jsonBytes.size();
        if (batch) {
            Json group = Json::object();
            auto& rows = group["data"] = Json::array();
            bool started = false;
            bool fallback = false;
            bool inData = false;
            std::string key;
            auto flush = [&] {
                if (rows.empty()) return;
                if (!fallback) {
                    if (!started) {
                        started = group.contains("rules") && group["rules"].contains("primaryKeys") &&
                            GetItemRule(group, table.itemRule) && GetTableLocalData(group, table);
                        fallback = !started;
                    } else {
                        for (auto& item : rows) BuildUniqueKeyValue(item, table);
                    }
                }
                rows.clear();
            };
            auto callback = [&](int depth, Json::parse_event_t event, Json& value) {
                using Event = Json::parse_event_t;
                if (depth == 1) {
                    if (event == Event::key) key = value.get<std::string>();
                    if (event == Event::array_start) inData = (key == "data");
                    if (event == Event::array_end) inData = false;
                    if (event == Event::object_end && key == "rules") group["rules"] = value;
                }
                if (depth == 2 && event == Event::object_end && inData) {
                    rows.push_back(std::move(value));
                    if (rows.size() >= 256) flush();
                    return false;
                }
                return true;
            };
            (void)Json::parse(first, last, callback);
            flush();
            if (started && !fallback) return true;
            // Late rules or sparse initial rows need full-table type inference.
            table = TableLocalData{};
        }
        auto full = Json::parse(first, last);
        return full.contains("rules") && full["rules"].contains("primaryKeys") &&
            GetItemRule(full, table.itemRule) && GetTableLocalData(full, table);
    }

    bool LoadTable(const MappedInput& input, TableLocalData& table, bool batch) {
        return LoadTable(std::string_view(input.data(), input.size()), table, batch);
    }

    bool Dictionary::Load(const std::filesystem::path& masterTransDir, bool batch) {
        std::scoped_lock lock(loadMutex);
        const auto previous = currentTables.load(std::memory_order_acquire);
        auto next = std::make_shared<TranslationTables>();
        try {
            std::error_code ec;
            if (!std::filesystem::is_directory(masterTransDir, ec) || ec) {
                EngineLog::ErrorFmt("Missing master directory: {}", Misc::ToUTF8(masterTransDir.wstring()));
                return false;
            }
            for (const auto& entry : std::filesystem::directory_iterator(masterTransDir, ec)) {
                if (ec) break;
                std::error_code fileEc;
                const auto& path = entry.path();
                if (!entry.is_regular_file(fileEc) || fileEc || path.extension() != ".json") continue;
                const auto name = Misc::ToUTF8(path.stem().wstring());
                bool loaded = false;
                TableLocalData table{};
                try {
                    MappedInput input(path);
                    loaded = input.size() > 0 && LoadTable(input, table, batch);
                } catch (const std::exception& e) {
                    EngineLog::ErrorFmt("MasterLocal: {}: {}", Misc::ToUTF8(path.wstring()), e.what());
                }
                if (!loaded) {
                    if (previous && previous->tables.contains(name)) {
                        EngineLog::ErrorFmt("Keeping previous master translations: {}", name);
                        return false;
                    }
                    continue;
                }
                table.Publish(next->pool);
                next->tables.emplace(name, std::move(table));
            }
            if (!next->tables.empty()) {
                currentTables.store(std::move(next), std::memory_order_release);
                return true;
            }
            return false;
        } catch (const std::exception& e) {
            EngineLog::ErrorFmt("MasterLocal: {}", e.what());
            return false;
        }
    }

    bool Dictionary::LoadFromVfs(const Vfs::OverlayVfs& vfs, bool batch) {
        std::scoped_lock lock(loadMutex);
        const auto previous = currentTables.load(std::memory_order_acquire);
        auto next = std::make_shared<TranslationTables>();
        try {
            const auto entries = vfs.ListFiles("masterTrans", false);
            if (entries.empty()) {
                EngineLog::Error("MasterLocal: no masterTrans/*.json entries found in VFS.");
                return false;
            }
            for (const auto& rel : entries) {
                const size_t slash = rel.rfind('/');
                const std::string_view filename = (slash == std::string::npos)
                    ? std::string_view(rel)
                    : std::string_view(rel).substr(slash + 1);
                if (filename.size() <= 5) continue;
                const std::string_view ext = filename.substr(filename.size() - 5);
                if (ext != ".json" && ext != ".JSON") continue;
                const std::string name(filename.substr(0, filename.size() - 5));

                bool loaded = false;
                TableLocalData table{};
                try {
                    std::string bytes;
                    if (vfs.ReadFile(rel, bytes) && !bytes.empty()) {
                        loaded = LoadTable(bytes, table, batch);
                    }
                } catch (const std::exception& e) {
                    EngineLog::ErrorFmt("MasterLocal: {}: {}", rel, e.what());
                }
                if (!loaded) {
                    if (previous && previous->tables.contains(name)) {
                        EngineLog::ErrorFmt("Keeping previous master translations: {}", name);
                        return false;
                    }
                    continue;
                }
                table.Publish(next->pool);
                next->tables.emplace(name, std::move(table));
            }
            if (!next->tables.empty()) {
                currentTables.store(std::move(next), std::memory_order_release);
                return true;
            }
            return false;
        } catch (const std::exception& e) {
            EngineLog::ErrorFmt("MasterLocal: {}", e.what());
            return false;
        }
    }

    void Dictionary::Clear() noexcept {
        currentTables.store(nullptr, std::memory_order_release);
    }

    bool Dictionary::IsTranslated(std::string_view text) const {
        const auto snapshot = currentTables.load(std::memory_order_acquire);
        return snapshot && snapshot->pool.contains(text);
    }

    std::string Dictionary::GetTransString(std::string_view key, const TableLocalData& localData) const {
        if (const auto it = localData.transData.find(key); it != localData.transData.end()) {
            return std::string(it->second);
        }
        return {};
    }

    std::vector<std::string> Dictionary::GetTransArrayString(std::string_view key,
                                                             const TableLocalData& localData) const {
        if (const auto it = localData.transStrListData.find(key); it != localData.transStrListData.end()) {
            return it->second;
        }
        return {};
    }
}
