#include "local.hpp"

#include "engine_log.hpp"
#include "string_parser.hpp"
#include <algorithm>
#include <cctype>
#include <fstream>
#include <nlohmann/json.hpp>
#include <ranges>
#include <regex>
#include <unordered_set>

namespace GakumasLocal::Local {
    namespace {
        bool IsAsciiSpace(char ch) noexcept {
            return std::isspace(static_cast<unsigned char>(ch)) != 0;
        }

        bool IsAllSpace(std::string_view str) noexcept {
            return std::all_of(str.begin(), str.end(), IsAsciiSpace);
        }

        std::string Trim(std::string_view str) {
            auto start = std::find_if_not(str.begin(), str.end(), IsAsciiSpace);
            auto end = std::find_if_not(str.rbegin(), str.rend(), IsAsciiSpace).base();
            if (start < end) {
                return std::string(start, end);
            }
            return {};
        }

        std::string ToLowerAscii(std::string_view str) {
            std::string lower(str);
            std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
            return lower;
        }

        std::string FindInMapIgnoreSpace(std::string_view key, const TextMap<std::string>& searchMap) {
            auto front = std::find_if_not(key.begin(), key.end(), IsAsciiSpace);
            auto back = std::find_if_not(key.rbegin(), key.rend(), IsAsciiSpace).base();
            if (front >= back) return {};

            const std::string_view trimmed(front, back);
            if (const auto it = searchMap.find(trimmed); it != searchMap.end()) {
                std::string result;
                result.reserve(static_cast<size_t>(front - key.begin()) + it->second.size() +
                               static_cast<size_t>(key.end() - back));
                result.append(key.begin(), front);
                result.append(it->second);
                result.append(back, key.end());
                return result;
            }
            return {};
        }

        bool ReplaceString(std::string* str, std::string_view oldSubstr, std::string_view newSubstr) {
            const size_t pos = str->find(oldSubstr);
            if (pos != std::string::npos) {
                str->replace(pos, oldSubstr.length(), newSubstr);
                return true;
            }
            return false;
        }

        struct DictionaryBuilder {
            TextMap<std::string> genericSplitText;
            TextSet translatedText;
            bool failed = false;

            void ParseJsonStringToMap(std::string_view sourceName, std::string_view fileContent,
                                      TextMap<std::string>& dict,
                                      bool insertToTranslated = false, bool needClearDict = true,
                                      bool needCheckSplitPrefix = false) {
                try {
                    if (needClearDict) {
                        dict.clear();
                    }
                    auto fileData = nlohmann::json::parse(fileContent);
                    for (auto& [key, rawValue] : fileData.items()) {
                        const std::string value = rawValue.get<std::string>();
                        if (needCheckSplitPrefix && key.starts_with(splitTextPrefix) &&
                            value.starts_with(splitTextPrefix)) {
                            constexpr size_t prefixLen = splitTextPrefix.size();
                            const auto splitValue = value.substr(prefixLen);
                            genericSplitText[key.substr(prefixLen)] = splitValue;
                            if (insertToTranslated) translatedText.emplace(splitValue);
                        } else {
                            dict[key] = value;
                            if (insertToTranslated) translatedText.emplace(value);
                        }
                    }
                } catch (const std::exception& e) {
                    failed = true;
                    EngineLog::ErrorFmt("Load {} failed: {}", sourceName, e.what());
                }
            }

            void LoadJsonDataToMap(const std::filesystem::path& filePath, TextMap<std::string>& dict,
                                   bool insertToTranslated = false, bool needClearDict = true,
                                   bool needCheckSplitPrefix = false) {
                std::error_code ec;
                if (!std::filesystem::exists(filePath, ec) || ec) return;
                std::ifstream file(filePath, std::ios::binary);
                if (!file.is_open()) {
                    failed = true;
                    EngineLog::ErrorFmt("Load {} failed.", Misc::ToUTF8(filePath.wstring()));
                    return;
                }
                std::string fileContent((std::istreambuf_iterator<char>(file)),
                                        std::istreambuf_iterator<char>());
                file.close();
                ParseJsonStringToMap(
                    Misc::ToUTF8(filePath.wstring()), fileContent, dict,
                    insertToTranslated, needClearDict, needCheckSplitPrefix);
            }

            void LoadVfsJsonToMap(const Vfs::OverlayVfs& vfs, std::string_view relPath,
                                  TextMap<std::string>& dict,
                                  bool insertToTranslated = false, bool needClearDict = true,
                                  bool needCheckSplitPrefix = false) {
                std::string fileContent;
                if (!vfs.ReadFile(relPath, fileContent)) return;
                ParseJsonStringToMap(
                    relPath, fileContent, dict,
                    insertToTranslated, needClearDict, needCheckSplitPrefix);
            }
        };

