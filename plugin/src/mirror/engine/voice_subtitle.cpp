#include "voice_subtitle.hpp"

#include <stdexcept>

namespace GakumasLocal::VoiceSubtitle {
    bool IsVoice(std::string_view cue) noexcept {
        return cue.starts_with("sud_vo_") && !cue.starts_with("sud_vo_adv_");
    }

    void Catalog::Load(const nlohmann::json& config) {
        showCueWhenMissing = config.value("showCueWhenMissing", false);
        lines.clear();
        if (!config.contains("subtitles")) return;
        const auto& entries = config.at("subtitles");
        if (entries.is_object()) {
            lines.reserve(entries.size());
            for (const auto& [key, value] : entries.items()) {
                lines.insert_or_assign(key, value.get<std::string>());
            }
            return;
        }
        if (!entries.is_array()) {
            throw std::runtime_error("expected subtitle rows or a cue-to-text object");
        }
        lines.reserve(entries.size());
        for (const auto& row : entries) {
            lines.insert_or_assign(
                row.at("voiceAssetId").get<std::string>(),
                row.value("text", std::string{}));
        }
    }

    std::string Catalog::Lookup(std::string_view cue) const {
        const auto found = lines.find(cue);
        if (found != lines.end()) {
            const auto& text = found->second;
            // An empty translation explicitly silences this cue, even in preview mode.
            return text.find_first_not_of(" \t\r\n") == std::string::npos ? std::string{} : text;
        }
        if (!showCueWhenMissing) return {};
        const auto home = cue.find("_home_");
        std::string result = "语音字幕测试\n";
        if (home == std::string_view::npos) {
            result.append(cue);
        } else {
            result.append(cue.substr(home + 1));
        }
        return result;
    }
}
