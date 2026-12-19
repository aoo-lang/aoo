#pragma once

#include <algorithm>
#include <cstddef>
#include <deque>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "DeclarationBlocks.hpp"
#include "modules.hpp"

namespace AOO::Frontend {
    struct ModuleResolver {
        inline ModuleResolver(std::span<const ProgramFile> inputs, const Interner& interner, const CImports* headers = nullptr) :
            inputs(inputs),
            interner(interner),
            headers(headers)
        {}

        inline ModuleGraph resolve() && {
            graph.modules.emplace_back();
            for (const auto& input : inputs) registerFile(input);
            invalidExports.resize(graph.modules.size());
            published.resize(graph.modules.size());
            for (const auto& input : inputs)
                for (const auto id : input.ast.declarations) collect(input, id, Visibility::Private);
            propagateExports();
            for (const auto& rule : rules) if (rule.reexport) bind(rule);
            checkPublishedNames();
            for (const auto& rule : rules) if (!rule.reexport) bind(rule);
            DeclarationBlocks{graph, interner, byFile}.check();
            return std::move(graph);
        }

    private:
        enum struct Selection { Item, Module, Items, Modules, CItem };

        struct Rule {
            FileID file;
            ModuleID target;
            Selection selection;
            std::optional<Symbol> name;
            std::optional<Symbol> alias;
            bool reexport;
            SourceRange at;
            std::optional<std::size_t> itemSite;
        };

        struct PublishedName {
            ModuleBinding binding;
            SourceRange at;
            bool reexport;
        };

        std::span<const ProgramFile> inputs;
        const Interner& interner;
        const CImports* headers;
        ModuleGraph graph;
        std::map<FileID, const ProgramFile*> byFile;
        std::vector<Rule> rules;
        std::vector<std::set<Symbol, SymbolOrder>> invalidExports;
        std::vector<SymbolTable<std::vector<PublishedName>>> published;
        std::vector<std::vector<std::size_t>> reexports;
        std::optional<FileID> rootFile;

        inline std::string spelling(Symbol name) const { return std::string(interner.text(name)); }

        inline std::string moduleName(ModuleID id) const {
            std::string path;
            while (graph.modules[id.index].name) {
                const auto& module = graph.modules[id.index];
                path = spelling(*module.name) + (path.empty() ? "" : ":" + path);
                id = *module.parent;
            }
            return path.empty() ? "<root>" : path;
        }

        inline void error(SourceRange at, std::string code, std::string message, std::vector<DiagnosticRelated> related = {}) {
            graph.diagnostics.push_back({std::move(code), std::move(message), at, std::move(related)});
        }

        inline void registerFile(const ProgramFile& input) {
            const auto& ast = input.ast;
            byFile.emplace(ast.file, &input);
            ModuleID id{0};
            if (!ast.module) {
                if (rootFile) {
                    error({ast.file, 0, 0}, "resolve.root-file", "Only one file can belong to the root module.");
                    id = {graph.modules.size()};
                    graph.modules.emplace_back();
                }
                else rootFile = ast.file;
            }
            else if (ast.module->segments.empty() || !ast.module->errors.empty() || input.hasError(ast.module->at.source)) {
                id = {graph.modules.size()};
                graph.modules.emplace_back();
            }
            else for (const auto& segment : ast.module->segments) {
                const ModuleID next{graph.modules.size()};
                const auto [it, added] = graph.modules[id.index].children.emplace(segment.symbol, next);
                const auto child = it->second;
                if (added) {
                    auto& module = graph.modules.emplace_back();
                    module.parent = id;
                    module.name = segment.symbol;
                }
                id = child;
            }
            graph.files.emplace(ast.file, FileScope{{}, id});
        }