        bool HasUnsafeLeadingSeparator(std::string_view raw) noexcept {
            return !raw.empty() && (raw.front() == '/' || raw.front() == '\\');
        }

        std::string NormalizeResourceKey(std::string_view raw) {
            std::string normalized;
            normalized.reserve(raw.size());
            for (char c : raw) {
                if (c == '\\') {
                    normalized.push_back('/');
                } else {
                    normalized.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
                }
            }
            return normalized;
        }

        bool IsSafeRelativePath(std::string_view normalized) noexcept {
            if (normalized.empty()) return false;
            if (normalized.front() == '/') return false;
            if (normalized.find(':') != std::string_view::npos) return false;
            size_t start = 0;
            while (start <= normalized.size()) {
                const size_t slash = normalized.find('/', start);
                const std::string_view part = (slash == std::string_view::npos)
                    ? normalized.substr(start)
                    : normalized.substr(start, slash - start);
                if (part == "..") return false;
                if (slash == std::string_view::npos) break;
                start = slash + 1;
            }
            return true;
        }
    }

    bool IsPureStringValue(std::string_view str) noexcept {
        static const std::unordered_set<char> notDeeds = {
            '0', '1', '2', '3', '4', '5', '6', '7', '8', '9', ':',
            '/', ' ', '.', '%', ',', '+', '-', 'x', '\n'
        };
        for (char c : str) {
            if (!notDeeds.contains(c)) {
                return false;
            }
        }
        return true;
    }

    std::vector<std::string> SplitByTags(const std::string& origText) {
        static const std::regex tagsRe("<.*?>(.*?)</.*?>");
        std::string text = origText;
        std::smatch match;
        std::vector<std::string> ret{};
        std::string lastSuffix;
        while (std::regex_search(text, match, tagsRe)) {
            const auto tagValue = match[1].str();
            if (IsPureStringValue(tagValue)) {
                ret.push_back(match.prefix().str());
                lastSuffix = match.suffix().str();
            }
            text = match.suffix().str();
        }
        if (!lastSuffix.empty()) {
            ret.push_back(lastSuffix);
        }
        return ret;
    }

    void ProcessGenericTextLabels(TextMap<std::string>& genericText) {
        TextMap<std::string> appendsText{};
        for (const auto& [origKey, transValue] : genericText) {
            const auto origContents = SplitByTags(origKey);
            if (origContents.empty()) continue;
            const auto translatedContents = SplitByTags(transValue);
            if (origContents.size() == translatedContents.size()) {
                for (auto&& [orig, trans] : std::ranges::views::zip(origContents, translatedContents)) {
                    appendsText.emplace(orig, trans);
                }
            }
        }
        genericText.insert(appendsText.begin(), appendsText.end());
    }

    void ReplaceNumberComma(std::string* orig) {
        if (!orig || !orig->contains("\xEF\xBC\x8C")) return;
        std::string newStr = *orig;
        ReplaceString(&newStr, "\xEF\xBC\x8C", ",");
        if (IsPureStringValue(newStr)) {
            *orig = std::move(newStr);
        }
    }

