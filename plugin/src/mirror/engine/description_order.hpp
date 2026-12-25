#pragma once

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

// No Unity objects here. Indices always refer to the *input* collection.
namespace GakumasLocal::DescriptionOrder {
    enum class Kind { Other, Plain };

    // A stable master row + field and the slot in that original field.
    // Unknown provenance stays empty even when neighbouring slots are known.
    struct Source {
        std::string owner;
        size_t index = 0;
    };

    struct Segment {
        Kind kind{};
        std::string text;
        bool editable = false;
        int type{}, effect{}, exam{}, category{}, position{}, step{};
        std::string target;
    };

    struct Piece {
        size_t source = 0;
        std::string replacement{}; // empty means keep the exact original object
        bool inserted = false;     // a new literal, without the source's effect or trigger ID
    };

    enum class Rule { None, Configured };

    struct Plan {
        Rule rule = Rule::None;
        std::vector<Piece> output;
        std::string names;
    };

    // Original reference objects (and their click targets) must occur once,
    // in order. Only editable text can be replaced or omitted. Moving text
    // across references is OK; reordering two references is not supported.
    inline bool Valid(const std::vector<Segment>& segments, const Plan& plan) {
        if (plan.rule == Rule::None || plan.output.empty()) return false;
        size_t next = 0;
        for (const auto& piece : plan.output) {
            if (piece.source >= segments.size()) return false;
            if (piece.inserted) {
                if (piece.replacement.empty()) return false;
                continue;
            }
            const auto& seg = segments[piece.source];
            if (seg.kind == Kind::Plain && seg.editable) continue;
            while (next < segments.size() && segments[next].kind == Kind::Plain && segments[next].editable) {
                ++next;
            }
            if (piece.source != next || !piece.replacement.empty()) return false;
            ++next;
        }
        while (next < segments.size() && segments[next].kind == Kind::Plain && segments[next].editable) {
            ++next;
        }
        return next == segments.size();
    }

    template <class Retain, class Replace>
    inline bool Project(const std::vector<Segment>& segments, const Plan& plan, Retain retain, Replace replace) {
        if (!Valid(segments, plan)) return false;
        for (const auto& piece : plan.output) {
            if (piece.replacement.empty()) retain(piece.source);
            else replace(piece.source, piece.replacement);
        }
        return true;
    }
}