        inline void collect(const ProgramFile& input, DeclID id, Visibility visibility) {
            const auto& ast = input.ast;
            const auto& node = ast.decls[id.index];
            const auto current = graph.files.at(ast.file).module;
            const DeclarationRef ref{ast.file, id};
            if (const auto* wrapper = std::get_if<ExportDecl>(&node.syntax)) {
                collect(input, wrapper->declaration, Visibility::Exported);
            }
            else if (const auto* wrapper = std::get_if<TopLevelVisibilityDecl>(&node.syntax)) {
                const bool shared = wrapper->visibility && interner.text(*wrapper->visibility) == "public";
                collect(input, wrapper->declaration, shared ? Visibility::Public : Visibility::Private);
            }
            else if (const auto* use = std::get_if<ImportDecl>(&node.syntax)) {
                if (!node.errors.empty() || input.hasError(node.source)) return;
                if (use->tail) branch(id, *use, *use->tail, use->root);
                else addRule(id, *use, use->root, use->alias, nullptr, node.source);
            }
            else if (std::holds_alternative<TraitImplementationDecl>(node.syntax)) {
                graph.modules[current.index].implementations.push_back(ref);
            }
            else if (const auto* variables = std::get_if<VariableDecl>(&node.syntax)) {
                for (std::size_t i = 0; i < variables->declarators.size(); ++i)
                    declare(variables->declarators[i].name, {ast.file, id, i}, visibility);
            }
            else std::visit(
                [&](const auto& decl) {
                    if constexpr (requires { decl.name; }) declare(decl.name, ref, visibility);
                },
                node.syntax
            );
        }

        inline const DeclSyntax& syntaxOf(DeclarationRef ref) const {
            return byFile.at(ref.file)->ast.decls[ref.declaration.index].syntax;
        }

        static inline bool declarationBlock(const DeclSyntax& syntax) {
            return std::holds_alternative<TypeDecl>(syntax) || std::holds_alternative<EnumDecl>(syntax);
        }

        static inline void bindName(TopLevelNames& table, Symbol key, ModuleBinding binding, SourceRange at) {
            if (table.names.emplace(key, binding).second) table.nameSites.emplace(key, at);
        }

        inline void declare(const std::optional<SpelledName>& name, DeclarationRef ref, Visibility visibility) {
            if (!name) return;
            const auto at = name->at.source;
            auto& scope = graph.files.at(ref.file);
            auto& module = graph.modules[scope.module.index];
            const auto key = name->symbol;
            if (byFile.at(ref.file)->hasError(at)) {
                if (visibility == Visibility::Exported) invalidExports[scope.module.index].insert(key);
                return;
            }
            graph.visibility.emplace(DeclarationSite{ref.file, ref.declaration.index}, visibility);
            const auto& syntax = syntaxOf(ref);
            const bool block = declarationBlock(syntax);
            auto identity = ref;
            if (const auto local = scope.names.find(key); local != scope.names.end()) {
                const auto prior = std::get<DeclarationRef>(local->second);
                if (!block || syntaxOf(prior).index() != syntax.index()) {
                    error(at, "resolve.duplicate-name", "Duplicate top-level declaration of " + diagnosticCode(spelling(key)) + ".",
                        {{scope.nameSites.at(key), "Previous declaration"}});
                    return;
                }
                if (graph.visibilityOf(prior) != visibility) {
                    error(at, "resolve.block-export", "All declaration blocks must have the same visibility.",
                        {{scope.nameSites.at(key), "Previous declaration block"}});
                    visibility = graph.visibilityOf(prior);
                }
                identity = prior;
            }
            else if (block && visibility != Visibility::Private) {
                for (const auto& entry : published[scope.module.index][key]) {
                    const auto prior = std::get<DeclarationRef>(entry.binding);
                    if (syntaxOf(prior).index() == syntax.index() && graph.visibilityOf(prior) == visibility) {
                        identity = prior;
                        break;
                    }
                }
            }
            if (block) {
                graph.blocks[{identity.file, identity.declaration.index}].push_back(ref);
                graph.blockOwners.emplace(DeclarationSite{ref.file, ref.declaration.index}, identity);
            }
            bindName(scope, key, identity, at);
            if (visibility == Visibility::Private) {
                module.privateSites[key].push_back(at);
                return;
            }
            bindName(module, key, identity, at);
            published[scope.module.index][key].push_back({identity, at, false});
            if (visibility == Visibility::Exported) {
                auto& entries = module.exports[key];
                if (std::ranges::find(entries, ModuleBinding{identity}) == entries.end()) entries.push_back(identity);
            }
        }