    SplitTagsTranslationStat GetSplitTagsTranslationFull(
        std::string_view origTextIn,
        const TextMap<std::string>& genericSplitText,
        std::string* newText,
        std::vector<std::string>* unTransResultRet) {
        static const std::unordered_set<char16_t> splitFlags = {
            u'0', u'1', u'2', u'3', u'4', u'5',
            u'6', u'7', u'8', u'9', u'+', u'＋',
            u'-', u'－', u'%', u'％', u'【', u'】',
            u'.', u':', u'：', u'×'
        };

        const auto origText = Misc::ToUTF16(origTextIn);
        bool isInTag = false;
        std::vector<std::string> waitingReplaceTexts{};
        std::u16string currentWaitingReplaceText;

        auto flushWaiting = [&] {
            if (!currentWaitingReplaceText.empty()) {
                waitingReplaceTexts.push_back(Trim(Misc::ToUTF8(currentWaitingReplaceText)));
                currentWaitingReplaceText.clear();
            }
        };

        for (char16_t currChar : origText) {
            if (currChar == u'<') {
                isInTag = true;
            }
            if (currChar == u'>') {
                isInTag = false;
                flushWaiting();
                continue;
            }
            if (isInTag) {
                flushWaiting();
                continue;
            }
            if (!splitFlags.contains(currChar)) {
                currentWaitingReplaceText.push_back(currChar);
            } else {
                flushWaiting();
            }
        }
        if (waitingReplaceTexts.empty()) {
            if (currentWaitingReplaceText.empty()) {
                return SplitTagsTranslationStat::NO_SPLIT_AND_EMPTY;
            }
            if (!(!origText.empty() && splitFlags.contains(origText[0]))) {
                return SplitTagsTranslationStat::NO_SPLIT;
            }
        }
        flushWaiting();

        *newText = origTextIn;
        bool hasTrans = false;
        bool hasNotTrans = false;
        if (!waitingReplaceTexts.empty()) {
            for (const auto& part : waitingReplaceTexts) {
                if (IsAllSpace(part)) continue;
                std::string searchResult = FindInMapIgnoreSpace(part, genericSplitText);
                if (!searchResult.empty()) {
                    ReplaceNumberComma(&searchResult);
                    ReplaceString(newText, part, searchResult);
                    hasTrans = true;
                } else {
                    if (unTransResultRet) {
                        unTransResultRet->emplace_back(Trim(part));
                    }
                    hasNotTrans = true;
                }
            }
            if (hasTrans && hasNotTrans) return SplitTagsTranslationStat::PART_TRANS;
            if (hasTrans && !hasNotTrans) return SplitTagsTranslationStat::FULL_TRANS;
            return SplitTagsTranslationStat::NO_TRANS;
        }
        return SplitTagsTranslationStat::NO_TRANS;
    }

    bool TextDictionary::Load(const std::filesystem::path& basePath) {
        return LoadFromLocalFiles(basePath / "local-files");
    }

    bool TextDictionary::LoadFromLocalFiles(const std::filesystem::path& localFilesDir) {
        const auto localizationFile = localFilesDir / "localization.json";
        const auto genericFile = localFilesDir / "generic.json";
        const auto genericSplitFile = localFilesDir / "generic.split.json";
        const auto genericDir = localFilesDir / "genericTrans";

        std::error_code ec;
        if (!std::filesystem::is_regular_file(localizationFile, ec) || ec) {
            EngineLog::ErrorFmt("localizationFile: {} not found.", Misc::ToUTF8(localizationFile.wstring()));
            return false;
        }

        std::scoped_lock loadLock(loadMutex);
        DictionaryBuilder builder;
        auto next = std::make_shared<Snapshot>();

        builder.LoadJsonDataToMap(localizationFile, next->i18nData, true);
        EngineLog::InfoFmt("{} localization items loaded.", next->i18nData.size());

        builder.LoadJsonDataToMap(genericFile, next->genericText, true, true, true);
        builder.genericSplitText.clear();
        next->genericFmtText.clear();
        builder.LoadJsonDataToMap(genericSplitFile, builder.genericSplitText, true, true, true);

        ec.clear();
        if (std::filesystem::is_directory(genericDir, ec) && !ec) {
            for (const auto& entry : std::filesystem::recursive_directory_iterator(genericDir, ec)) {
                if (ec) break;
                std::error_code fileEc;
                if (!entry.is_regular_file(fileEc) || fileEc) continue;
                const auto& currFile = entry.path();
                // These files have dedicated loaders. Card IDs must never become UI translations.
                if (currFile.filename() == "home_voice_subtitles.json" ||
                    currFile.filename() == "pCardTypes.json") continue;
                if (ToLowerAscii(Misc::ToUTF8(currFile.extension().wstring())) == ".json") {
                    const std::string fileName = Misc::ToUTF8(currFile.filename().wstring());
                    if (fileName.ends_with(".split.json")) {
                        builder.LoadJsonDataToMap(currFile, builder.genericSplitText, true, false, true);
                    }
                    // Upstream quirk preserved intentionally: missing 'else' causes *.split.json
                    // inside genericTrans/ to be loaded into genericText as well.
                    if (fileName.ends_with(".fmt.json")) {
                        builder.LoadJsonDataToMap(currFile, next->genericFmtText, true, false, false);
                    } else {
                        builder.LoadJsonDataToMap(currFile, next->genericText, true, false, true);
                    }
                }
            }
        }

        ProcessGenericTextLabels(next->genericText);
        EngineLog::InfoFmt("{} generic text items loaded.", next->genericText.size());

        const auto previous = current.load(std::memory_order_acquire);
        if ((builder.failed && previous && !previous->i18nData.empty()) || next->i18nData.empty()) {
            return false;
        }

        next->genericSplitText = std::move(builder.genericSplitText);
        next->translatedText = std::move(builder.translatedText);
        current.store(std::move(next), std::memory_order_release);
        return true;
    }

