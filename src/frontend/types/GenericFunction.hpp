#pragma once

#include <algorithm>
#include <cstddef>
#include <utility>
#include <vector>

#include "semanticTypes.hpp"

namespace AOO {
    struct GenericFunction {
        using ID = SemanticTypeID;
        enum struct Match { Success, ShapeMismatch, Conflict };

        ID signature{};
        std::vector<ID> parameters;

        inline ID substitute(TypeTable& table, ID pattern, const std::vector<ID>& arguments) const {
            const auto found = std::ranges::find(parameters, pattern);
            if (found != parameters.end()) return arguments[found - parameters.begin()];
            const auto& original = table[pattern];
            if (original.parts.empty() && original.captures.empty()) return pattern;
            auto shape = original;
            if (shape.lengthParameter) {
                const auto bound = substitute(table, *shape.lengthParameter, arguments);
                if (bound == TypeTable::deferred || bound == TypeTable::error) return bound;
                if (table[bound].bits) {
                    shape.length = table[bound].bits;
                    shape.lengthParameter.reset();
                }
                else shape.lengthParameter = bound;
            }
            for (auto& part : shape.parts) {
                part = substitute(table, part, arguments);
                if (part == TypeTable::deferred || part == TypeTable::error) return part;
            }
            for (auto& capture : shape.captures) {
                capture = substitute(table, capture, arguments);
                if (capture == TypeTable::deferred || capture == TypeTable::error) return capture;
            }
            return shape == original ? pattern : table.intern(std::move(shape));
        }

        inline Match match(TypeTable& table, ID pattern, ID actual, std::vector<ID>& arguments,
            const std::vector<bool>& fixed, bool returnContext = false) const {
            if (actual == TypeTable::deferred || actual == TypeTable::inferred || actual == TypeTable::error) return Match::Success;
            const auto found = std::ranges::find(parameters, pattern);
            if (found != parameters.end()) {
                const auto slot = static_cast<std::size_t>(found - parameters.begin());
                if (fixed[slot]) return Match::Success;
                if (arguments[slot] == TypeTable::deferred) arguments[slot] = actual;
                return arguments[slot] == actual ? Match::Success : Match::Conflict;
            }
            const auto& from = table[pattern];
            const auto& to = table[actual];
            if (from.form == TypeForm::Mutable && to.form == TypeForm::Primitive && to.name == "void")
                return match(table, from.parts.front(), actual, arguments, fixed, returnContext);
            if (returnContext && to.form == TypeForm::Nullable && from.form != TypeForm::Nullable)
                return match(table, pattern, to.parts.front(), arguments, fixed, true);
            if (from.form != to.form || from.declaration != to.declaration || from.parts.size() != to.parts.size() || from.transfers != to.transfers
                || (from.form == TypeForm::Array && from.length && from.length != to.length))
                return Match::ShapeMismatch;
            if (from.parts.empty()) return pattern == actual ? Match::Success : Match::ShapeMismatch;
            if (from.form == TypeForm::ValueArgument) return pattern == actual ? Match::Success : Match::ShapeMismatch;
            if (from.lengthParameter && to.length) {
                const auto type = table[*from.lengthParameter].parts.front();
                const auto width = TypeTable::width(table[type].name);
                if (width < 64 && (*to.length >> width)) return Match::ShapeMismatch;
                const auto bound = table.valueArgument(type, *to.length);
                const auto length = match(table, *from.lengthParameter, bound, arguments, fixed);
                if (length != Match::Success) return length;
            }
            for (std::size_t i = 0; i < from.parts.size(); ++i) {
                auto child = from.parts[i];
                if (returnContext && (from.form == TypeForm::Pointer || from.form == TypeForm::Slice)
                    && table[child].form == TypeForm::Mutable && table[to.parts[i]].form != TypeForm::Mutable)
                    child = table[child].parts.front();
                const auto matched = match(table, child, to.parts[i], arguments, fixed, returnContext && from.form == TypeForm::Nullable);
                if (matched != Match::Success) return matched;
            }
            return Match::Success;
        }
    };
} // namespace AOO