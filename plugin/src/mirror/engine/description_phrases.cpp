#include "description_phrases.hpp"

namespace GakumasLocal::DescriptionOrder {
    Source Phrases::ParseSource(const Json& value, size_t width) {
        if (!value.is_object() || value.size() != 4) {
            throw std::runtime_error("expected source table, key, field and start");
        }
        auto part = [](const Json& v) {
            auto s = v.get<std::string>();
            if (s.empty() || s.find('|') != std::string::npos ||
                s.find_first_not_of(" \t\n\r") == std::string::npos) {
                throw std::runtime_error("empty or ambiguous source component");
            }
            for (unsigned char ch : s) {
                if (ch < 32 || ch == 127) throw std::runtime_error("control character in source component");
            }
            return s;
        };
        Source result{part(value.at("table"))};
        const auto& key = value.at("key");
        if (!key.is_array() || key.empty()) throw std::runtime_error("expected nonempty source key array");
        for (const auto& k : key) result.owner += "|" + part(k);
        result.owner += "|" + part(value.at("field"));
        const auto& start = value.at("start");
        if (!start.is_number_integer() || (!start.is_number_unsigned() && start.get<std::int64_t>() < 0) ||
            start.get<std::uint64_t>() > static_cast<std::uint64_t>((std::numeric_limits<int>::max)()) ||
            start.get<std::uint64_t>() + width > static_cast<std::uint64_t>((std::numeric_limits<int>::max)())) {
            throw std::runtime_error("invalid source start index");
        }
        result.index = start.get<size_t>();
        return result;
    }

    bool Phrases::Same(const Segment& a, const Segment& b, bool context) {
        auto line = [](const std::string& text) {
            return text.empty() || text == "\n" || text == "\r\n";
        };
        return a.type == b.type && a.effect == b.effect && a.exam == b.exam &&
            a.category == b.category && a.position == b.position && a.step == b.step &&
            a.target == b.target && a.kind == b.kind &&
            (a.kind != Kind::Plain || a.text == b.text || (context && line(a.text) && line(b.text)));
    }

    bool Phrases::Matches(const std::vector<Segment>& input, size_t i, const Recipe& r) {
        // Context reads the original input and does not consume a slot in
        // the plan. A neighbour can therefore be reordered independently.
        if (i < r.before.size() || r.match.size() > input.size() - i) return false;
        const size_t start = i - r.before.size();
        const size_t end = i + r.match.size();
        if (r.after.size() > input.size() - end || (r.atStart && start != 0) ||
            (r.atEnd && end + r.after.size() != input.size())) {
            return false;
        }
        auto sameAt = [&](size_t offset, const std::vector<Segment>& parts, bool context) {
            for (size_t k = 0; k < parts.size(); ++k) {
                if (!Same(input[offset + k], parts[k], context)) return false;
            }
            return true;
        };
        return sameAt(i, r.match, false) && sameAt(start, r.before, true) && sameAt(end, r.after, true);
    }

    Plan Phrases::Reorder(const std::vector<Segment>& in) const {
        return Reorder(in, {});
    }

    Plan Phrases::Reorder(const std::vector<Segment>& in, const std::vector<Source>& sources) const {
        Plan result;
        if (!bySource.empty() && sources.size() != in.size()) return result;
        size_t cursor = 0;
        for (size_t i = 0; i < in.size(); ++i) {
            std::span<const Recipe> alternatives;
            if (!bySource.empty()) {
                if (sources[i].owner.empty()) continue;
                auto owner = bySource.find(sources[i].owner);
                if (owner == bySource.end()) continue;
                auto slot = owner->second.find(sources[i].index);
                if (slot == owner->second.end() || slot->second == ambiguous) continue;
                alternatives = std::span<const Recipe>(&definitions.at(slot->second), 1);
            } else {
                auto group = byType.find(in[i].type);
                if (group == byType.end()) continue;
                alternatives = group->second;
            }
            const Recipe* winner = nullptr;
            bool tied = false;
            for (const auto& r : alternatives) {
                if (!Matches(in, i, r)) continue;
                if (!bySource.empty()) {
                    // The game can group pieces from unrelated descriptions
                    // into one list. Never infer origin from text or offset.
                    bool continuous = true;
                    for (size_t k = 1; k < r.match.size(); ++k) {
                        if (sources[i + k].owner != sources[i].owner ||
                            sources[i + k].index != sources[i].index + k) {
                            continuous = false;
                            break;
                        }
                    }
                    if (!continuous) continue;
                }
                // A context-dependent label can look like plain text. It can
                // anchor a match only if the exact object survives once.
                bool safe = true;
                for (size_t k = 0; k < r.match.size() && safe; ++k) {
                    const auto& obj = in[i + k];
                    if (obj.kind != Kind::Plain || obj.editable) continue;
                    safe = false;
                    for (const auto& piece : r.emit) {
                        if (piece.source == k && piece.replacement.empty()) {
                            safe = true;
                            break;
                        }
                    }
                }
                if (!safe) continue;
                // Only alternatives covering exactly the same input span
                // compete by priority. Fail closed on all other overlaps.
                if (i < cursor || (winner && winner->match.size() != r.match.size())) return {};
                if (!winner || r.priority > winner->priority) {
                    winner = &r;
                    tied = false;
                } else if (r.priority == winner->priority) {
                    tied = true;
                }
            }
            if (!winner) continue;
            if (tied) return {};
            result.rule = Rule::Configured;
            if (!result.names.empty()) result.names += ",";
            result.names += winner->name;
            while (cursor < i) result.output.push_back({cursor++});
            for (const auto& piece : winner->emit) {
                result.output.push_back({i + piece.source, piece.replacement, piece.inserted});
            }
            cursor = i + winner->match.size();
        }
        if (result.rule != Rule::None) {
            while (cursor < in.size()) result.output.push_back({cursor++});
        }
        return result;
    }
}