    bool TextDictionary::LoadFromVfs(const Vfs::OverlayVfs& vfs) {
        if (!vfs.Exists("localization.json")) {
            EngineLog::Error("localization.json not found in VFS.");
            return false;
        }

        std::scoped_lock loadLock(loadMutex);
        DictionaryBuilder builder;
        auto next = std::make_shared<Snapshot>();

        builder.LoadVfsJsonToMap(vfs, "localization.json", next->i18nData, true);
        EngineLog::InfoFmt("{} localization items loaded.", next->i18nData.size());

        builder.LoadVfsJsonToMap(vfs, "generic.json", next->genericText, true, true, true);
        builder.genericSplitText.clear();
        next->genericFmtText.clear();
        builder.LoadVfsJsonToMap(vfs, "generic.split.json", builder.genericSplitText, true, true, true);

        const auto genericFiles = vfs.ListFiles("genericTrans", true);
        for (const auto& rel : genericFiles) {
            const size_t slash = rel.rfind('/');
            const std::string_view fileName = (slash == std::string::npos)
                ? std::string_view(rel)
                : std::string_view(rel).substr(slash + 1);
            if (fileName == "home_voice_subtitles.json" || fileName == "pCardTypes.json") continue;
            const std::string lowerName = ToLowerAscii(fileName);
            if (!lowerName.ends_with(".json")) continue;
            if (lowerName.ends_with(".split.json")) {
                builder.LoadVfsJsonToMap(vfs, rel, builder.genericSplitText, true, false, true);
            }
            if (lowerName.ends_with(".fmt.json")) {
                builder.LoadVfsJsonToMap(vfs, rel, next->genericFmtText, true, false, false);
            } else {
                builder.LoadVfsJsonToMap(vfs, rel, next->genericText, true, false, true);
            }
        }

        ProcessGenericTextLabels(next->genericText);
        EngineLog::InfoFmt("{} generic text items loaded.", next->genericText.size());

        const auto previous = current.load(std::memory_order_acquire);
        if ((builder.failed && previous && !previous->i18nData.empty()) || next->i18nData.empty()) {
            return false;
        }

        next->genericSplitText = std::move(builder.genericSplitText);
        next->translatedText = std::move(builder.translatedText);
        current.store(std::move(next), std::memory_order_release);
        return true;
    }

    void TextDictionary::Clear() noexcept {
        current.store(nullptr, std::memory_order_release);
    }

    bool TextDictionary::IsTranslated(std::string_view text) const {
        const auto snapshot = current.load(std::memory_order_acquire);
        if (snapshot && snapshot->translatedText.contains(text)) {
            return true;
        }
        const auto external = externalTranslated.load(std::memory_order_acquire);
        return external ? external(text) : false;
    }

    bool TextDictionary::GetI18n(std::string_view key, std::string* ret) const {
        const auto snapshot = current.load(std::memory_order_acquire);
        if (!snapshot) return false;
        if (const auto iter = snapshot->i18nData.find(key); iter != snapshot->i18nData.end()) {
            *ret = iter->second;
            return true;
        }
        return false;
    }

    bool TextDictionary::GetGenericText(std::string_view origText, std::string* newStr) const {
        const auto snapshot = current.load(std::memory_order_acquire);
        if (!snapshot) return false;

        // 1. Exact match
        if (const auto iter = snapshot->genericText.find(origText); iter != snapshot->genericText.end()) {
            *newStr = iter->second;
            return true;
        }

        // 2. Skip already translated text
        if (snapshot->translatedText.contains(origText)) {
            return false;
        }
        if (const auto external = externalTranslated.load(std::memory_order_acquire);
            external && external(origText)) {
            return false;
        }

        // 3. Upgrade card '+' suffix match
        // LOCAL PATCH: Fast ends_with('+') precheck avoids unnecessary lookup for non-upgraded strings.
        if (origText.ends_with('+')) {
            if (const auto plusPos = origText.find_last_not_of('+'); plusPos != std::string_view::npos) {
                const auto noPlusText = origText.substr(0, plusPos + 1);
                if (const auto iter = snapshot->genericText.find(noPlusText);
                    iter != snapshot->genericText.end()) {
                    const size_t plusCount = origText.length() - (plusPos + 1);
                    newStr->reserve(iter->second.size() + plusCount);
                    *newStr = iter->second;
                    newStr->append(plusCount, '+');
                    return true;
                }
            }
        }

        // 4. Format template match
        const auto fmtText = StringParser::ParseItems::parse(origText, false);
        if (fmtText.isValid) {
            const auto fmtStr = fmtText.ToFmtString();
            if (const auto it = snapshot->genericFmtText.find(fmtStr);
                it != snapshot->genericFmtText.end()) {
                auto newRet = fmtText.MergeText(it->second);
                if (!newRet.empty()) {
                    *newStr = std::move(newRet);
                    return true;
                }
            }
        }

        // 5. Split tag/number match
        // LOCAL PATCH: Pass nullptr for unTransResultRet to skip unused allocations when dump mode is off.
        const auto splitTransStat = GetSplitTagsTranslationFull(
            origText, snapshot->genericSplitText, newStr, nullptr);
        switch (splitTransStat) {
            case SplitTagsTranslationStat::FULL_TRANS:
            case SplitTagsTranslationStat::PART_TRANS:
                return true;
            case SplitTagsTranslationStat::NO_SPLIT_AND_EMPTY:
            case SplitTagsTranslationStat::NO_SPLIT:
            case SplitTagsTranslationStat::NO_TRANS:
                return false;
        }
        return false;
    }