        inline void checkPublishedNames() {
            for (std::size_t i = 0; i < published.size(); ++i) {
                auto& module = graph.modules[i];
                for (const auto& [name, entries] : published[i]) {
                    std::set<std::pair<FileID, std::size_t>> reported;
                    for (const auto& entry : entries) {
                        const auto prior = std::ranges::find_if(entries, [&](const PublishedName& other) {
                            return entry.binding != other.binding
                                && (entry.at.file != other.at.file || (!entry.reexport && !other.reexport) || (entry.reexport && (!other.reexport || other.at.begin <= entry.at.begin)));
                        });
                        if (prior == entries.end()) continue;
                        module.conflictingNames.insert(name);
                        if (!entry.reexport && !prior->reexport) {
                            const auto left = std::get<DeclarationRef>(entry.binding);
                            const auto right = std::get<DeclarationRef>(prior->binding);
                            const auto& syntax = syntaxOf(left);
                            if (declarationBlock(syntax) && syntax.index() == syntaxOf(right).index()) {
                                error(entry.at, "resolve.block-export", "All declaration blocks must have the same visibility.",
                                    {{prior->at, "Conflicting declaration block"}});
                            }
                            else error(entry.at, "resolve.duplicate-name", "Duplicate module declaration of " + diagnosticCode(spelling(name)) + ".",
                                {{prior->at, "Conflicting declaration"}});
                        }
                        else if (reported.emplace(entry.at.file, entry.at.begin).second) {
                            error(entry.at, "resolve.duplicate-export", "Two different bindings for " + diagnosticCode(spelling(name)) + ".",
                                {{prior->at, "Conflicting declaration"}});
                        }
                    }
                }
            }
        }

        inline void branch(DeclID id, const ImportDecl& use, const ImportBranch& part, std::vector<SpelledName> path) {
            if (const auto* item = std::get_if<ImportName>(&part.syntax)) {
                path.insert(path.end(), item->path.begin(), item->path.end());
                if (item->children.empty()) addRule(id, use, path, item->alias, nullptr, item->at.source);
                else for (const auto& child : item->children) branch(id, use, child, path);
            }
            else if (const auto* group = std::get_if<ImportGroup>(&part.syntax)) {
                for (const auto& child : group->branches) branch(id, use, child, path);
            }
            else if (const auto* star = std::get_if<ImportWildcard>(&part.syntax)) {
                addRule(id, use, path, {}, star, star->at.source);
            }
        }

        inline void addRule(
            DeclID id,
            const ImportDecl& use,
            std::span<const SpelledName> path,
            std::optional<SpelledName> alias,
            const ImportWildcard* star,
            SourceRange at
        ) {
            if (path.empty()) return;
            const auto bound = alias ? std::optional{alias->symbol} : std::nullopt;
            if (alias) at = alias->at.source;
            else if (!star) at = path.back().at.source;
            auto& file = graph.files.at(at.file);
            const auto useName = [&](const SpelledName& name, std::optional<ModuleBinding> target) {
                file.uses.try_emplace(name.at.source.begin, ImportUse{id, name, target});
            };
            if (use.cImport) {
                if (path.size() != 1 || star || use.module) {
                    error(at, "resolve.c-path", "A C import must name one declaration in the flat C namespace.");
                    return;
                }
                auto binding = cImportBinding(file.module, path.back().symbol, interner);
                if (headers && std::holds_alternative<CDeclaration>(binding)) {
                    const auto& items = headers->standardScope.contains(at.file) ? headers->standard : headers->common;
                    const auto found = items.items.find(path.back().symbol);
                    if (found == items.items.end()) {
                        const auto& name = path.back();
                        useName(name, {});
                        file.invalidImports.insert(bound.value_or(name.symbol));
                        const auto invalid = items.unsupported.find(name.symbol);
                        if (invalid != items.unsupported.end()) {
                            error(name.at.source, "resolve.c-type", "This C declaration has no AOO translation.", {{invalid->second, "C declaration"}});
                        }
                        else error(name.at.source, "resolve.c-declaration", "The C headers provide no importable declaration named " + diagnosticCode(spelling(name.symbol)) + ".");
                        return;
                    }
                    binding = found->second;
                }
                useName(path.back(), binding);
                rules.push_back({
                    at.file,
                    file.module,
                    Selection::CItem,
                    path.back().symbol,
                    bound,
                    use.reexport,
                    at,
                    path.back().at.source.begin
                });
                return;
            }
            const bool item = !star && !use.module;
            const auto prefix = path.first(path.size() - (item ? 1 : 0));
            if (prefix.empty()) {
                error(at, "resolve.root-import", "An item import requires a named module.");
                return;
            }
            ModuleID target{0};
            for (const auto& segment : prefix) {
                const auto& children = graph.modules[target.index].children;
                const auto it = children.find(segment.symbol);
                if (it == children.end()) {
                    useName(segment, {});
                    if (!star && !use.reexport) file.invalidImports.insert(bound.value_or(path.back().symbol));
                    error(segment.at.source, "resolve.unknown-module", "No such module " + diagnosticCode(spelling(segment.symbol)) + ".");
                    return;
                }
                target = it->second;
                useName(segment, target);
            }
            if (!star) {
                if (item) useName(path.back(), {});
                rules.push_back({
                    at.file,
                    target,
                    item ? Selection::Item : Selection::Module,
                    path.back().symbol,
                    bound,
                    use.reexport,
                    at,
                    item ? std::optional{path.back().at.source.begin} : std::nullopt
                });
                return;
            }
            std::vector<ModuleID> pending{target};
            for (std::size_t i = 0; i < pending.size(); ++i) {
                const auto current = pending[i];
                rules.push_back({
                    at.file,
                    current,
                    use.module ? Selection::Modules : Selection::Items,
                    {},
                    {},
                    use.reexport,
                    at,
                    {}
                });
                if (star->recursive) {
                    for (const auto& child : graph.modules[current.index].children) pending.push_back(child.second);
                }
            }
        }

