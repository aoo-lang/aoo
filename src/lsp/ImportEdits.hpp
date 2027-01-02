#pragma once

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>

#include <llvm/ADT/STLFunctionalExtras.h>
#include <llvm/ADT/StringRef.h>

#include "AnalysisSession.hpp"

namespace AOO::LSP {
    struct ImportEdits {
        struct Edit { std::size_t begin, end; std::string text; };
        using Path = std::pair<std::string, std::string>;

        const Boot::AnalysisSession& session;
        const Frontend::AST& ast;
        std::string_view source;
        llvm::function_ref<std::size_t(std::size_t)> offset = {};

        inline std::string word(Frontend::Symbol symbol) const { return std::string(session.names.text(symbol)); }

        inline std::size_t originalOffset(std::size_t at) const { return offset ? offset(at) : at; }

        inline std::string modulePath(Frontend::ModuleID id) const {
            std::string path;
            for (auto next = std::optional{id}; next; next = session.graph.modules[next->index].parent) {
                const auto& part = session.graph.modules[next->index];
                if (part.name) path.insert(0, word(*part.name) + ":");
            }
            return path;
        }

        inline std::optional<Path> exportedName(Frontend::DeclarationRef ref,
            llvm::function_ref<bool(Frontend::Symbol)> locallyBound) const {
            const auto& graph = session.graph;
            const auto& scope = graph.files.at(ast.file);
            const auto wanted = graph.blockOwner(ref);
            const auto visibility = graph.visibilityOf(wanted);
            if (visibility == Frontend::Visibility::Private) return {};
            std::optional<Path> best;
            for (std::size_t i = 1; i < graph.modules.size(); ++i) {
                const auto& module = graph.modules[i];
                const auto path = modulePath({i});
                const auto consider = [&](Frontend::Symbol symbol, bool sameModule) {
                    const auto selected = module.lookupPathStep(symbol, sameModule, true);
                    const auto* binding = std::get_if<Frontend::ModuleBinding>(&selected);
                    const auto* from = binding ? std::get_if<Frontend::DeclarationRef>(binding) : nullptr;
                    if (!from || graph.blockOwner(*from) != wanted) return;
                    if (scope.names.contains(symbol) || scope.imports.contains(symbol)
                        || scope.invalidImports.contains(symbol) || locallyBound(symbol)) return;
                    const auto name = word(symbol);
                    if (!best || std::tuple{path.size() + name.size(), path, name}
                        < std::tuple{best->first.size() + best->second.size(), best->first, best->second}) best = {path, name};
                };
                if (i == scope.module.index && graph.files.at(wanted.file).module == scope.module
                    && visibility == Frontend::Visibility::Public)
                    for (const auto& [symbol, binding] : module.names) consider(symbol, true);
                for (const auto& [symbol, bindings] : module.exports) consider(symbol, false);
            }
            return best;
        }