    std::size_t ResourceIndex::Build(const std::filesystem::path& localFilesDir) {
        std::scoped_lock lock(buildMutex);
        auto next = std::make_shared<Snapshot>();
        next->resourceDir = localFilesDir / "resource";

        std::error_code ec;
        if (!std::filesystem::is_directory(next->resourceDir, ec) || ec) {
            current.store(std::move(next), std::memory_order_release);
            return 0;
        }

        for (const auto& entry : std::filesystem::recursive_directory_iterator(next->resourceDir, ec)) {
            if (ec) break;
            std::error_code fileEc;
            if (!entry.is_regular_file(fileEc) || fileEc) continue;
            const auto rel = std::filesystem::relative(entry.path(), next->resourceDir, fileEc);
            if (fileEc) continue;
            auto normalized = NormalizeResourceKey(Misc::ToUTF8(rel.wstring()));
            if (!normalized.empty() && IsSafeRelativePath(normalized)) {
                next->files.emplace(std::move(normalized));
            }
        }

        const std::size_t count = next->files.size();
        current.store(std::move(next), std::memory_order_release);
        return count;
    }

    std::size_t ResourceIndex::BuildFromVfs(const std::shared_ptr<const Vfs::OverlayVfs>& vfs) {
        std::scoped_lock lock(buildMutex);
        auto next = std::make_shared<Snapshot>();
        next->vfs = vfs;
        if (!vfs) {
            current.store(std::move(next), std::memory_order_release);
            return 0;
        }

        const auto entries = vfs->ListFiles("resource", true);
        next->files.reserve(entries.size());
        constexpr std::string_view kPrefix = "resource/";
        for (const auto& rel : entries) {
            const std::string normalized = NormalizeResourceKey(rel);
            if (!normalized.starts_with(kPrefix)) continue;
            const std::string sub = normalized.substr(kPrefix.size());
            if (!sub.empty() && IsSafeRelativePath(sub)) {
                next->files.emplace(sub);
            }
        }

        const std::size_t count = next->files.size();
        current.store(std::move(next), std::memory_order_release);
        return count;
    }

    void ResourceIndex::Clear() noexcept {
        current.store(nullptr, std::memory_order_release);
    }

    bool ResourceIndex::Contains(std::string_view name) const {
        const auto snapshot = current.load(std::memory_order_acquire);
        if (!snapshot || snapshot->files.empty() || HasUnsafeLeadingSeparator(name)) return false;
        const auto normalized = NormalizeResourceKey(name);
        if (!IsSafeRelativePath(normalized)) return false;
        return snapshot->files.contains(normalized);
    }

    bool ResourceIndex::ReadResourceText(std::string_view name, std::string* ret) const {
        const auto snapshot = current.load(std::memory_order_acquire);
        if (!snapshot || !ret || HasUnsafeLeadingSeparator(name)) return false;
        const auto normalized = NormalizeResourceKey(name);
        if (!IsSafeRelativePath(normalized)) return false;
        if (!snapshot->files.contains(normalized)) return false;

        if (snapshot->vfs) {
            return snapshot->vfs->ReadFile("resource/" + normalized, *ret);
        }

        try {
            const auto targetFilePath = snapshot->resourceDir / std::filesystem::path(Misc::ToUTF16(normalized));
            std::ifstream file(targetFilePath, std::ios::binary);
            if (!file.is_open()) return false;
            std::string content((std::istreambuf_iterator<char>(file)),
                                std::istreambuf_iterator<char>());
            *ret = std::move(content);
            return true;
        } catch (const std::exception&) {
            EngineLog::ErrorFmt("read file: {} failed.", name);
            return false;
        }
    }
}
