#pragma once

#include <algorithm>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "syntax/ast.hpp"

namespace AOO::Frontend {
    class UnusedImportEdits {
        const Interner& names;
        std::string_view source;

        inline std::string_view text(SourceRange range) const {
            return source.substr(range.begin, range.end - range.begin);
        }

        static inline std::optional<SourceRange> range(const ImportBranch& branch) {
            return std::visit([](const auto& part) -> std::optional<SourceRange> {
                if constexpr (requires { part.at; }) return part.at.source;
                else return {};
            }, branch.syntax);
        }

        inline bool exclusion(const ImportBranch& part) const {
            const auto* name = std::get_if<ImportName>(&part.syntax);
            return name && name->alias && names.text(name->alias->symbol) == "void";
        }

        // A missing replacement leaves the original text in place. An empty
        // replacement removes the branch and can in turn empty its parent.
        inline std::optional<std::string> rewrite(const ImportBranch& branch,
            const std::set<SourceRange>& remove) const {
            if (const auto* item = std::get_if<ImportName>(&branch.syntax)) {
                if (item->children.empty()) {
                    if (item->path.empty()) return {};
                    const auto at = item->alias ? item->alias->at.source : item->path.back().at.source;
                    return remove.contains(at) ? std::optional{std::string{}} : std::nullopt;
                }
                auto result = std::string(text(item->at.source));
                bool changed = false;
                for (const auto& child : item->children | std::views::reverse) {
                    const auto at = range(child);
                    if (!at) continue;
                    if (const auto edited = rewrite(child, remove)) {
                        if (edited->empty()) return std::string{};
                        result.replace(at->begin - item->at.source.begin, at->end - at->begin, *edited);
                        changed = true;
                    }
                }
                if (changed) return result;
                return {};
            }
            if (const auto* star = std::get_if<ImportWildcard>(&branch.syntax))
                return remove.contains(star->at.source) ? std::optional{std::string{}} : std::nullopt;
            const auto* group = std::get_if<ImportGroup>(&branch.syntax);
            if (!group || group->branches.empty()) return {};
            std::vector<std::string> remaining;
            bool changed = false;
            const bool removedStar = std::ranges::any_of(group->branches, [&](const auto& child) {
                const auto* star = std::get_if<ImportWildcard>(&child.syntax);
                return star && remove.contains(star->at.source);
            });
            const bool hasStar = !removedStar && std::ranges::any_of(group->branches, [](const auto& child) {
                return std::holds_alternative<ImportWildcard>(child.syntax);
            });
            for (const auto& child : group->branches) {
                const auto at = range(child);
                if (!at) return {};
                if (removedStar && exclusion(child)) {
                    changed = true;
                    continue;
                }
                // An aliased name also excludes its original spelling from
                // the wildcard. Retain that exclusion while the wildcard stays.
                if (const auto* alias = std::get_if<ImportName>(&child.syntax);
                    hasStar && alias && alias->alias && remove.contains(alias->alias->at.source)) {
                    const auto atAlias = alias->alias->at.source;
                    auto item = std::string(text(*at));
                    item.replace(atAlias.begin - at->begin, atAlias.end - atAlias.begin, "void");
                    remaining.push_back(std::move(item));
                    changed = true;
                    continue;
                }
                if (const auto edited = rewrite(child, remove)) {
                    changed = true;
                    if (!edited->empty()) remaining.push_back(*edited);
                } else remaining.emplace_back(text(*at));
            }
            if (!changed) return {};
            if (remaining.empty()) return std::string{};
            if (remaining.size() == 1) return remaining.front();
            std::string result = "{";
            bool first = true;
            for (const auto& item : remaining) {
                if (!std::exchange(first, false)) result += ", ";
                result += item;
            }
            return result + "}";
        }

        inline DiagnosticEdit removeLine(SourceRange at) const {
            const auto before = at.begin ? source.rfind('\n', at.begin - 1) : source.npos;
            const auto start = before == source.npos ? 0 : before + 1;
            const auto after = source.find('\n', at.end);
            const auto end = after == source.npos ? source.size() : after + 1;
            const auto blank = [](std::string_view line) { return line.find_first_not_of(" \t\r\n") == line.npos; };
            auto tail = source.substr(at.end, end - at.end);
            const auto next = tail.find_first_not_of(" \t\r\n");
            if (blank(source.substr(start, at.begin - start)) && (next == tail.npos || tail.substr(next).starts_with("//")))
                return {{at.file, start, end}, {}};
            return {at, {}};
        }

    public:
        inline UnusedImportEdits(const Interner& names, std::string_view source) : names(names), source(source) {}

        inline std::optional<DiagnosticEdit> make(const ASTNode<DeclSyntax>& node, const ImportDecl& import,
            const std::set<SourceRange>& remove) const {
            if (import.reexport || import.ownExport || import.root.empty()) return {};
            if (!import.tail) {
                const auto at = import.alias ? import.alias->at.source : import.root.back().at.source;
                if (remove.contains(at)) return removeLine(node.source);
                return {};
            }
            const auto edit = rewrite(*import.tail, remove);
            if (!edit) return {};
            const auto at = range(*import.tail);
            if (!at) return {};
            if (edit->empty()) return removeLine(node.source);
            // Comments within a branch being kept are included in its text.
            // Refuse a replacement that would also erase inter-branch comments.
            const auto original = text(*at);
            const auto occurrences = [](std::string_view text, std::string_view marker) {
                std::size_t count = 0;
                for (std::size_t pos = 0; (pos = text.find(marker, pos)) != text.npos; pos += marker.size()) ++count;
                return count;
            };
            for (auto marker : {std::string_view("//"), std::string_view("/*")}) {
                if (occurrences(original, marker) != occurrences(*edit, marker)) return {};
            }
            return DiagnosticEdit{*at, *edit};
        }
    };
} // namespace AOO::Frontend