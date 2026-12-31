#pragma once

#include <algorithm>
#include <cstddef>
#include <vector>

#include "semanticTypes.hpp"

namespace AOO::Frontend {
    struct GenericFunction {
        using ID = SemanticTypeID;
        enum struct Match { Success, ShapeMismatch, Conflict };

        ID signature{};
        std::vector<ID> parameters;

        inline Match match(
            TypeTable& table,
            ID pattern,
            ID actual,
            std::vector<ID>& arguments,
            const std::vector<bool>& fixed,
            bool returnContext = false
        ) const {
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
            // A computed argument is checked after substitution, never inverted
            // to deduce the parameters mentioned in its expression.
            if (from.form == TypeForm::DependentType && from.dependentExpression->callableForm) {
                const auto kind = *from.dependentExpression->callableForm;
                if (to.form == kind || (kind == TypeForm::Function && to.form == TypeForm::Closure))
                    return matchExpandedCallable(table, from, to, arguments, fixed);
                if (to.form == TypeForm::DependentType && to.dependentExpression->callableForm == kind)
                    return match(table, from.parts.front(), to.parts.front(), arguments, fixed);
            }
            if (from.form == TypeForm::ValueExpression || from.form == TypeForm::DependentType || from.form == TypeForm::PackElement)
                return Match::Success;
            if (from.form == TypeForm::Mutable && to.form == TypeForm::Primitive && to.name == "void")
                return match(table, from.parts.front(), actual, arguments, fixed, returnContext);
            if (returnContext && to.form == TypeForm::Nullable && from.form != TypeForm::Nullable)
                return match(table, pattern, to.parts.front(), arguments, fixed, true);
            if (from.form == TypeForm::Pack && to.form == TypeForm::Pack) {
                if (from.dependentExpression) return Match::Success;
                if (const auto whole = table.identityPackExpansion(pattern))
                    return match(table, *whole, actual, arguments, fixed);
                const auto variable = [&](ID part) { return table.packExpansion(part); };
                const auto fragments = std::ranges::count_if(from.parts, variable);
                const auto expansion = std::ranges::find_if(from.parts, [&](ID part) { return table.identityPackExpansion(part).has_value(); });
                if (fragments == 1 && expansion != from.parts.end()) {
                    if (to.parts.size() + 1 < from.parts.size()) return Match::ShapeMismatch;
                    const auto first = static_cast<std::size_t>(expansion - from.parts.begin());
                    const auto count = to.parts.size() + 1 - from.parts.size();
                    for (std::size_t i = 0; i < from.parts.size(); ++i) {
                        const auto item = i == first ? table.pack(std::vector<ID>(to.parts.begin() + i, to.parts.begin() + i + count))
                            : to.parts[i < first ? i : i + count - 1];
                        const auto expected = i == first ? *table.identityPackExpansion(*expansion) : from.parts[i];
                        const auto fit = match(table, expected, item, arguments, fixed);
                        if (fit != Match::Success) return fit;
                    }
                    return Match::Success;
                }
                if (fragments) {
                    const auto first = std::ranges::find_if(from.parts, variable);
                    const auto last = std::ranges::find_if(from.parts | std::views::reverse, variable).base();
                    const auto prefix = static_cast<std::size_t>(first - from.parts.begin());
                    const auto suffix = static_cast<std::size_t>(from.parts.end() - last);
                    if (to.parts.size() < prefix + suffix) return Match::ShapeMismatch;
                    for (std::size_t i = 0; i < prefix; ++i) {
                        const auto fit = match(table, from.parts[i], to.parts[i], arguments, fixed);
                        if (fit != Match::Success) return fit;
                    }
                    for (std::size_t i = 0; i < suffix; ++i) {
                        const auto fit = match(table, last[i], to.parts[to.parts.size() - suffix + i], arguments, fixed);
                        if (fit != Match::Success) return fit;
                    }
                    return Match::Success;
                }
            }
            if (
                from.form != to.form
                || from.declaration != to.declaration
                || from.parts.size() != to.parts.size()
                || from.captures.size() != to.captures.size()
                || from.transfers != to.transfers
                || (from.form == TypeForm::Array && from.length && from.length != to.length)
            )
                return Match::ShapeMismatch;
            if (from.parts.empty()) return pattern == actual ? Match::Success : Match::ShapeMismatch;
            if (from.form == TypeForm::ValueArgument) return pattern == actual ? Match::Success : Match::ShapeMismatch;
            if (from.lengthParameter && to.length) {
                const auto type = table[*from.lengthParameter].parts.front();
                const auto width = TypeTable::width(table[type].name);
                if (width && width < 64 && (*to.length >> width)) return Match::ShapeMismatch;
                const auto bound = table.valueArgument(type, *to.length);
                const auto length = match(table, *from.lengthParameter, bound, arguments, fixed);
                if (length != Match::Success) return length;
            }
            for (std::size_t i = 0; i < from.parts.size(); ++i) {
                auto child = from.parts[i];
                if (
                    returnContext
                    && (from.form == TypeForm::Pointer || from.form == TypeForm::Slice)
                    && table[child].form == TypeForm::Mutable
                    && table[to.parts[i]].form != TypeForm::Mutable
                )
                    child = table[child].parts.front();
                const auto matched = match(table, child, to.parts[i], arguments, fixed, returnContext && from.form == TypeForm::Nullable);
                if (matched != Match::Success) return matched;
            }
            return Match::Success;
        }

    private:
        inline Match matchExpandedCallable(TypeTable& table, const SemanticType& pattern, const SemanticType& actual,
            std::vector<ID>& arguments, const std::vector<bool>& fixed) const {
            const auto returned = match(table, pattern.parts.front(), actual.parts.front(), arguments, fixed);
            if (returned != Match::Success) return returned;

            std::vector<std::optional<std::size_t>> widths(pattern.parts.size() + 1, 0);
            for (const auto& expansion : pattern.dependentExpression->callableExpansions) {
                std::optional<std::size_t> length;
                for (auto pack : expansion.packs) {
                    const auto param = std::ranges::find(parameters, pack);
                    if (param != parameters.end()) pack = arguments[param - parameters.begin()];
                    const auto known = table.knownPackLength(pack);
                    if (!known || (length && *length != *known)) {
                        length = {};
                        break;
                    }
                    length = known;
                }
                auto& width = widths[expansion.offset];
                if (width && length) *width += *length;
                else width = {};
            }

            std::size_t first = 1;
            std::size_t left = 1;
            for (; first < pattern.parts.size() && widths[first]; ++first, ++left) {
                left += *widths[first];
                if (left >= actual.parts.size()) return Match::ShapeMismatch;
                const auto fit = match(table, pattern.parts[first], actual.parts[left], arguments, fixed);
                if (fit != Match::Success) return fit;
            }
            auto right = actual.parts.size();
            for (auto last = pattern.parts.size(); last > first && widths[last];) {
                if (right <= left || *widths[last] >= right - left) return Match::ShapeMismatch;
                right -= *widths[last] + 1;
                const auto fit = match(table, pattern.parts[--last], actual.parts[right], arguments, fixed);
                if (fit != Match::Success) return fit;
            }
            return Match::Success;
        }
    };
} // namespace AOO::Frontend