        inline void propagateExports() {
            struct Exported {
                ModuleID module;
                Symbol name;
                std::optional<ModuleBinding> binding;
            };
            std::deque<Exported> pending;
            std::vector<std::vector<std::size_t>> dependents(graph.modules.size());
            reexports.resize(graph.modules.size());
            for (std::size_t i = 0; i < graph.modules.size(); ++i) {
                for (const auto name : invalidExports[i]) pending.push_back({{i}, name, {}});
                for (const auto& [name, entries] : graph.modules[i].exports)
                    for (const auto& entry : entries) pending.push_back({{i}, name, entry});
            }
            const auto publish = [&](ModuleID id, Symbol name, std::optional<ModuleBinding> binding) {
                if (!binding) {
                    if (invalidExports[id.index].insert(name).second) pending.push_back({id, name, {}});
                    return;
                }
                auto& entries = graph.modules[id.index].exports[name];
                if (std::ranges::find(entries, *binding) == entries.end()) {
                    entries.push_back(*binding);
                    pending.push_back({id, name, binding});
                }
            };
            for (std::size_t i = 0; i < rules.size(); ++i) {
                const auto& rule = rules[i];
                if (!rule.reexport) continue;
                const auto owner = graph.files.at(rule.file).module;
                if (rule.selection == Selection::CItem) publish(owner, *rule.name, graph.files.at(rule.file).uses.at(*rule.itemSite).target);
                else {
                    dependents[rule.target.index].push_back(i);
                    reexports[owner.index].push_back(i);
                }
            }
            while (!pending.empty()) {
                const auto entry = pending.front();
                pending.pop_front();
                for (const auto i : dependents[entry.module.index]) {
                    const auto& rule = rules[i];
                    if (!rule.name || rule.name == entry.name)
                        publish(graph.files.at(rule.file).module, entry.name, entry.binding);
                }
            }
        }

        inline std::string cycle(const Rule& rule) const {
            const auto owner = graph.files.at(rule.file).module;
            std::vector<std::optional<ModuleID>> previous(graph.modules.size());
            std::vector<ModuleID> visit{rule.target};
            previous[rule.target.index] = rule.target;
            for (std::size_t i = 0; i < visit.size(); ++i) {
                const auto current = visit[i];
                if (current == owner) {
                    std::string route = diagnosticCode(moduleName(current));
                    for (auto id = current; id != rule.target;) {
                        id = *previous[id.index];
                        route = diagnosticCode(moduleName(id)) + " -> " + route;
                    }
                    return diagnosticCode(moduleName(owner)) + " -> " + route;
                }
                for (const auto index : reexports[current.index]) {
                    const auto& next = rules[index];
                    if ((next.name && next.name != rule.name) || previous[next.target.index]) continue;
                    previous[next.target.index] = current;
                    visit.push_back(next.target);
                }
            }
            return {};
        }

