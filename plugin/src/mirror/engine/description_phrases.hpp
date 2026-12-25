#pragma once

#include "description_order.hpp"
#include <cstdint>
#include <limits>
#include <map>
#include <nlohmann/json.hpp>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace GakumasLocal::DescriptionOrder {
    // Only resolved enum values and UTF-8 text cross the platform boundary.
    // No effect, label, language or recipe name is built into the matcher.
    struct Phrases {
        using Json = nlohmann::json;

        struct Recipe {
            std::string name;
            std::vector<Segment> match;
            std::vector<Piece> emit;
            std::vector<Segment> before;
            std::vector<Segment> after;
            bool atStart = false;
            bool atEnd = false;
            std::uint64_t priority = 0;
        };

        std::map<int, std::vector<Recipe>> byType;
        // Positions are independent. Only identical compiled definitions share storage.
        std::vector<Recipe> definitions;
        std::map<std::string, std::map<size_t, size_t>> bySource;
        static constexpr size_t ambiguous = static_cast<size_t>(-1);
        std::set<std::string> owners;
        size_t count = 0;
        bool attributes = false;

        static Source ParseSource(const Json& value, size_t width);
        static bool Same(const Segment& a, const Segment& b, bool context = false);
        static bool Matches(const std::vector<Segment>& input, size_t i, const Recipe& r);

        template <class Resolve, class Report>
        void Load(const Json& rules, Resolve resolve, Report report, bool sourceRequired = false) {
            if (!rules.is_array()) throw std::runtime_error("expected generated rules array");
            byType.clear();
            bySource.clear();
            definitions.clear();
            owners.clear();
            count = 0;
            attributes = false;
            // Never mix unbound recipes into a source-bound file, even if
            // the file flag is absent or some individual entries are corrupt.
            if (!sourceRequired) {
                for (const auto& def : rules) {
                    if (def.contains("source")) sourceRequired = true;
                    if (def.contains("match")) {
                        for (const auto& part : def.at("match")) {
                            if (part.contains("source")) sourceRequired = true;
                        }
                    }
                    if (sourceRequired) break;
                }
            }
            std::map<std::string, int> values;
            std::map<std::string, size_t> intern;
            auto number = [&](const char* type, const std::string& field) {
                if (field.empty() || field == "Unknown") return 0;
                const auto key = std::string(type) + "." + field;
                if (auto it = values.find(key); it != values.end()) return it->second;
                const int value = resolve(type, field.c_str());
                if (!value) throw std::runtime_error("unresolved enum " + key);
                values.emplace(key, value);
                return value;
            };
            auto selectors = [&](const Json& list, bool context) {
                if (!list.is_array()) throw std::runtime_error("expected selector array");
                std::vector<Segment> parts;
                for (const auto& x : list) {
                    for (auto it = x.begin(); it != x.end(); ++it) {
                        const auto& k = it.key();
                        if (!context && parts.empty() && (k == "priority" || k == "source")) continue;
                        if (k != "type" && k != "effect" && k != "exam" && k != "target" && k != "text" &&
                            k != "category" && k != "position" && k != "step") {
                            throw std::runtime_error("unsupported selector " + k);
                        }
                    }
                    Segment s;
                    const auto kind = x.at("type").get<std::string>();
                    s.type = number("ProduceDescriptionType", kind);
                    if (!s.type) throw std::runtime_error("empty segment type");
                    s.effect = number("ProduceExamEffectType", x.value("effect", ""));
                    s.exam = number("ExamDescriptionType", x.value("exam", ""));
                    s.category = number("ProduceCardCategory", x.value("category", ""));
                    s.position = number("ProduceCardMovePositionType", x.value("position", ""));
                    s.step = number("ProduceStepType", x.value("step", ""));
                    s.target = x.value("target", "");
                    if (kind == "PlainText") {
                        s.kind = Kind::Plain;
                        s.editable = true;
                        s.text = x.at("text").get<std::string>();
                        if (!context && s.text.empty()) throw std::runtime_error("empty plain text");
                    } else if (x.contains("text")) {
                        throw std::runtime_error("reference text is dynamic");
                    }
                    parts.push_back(std::move(s));
                }
                return parts;
            };
            for (const auto& def : rules) {
                Recipe r;
                try {
                    r.name = def.at("name").get<std::string>();
                    if (r.name.empty() || !def.at("match").is_array() || def.at("match").empty() ||
                        !def.at("emit").is_array() || def.at("emit").empty()) {
                        throw std::runtime_error("empty or malformed recipe");
                    }
                    r.match = selectors(def.at("match"), false);
                    if (def.contains("before")) r.before = selectors(def.at("before"), true);
                    if (def.contains("after")) r.after = selectors(def.at("after"), true);
                    r.atStart = def.value("atStart", false);
                    r.atEnd = def.value("atEnd", false);
                    // The generator puts priority in the first selector so
                    // older DLLs skip scoped rules instead of applying them globally.
                    const auto& first = def.at("match").front();
                    if (def.contains("source")) {
                        throw std::runtime_error("source must be in the first match selector");
                    }
                    if (sourceRequired && !first.contains("source")) {
                        throw std::runtime_error("missing required source");
                    }
                    Source source;
                    if (first.contains("source")) source = ParseSource(first.at("source"), r.match.size());
                    if (first.contains("priority") && def.contains("priority")) {
                        throw std::runtime_error("duplicate priority");
                    }
                    if (first.contains("priority") || def.contains("priority")) {
                        const auto& value = (first.contains("priority") ? first : def).at("priority");
                        if (!value.is_number_integer() || (!value.is_number_unsigned() && value.get<std::int64_t>() < 0)) {
                            throw std::runtime_error("expected nonnegative integer priority");
                        }
                        r.priority = value.get<std::uint64_t>();
                    }
                    std::set<size_t> used;
                    for (const auto& v : def.at("emit")) {
                        Piece p{};
                        if (v.is_number_integer()) {
                            p.source = v.get<size_t>();
                        } else {
                            p.inserted = v.is_string();
                            if (!p.inserted) p.source = v.at("replace").get<size_t>();
                            p.replacement = (p.inserted ? v : v.at("text")).get<std::string>();
                            if (p.replacement.empty()) throw std::runtime_error("empty literal");
                        }
                        if (!p.inserted && !used.insert(p.source).second) {
                            throw std::runtime_error("duplicated input");
                        }
                        r.emit.push_back(std::move(p));
                    }
                    if (!Valid(r.match, {Rule::Configured, r.emit, r.name})) {
                        throw std::runtime_error("missing, invalid or reordered reference");
                    }
                    if (sourceRequired) {
                        // Reject outputs that still contain the entire original
                        // run. Otherwise a second display pass repeats inserts.
                        size_t run = 0;
                        for (const auto& p : r.emit) {
                            if (p.inserted || !p.replacement.empty() || p.source != run) {
                                run = 0;
                            } else if (++run == r.match.size()) {
                                throw std::runtime_error("source matches again after emit");
                            }
                        }
                    }
                    for (const auto* list : {&r.match, &r.before, &r.after}) {
                        for (const auto& s : *list) {
                            if (s.category || s.position || s.step) attributes = true;
                        }
                    }
                    if (source.owner.empty()) {
                        byType[r.match.front().type].push_back(std::move(r));
                    } else {
                        owners.insert(source.owner);
                        // Exclude just the source address. The text, filters, priority,
                        // replacement indices and literals must all agree.
                        auto body = def;
                        body.at("match").front().erase("source");
                        auto [entry, fresh] = intern.emplace(body.dump(), definitions.size());
                        if (fresh) definitions.push_back(std::move(r));
                        auto& slots = bySource[source.owner];
                        auto [pos, unique] = slots.emplace(source.index, entry->second);
                        if (!unique) pos->second = ambiguous;
                    }
                    ++count;
                } catch (const std::exception& e) {
                    report(r.name, e.what());
                }
            }
        }

        [[nodiscard]] Plan Reorder(const std::vector<Segment>& in) const;
        [[nodiscard]] Plan Reorder(const std::vector<Segment>& in, const std::vector<Source>& sources) const;
    };
}