        inline std::optional<Edit> addImport(std::string_view prefix, std::string_view name) const {
            std::size_t insert = 0;
            bool hasImport = false;
            const auto bytes = source;
            const std::string newline = bytes.contains("\r\n") ? "\r\n" : "\n";
            if (ast.module) {
                const auto finish = originalOffset(ast.module->at.source.end);
                const auto remaining = llvm::StringRef(bytes.substr(finish)).ltrim();
                insert = remaining.starts_with(";") ? bytes.size() - remaining.size() + 1 : finish;
            }
            std::string path = std::string(prefix);
            if (!path.empty() && path.back() == ':') path.pop_back();
            const auto merge = [&](this const auto& merge, const Frontend::ImportBranch& branch, const std::string& base) -> std::optional<Edit> {
                if (const auto* group = std::get_if<Frontend::ImportGroup>(&branch.syntax)) {
                    if (base == path && group->errors.empty()) {
                        // Explicit entries in a wildcard group must rename or exclude a name.
                        if (std::ranges::any_of(group->branches, [](const auto& child) {
                            return std::holds_alternative<Frontend::ImportWildcard>(child.syntax);
                        })) return {};
                        if (group->branches.size() == 1) {
                            if (const auto* leaf = std::get_if<Frontend::ImportName>(&group->branches.front().syntax)) {
                                const auto at = originalOffset(leaf->at.source.end);
                                return Edit{at, at, ", " + std::string(name)};
                            }
                        }
                        const auto at = originalOffset(group->at.source.begin) + 1;
                        return Edit{at, at, std::string(name) + (group->branches.empty() ? "" : ", ")};
                    }
                    for (const auto& child : group->branches) if (auto edit = merge(child, base)) return edit;
                }
                if (const auto* leaf = std::get_if<Frontend::ImportName>(&branch.syntax);
                    leaf && !leaf->path.empty() && leaf->errors.empty()) {
                    auto parent = base;
                    for (std::size_t i = 0; i + 1 < leaf->path.size(); ++i)
                        parent += ":" + word(leaf->path[i].symbol);
                    const auto& last = leaf->path.back();
                    if (leaf->children.empty() && parent == path) {
                        const auto first = originalOffset(last.at.source.begin);
                        const auto end = originalOffset(leaf->at.source.end);
                        const auto original = bytes.substr(first, end - first);
                        return Edit{first, end, "{" + std::string(original) + ", " + std::string(name) + "}"};
                    }
                    parent += ":" + word(last.symbol);
                    for (const auto& child : leaf->children) if (auto edit = merge(child, parent)) return edit;
                }
                return {};
            };
            for (const auto& node : ast.decls) {
                const auto* import = std::get_if<Frontend::ImportDecl>(&node.syntax);
                if (!import || import->reexport) continue;
                hasImport = true;
                insert = std::max(insert, originalOffset(node.source.end));
                if (!import->tail || import->alias || import->cImport || import->module || import->root.empty()) continue;
                std::string root;
                for (const auto& segment : import->root) {
                    if (!root.empty()) root += ':';
                    root += word(segment.symbol);
                }
                if (auto edit = merge(*import->tail, root)) return edit;
            }
            const auto emptyLine = [](llvm::StringRef text) { return text.ltrim(" \t").starts_with("\n") || text.ltrim(" \t").starts_with("\r\n"); };
            const auto nextLine = [&](std::size_t offset) {
                const auto line = bytes.find('\n', offset);
                return line == bytes.npos ? bytes.size() : line + 1;
            };
            if (!insert) {
                // Only detach a leading banner that is separated from the first declaration.
                for (std::size_t start = 0; start < bytes.size();) {
                    const auto text = llvm::StringRef(bytes.substr(start)).ltrim(" \t");
                    if (text.starts_with("///") || text.starts_with("/**")) break;
                    if (text.starts_with("//")) start = nextLine(start);
                    else if (text.starts_with("/*")) {
                        const auto absolute = bytes.size() - text.size();
                        const auto close = bytes.find("*/", absolute + 2);
                        if (close == bytes.npos) break;
                        const auto finish = close + 2;
                        const auto line = nextLine(finish);
                        if (!llvm::StringRef(bytes.substr(finish, line - finish)).trim().empty()) break;
                        start = line;
                    } else {
                        if (start && emptyLine(text)) insert = nextLine(start);
                        break;
                    }
                }
            }
            std::string before;
            if (hasImport || ast.module) {
                const auto end = nextLine(insert);
                auto tail = llvm::StringRef(bytes.substr(insert, end - insert)).ltrim(" \t\r\n");
                if (end > insert && (tail.empty() || tail.starts_with("//"))) insert = end;
                if (insert && bytes[insert - 1] != '\n') before += newline;
                if (!hasImport) {
                    if (emptyLine(bytes.substr(insert))) insert = nextLine(insert);
                    else before += newline;
                }
            }
            std::string text = before + "import " + std::string(prefix) + std::string(name) + ";" + newline;
            if (insert < bytes.size() && !emptyLine(bytes.substr(insert))) text += newline;
            return Edit{insert, insert, std::move(text)};
        }

    };
} // namespace AOO::LSP