        inline void bind(const Rule& rule) {
            auto& scope = graph.files.at(rule.file);
            auto& owner = graph.modules[scope.module.index];
            const auto& target = graph.modules[rule.target.index];
            const bool sameModule = scope.module == rule.target;
            const bool wildcard = rule.selection == Selection::Items || rule.selection == Selection::Modules;
            const auto insert = [&](Symbol name, ModuleBinding binding) {
                const Symbol key = rule.alias.value_or(name);
                const auto local = scope.names.find(key);
                if (rule.reexport) {
                    auto& entries = published[scope.module.index][key];
                    if (local != scope.names.end() && local->second != binding) {
                        const auto prior = scope.nameSites.at(key);
                        if (!std::ranges::any_of(entries, [&](const PublishedName& entry) { return entry.at == prior; }))
                            error(rule.at, "resolve.duplicate-export", "Two different bindings for " + diagnosticCode(spelling(key)) + ".",
                                {{prior, "Conflicting declaration"}});
                    }
                    entries.push_back({binding, rule.at, true});
                    bindName(scope, key, binding, rule.at);
                    bindName(owner, key, binding, rule.at);
                    return;
                }
                if (local != scope.names.end()) {
                    if (wildcard && local->second == binding) return;
                    error(rule.at, "resolve.import-conflict", "Import " + diagnosticCode(spelling(key)) + " conflicts with a top-level declaration.",
                        {{scope.nameSites.at(key), "Top-level declaration"}});
                    return;
                }
                const auto [it, added] = scope.imports.emplace(key, binding);
                if (added) scope.importSites.emplace(key, rule.at);
                else if (it->second != binding)
                    error(rule.at, "resolve.import-conflict", "Two different bindings for " + diagnosticCode(spelling(key)) + ".");
            };
            const auto item = [&](Symbol name, const ModuleBinding& binding) {
                if (rule.itemSite) scope.uses.at(*rule.itemSite).target = binding;
                insert(name, binding);
            };
            switch (rule.selection) {
                case Selection::CItem: insert(*rule.name, *scope.uses.at(*rule.itemSite).target); break;
                case Selection::Module: insert(*rule.name, rule.target); break;
                case Selection::Modules:
                    for (const auto& [name, child] : target.children) insert(name, child);
                    break;
                case Selection::Items:
                    if (!rule.reexport && sameModule) {
                        for (const auto& [name, binding] : target.names) {
                            if (target.conflictingNames.contains(name)) scope.invalidImports.insert(name);
                            else insert(name, binding);
                        }
                    }
                    else for (const auto& [name, entries] : target.exports) {
                        if (rule.reexport || (entries.size() == 1 && !target.conflictingNames.contains(name))) {
                            for (const auto& entry : entries) insert(name, entry);
                        }
                        else scope.invalidImports.insert(name);
                    }
                    break;
                case Selection::Item: {
                    const Symbol name = *rule.name;
                    const auto found = target.exports.find(name);
                    if (rule.reexport && found != target.exports.end()) {
                        if (found->second.size() == 1) scope.uses.at(*rule.itemSite).target = found->second.front();
                        for (const auto& entry : found->second) insert(name, entry);
                        break;
                    }
                    if (!rule.reexport && target.conflictingNames.contains(name) && (sameModule || found != target.exports.end())) {
                        scope.invalidImports.insert(rule.alias.value_or(name));
                        break;
                    }
                    if (!rule.reexport && sameModule) {
                        if (const auto local = target.names.find(name); local != target.names.end()) {
                            item(name, local->second);
                            break;
                        }
                    }
                    else if (found != target.exports.end()) {
                        item(name, found->second.front());
                        break;
                    }
                    if (!rule.reexport) scope.invalidImports.insert(rule.alias.value_or(name));
                    if (invalidExports[rule.target.index].contains(name)) break;
                    const auto route = rule.reexport ? cycle(rule) : std::string{};
                    if (!route.empty()) {
                        error(rule.at, "resolve.reexport-cycle", "No declaration of " + diagnosticCode(spelling(name)) + " in re-export cycle " + route + ".");
                    }
                    else if (target.names.contains(name)) {
                        error(rule.at, "resolve.missing-export", diagnosticCode(spelling(name)) + " is public and can only be used in module "
                            + diagnosticCode(moduleName(rule.target)) + ". Use `export` to make it visible to other modules.",
                            {{target.nameSites.at(name), "Public declaration"}});
                    }
                    else if (const auto hidden = target.privateSites.find(name); hidden != target.privateSites.end()) {
                        std::vector<DiagnosticRelated> declarations;
                        for (auto at : hidden->second) declarations.push_back({at, "Private declaration"});
                        error(rule.at, "resolve.missing-export", diagnosticCode(spelling(name)) + " is private to each file that declares it.", std::move(declarations));
                    }
                    else error(rule.at, "resolve.missing-export", "Module " + diagnosticCode(moduleName(rule.target)) + " does not export " + diagnosticCode(spelling(name)) + ".");
                    break;
                }
            }
        }
    };
} // namespace AOO::Frontend