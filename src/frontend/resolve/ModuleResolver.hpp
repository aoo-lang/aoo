#pragma once

#include <algorithm>
#include <cstddef>
#include <deque>
#include <iterator>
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
            for (const auto& rule : rules) if (rule.reexport && !rule.own) bind(rule);
            std::vector<const Rule*> own;
            for (const auto& rule : rules) if (rule.own) own.push_back(&rule);
            std::ranges::sort(own, [&](const Rule* a, const Rule* b) {
                return std::tie(byFile.at(a->file)->path, a->at.begin) < std::tie(byFile.at(b->file)->path, b->at.begin);
            });
            for (const auto* rule : own) bind(*rule);
            checkPublishedNames();
            for (const auto& rule : rules) if (!rule.reexport) bind(rule);
            checkImportExportConflicts();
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
            bool own = false;
            std::optional<std::size_t> aliasSite;
            std::set<Symbol, SymbolOrder> excluded;
        };

        struct PublishedName {
            ModuleBinding binding;
            SourceRange at;
            bool reexport;
            bool own = false;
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
                const bool shared = interner.text(wrapper->effectiveVisibility) == "public";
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
                const auto star = std::ranges::find_if(group->branches, [](const ImportBranch& child) {
                    return std::holds_alternative<ImportWildcard>(child.syntax);
                });
                if (star == group->branches.end()) {
                    for (const auto& child : group->branches) branch(id, use, child, path);
                    return;
                }
                if (std::next(star) != group->branches.end() || use.ownExport || use.cImport) {
                    error(group->at.source, "resolve.wildcard-group", "A wildcard in braces must be last and must import or re-export from a named module.");
                    return;
                }
                std::set<Symbol, SymbolOrder> excluded;
                for (auto child = group->branches.begin(); child != star; ++child) {
                    const auto* item = std::get_if<ImportName>(&child->syntax);
                    if (!item || item->path.size() != 1 || !item->children.empty() || !item->alias) {
                        error(group->at.source, "resolve.wildcard-branch", "Every name before a wildcard must be a single name with an alias.");
                        return;
                    }
                    if (!excluded.insert(item->path.front().symbol).second) {
                        error(item->at.source, "resolve.wildcard-duplicate", "A name can appear only once before a wildcard.");
                        return;
                    }
                }
                for (auto child = group->branches.begin(); child != star; ++child) {
                    const auto& item = std::get<ImportName>(child->syntax);
                    auto selected = path;
                    selected.push_back(item.path.front());
                    addRule(id, use, selected, item.alias, nullptr, item.at.source, true);
                }
                const auto& wildcard = std::get<ImportWildcard>(star->syntax);
                const auto before = rules.size();
                addRule(id, use, path, {}, &wildcard, wildcard.at.source);
                if (rules.size() != before) rules.back().excluded = std::move(excluded);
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
            SourceRange at,
            bool wildcardEntry = false
        ) {
            if (use.ownExport && (star || path.size() != 1)) {
                error(at, "resolve.own-export-path", "An export with `module:` must name a declaration in this module.");
                return;
            }
            if (path.empty()) return;
            const auto bound = alias ? std::optional{alias->symbol} : std::nullopt;
            if (alias) at = alias->at.source;
            else if (!star) at = path.back().at.source;
            if (alias && interner.text(alias->symbol) == "void" && !wildcardEntry) {
                error(at, "resolve.void-alias", "`as void` requires a list ending with `*`.");
                return;
            }
            if (use.reexport && bound == path.back().symbol) {
                error(at, "resolve.reexport-same-name", "A re-export alias must differ from its source name.");
                return;
            }
            auto& file = graph.files.at(at.file);
            const auto useName = [&](const SpelledName& name, std::optional<ModuleBinding> target) {
                file.uses.try_emplace(name.at.source.begin, ImportUse{id, name, target});
            };
            if (use.ownExport) {
                useName(path.back(), {});
                if (alias) useName(*alias, {});
                rules.push_back({at.file, file.module, Selection::Item, path.back().symbol, bound, true, at,
                    path.back().at.source.begin, true, alias ? std::optional{alias->at.source.begin} : std::nullopt});
                return;
            }
            if (use.cImport) {
                if (path.size() != 1 || star || use.module) {
                    error(at, "resolve.c-path", "A C import must name one declaration in the flat C namespace.");
                    return;
                }
                const auto symbol = path.back().symbol;
                ModuleBinding binding = CDeclaration{file.module, symbol};
                if (headers) {
                    const auto& items = headers->standardScope.contains(at.file) ? headers->standard : headers->common;
                    if (const auto keyword = items.keywords.find(symbol); keyword != items.keywords.end())
                        binding = keyword->second;
                    else if (const auto found = items.items.find(symbol); found != items.items.end())
                        binding = found->second;
                    else if (!items.configured) {
                        const auto keyword = std::ranges::find(cKeywordTypes, interner.text(symbol), &CKeywordType::name);
                        if (keyword != std::end(cKeywordTypes)) binding = *keyword;
                    }
                    if (std::holds_alternative<CDeclaration>(binding)) {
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
                    path.back().at.source.begin,
                    false,
                    alias ? std::optional{alias->at.source.begin} : std::nullopt
                });
                if (alias) useName(*alias, binding);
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
            if (use.reexport && target == file.module) {
                error(at, "resolve.reexport-current-module", "Use `export module:` or put `export` on the declaration.");
                return;
            }
            if (!star) {
                if (alias && use.reexport) useName(*alias, {});
                if (item) useName(path.back(), {});
                rules.push_back({
                    at.file,
                    target,
                    item ? Selection::Item : Selection::Module,
                    path.back().symbol,
                    bound,
                    use.reexport,
                    at,
                    item ? std::optional{path.back().at.source.begin} : std::nullopt,
                    false,
                    alias && use.reexport ? std::optional{alias->at.source.begin} : std::nullopt
                });
                return;
            }
            rules.push_back({at.file, target, use.module ? Selection::Modules : Selection::Items,
                {}, {}, use.reexport, at, {}});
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
                if (rule.selection == Selection::CItem) {
                    publish(owner, rule.alias.value_or(*rule.name), graph.files.at(rule.file).uses.at(*rule.itemSite).target);
                    reexports[owner.index].push_back(i);
                }
                else {
                    dependents[rule.target.index].push_back(i);
                    reexports[owner.index].push_back(i);
                    const auto& names = graph.modules[owner.index].names;
                    if (rule.own && names.contains(*rule.name)) {
                        const auto& binding = names.at(*rule.name);
                        if (rule.alias || graph.visibilityOf(std::get<DeclarationRef>(binding)) == Visibility::Public)
                            publish(owner, rule.alias.value_or(*rule.name), binding);
                    }
                }
            }
            while (!pending.empty()) {
                const auto entry = pending.front();
                pending.pop_front();
                for (const auto i : dependents[entry.module.index]) {
                    const auto& rule = rules[i];
                    if ((!rule.name || rule.name == entry.name) && !rule.excluded.contains(entry.name)
                        && (!rule.own || rule.alias) && (!rule.alias || interner.text(*rule.alias) != "void"))
                        publish(graph.files.at(rule.file).module, rule.alias.value_or(entry.name), entry.binding);
                }
            }
        }

        inline std::string cycle(const Rule& rule) const {
            if (rule.own && !rule.alias) return {};
            const auto owner = graph.files.at(rule.file).module;
            using State = std::pair<std::size_t, Symbol>;
            struct Step { State state; std::size_t prior; };
            const State start{rule.target.index, *rule.name};
            const State origin{owner.index, rule.alias.value_or(*rule.name)};
            std::set<std::pair<std::size_t, std::size_t>> seen{{start.first, start.second.index}};
            std::vector<Step> visit{{start, 0}};
            for (std::size_t i = 0; i < visit.size(); ++i) {
                const auto [module, name] = visit[i].state;
                if (visit[i].state == origin) {
                    std::string route = diagnosticCode(moduleName({module}));
                    for (auto step = i; step != 0;) {
                        step = visit[step].prior;
                        route = diagnosticCode(moduleName({visit[step].state.first})) + " -> " + route;
                    }
                    return diagnosticCode(moduleName(owner)) + " -> " + route;
                }
                for (const auto index : reexports[module]) {
                    const auto& next = rules[index];
                    if (next.selection == Selection::CItem || (next.alias && interner.text(*next.alias) == "void")) continue;
                    if (next.name && next.alias.value_or(*next.name) != name) continue;
                    if (!next.name && next.excluded.contains(name)) continue;
                    const auto source = next.name.value_or(name);
                    if (seen.emplace(next.target.index, source.index).second)
                        visit.push_back({{next.target.index, source}, i});
                }
            }
            return {};
        }

        inline bool hasIndependentExport(ModuleID origin, Symbol key, const ModuleBinding& binding, const Rule& added) const {
            using State = std::pair<ModuleID, Symbol>;
            std::vector<State> visit{{origin, key}};
            std::set<std::pair<std::size_t, std::size_t>> visited{{origin.index, key.index}};
            for (std::size_t i = 0; i < visit.size(); ++i) {
                const auto [module, name] = visit[i];
                const auto& concrete = published[module.index];
                if (const auto found = concrete.find(name); found != concrete.end()
                    && std::ranges::any_of(found->second, [&](const PublishedName& entry) {
                        const auto* ref = std::get_if<DeclarationRef>(&entry.binding);
                        return !entry.reexport && entry.binding == binding && ref && graph.visibilityOf(*ref) == Visibility::Exported;
                    })) return true;
                for (const auto index : reexports[module.index]) {
                    const auto& next = rules[index];
                    if (&next == &added || (i == 0 && next.own) || (next.alias && interner.text(*next.alias) == "void")) continue;
                    if (next.name && next.alias.value_or(*next.name) != name) continue;
                    if (!next.name && next.excluded.contains(name)) continue;
                    const auto source = next.name.value_or(name);
                    if (next.selection == Selection::CItem) {
                        if (graph.files.at(next.file).uses.at(*next.itemSite).target == binding) return true;
                        continue;
                    }
                    if (next.own) {
                        const auto& names = graph.modules[module.index].names;
                        const auto found = names.find(source);
                        if (found != names.end() && found->second == binding)
                            if (const auto* ref = std::get_if<DeclarationRef>(&binding); ref && graph.files.at(ref->file).module == module)
                                return true;
                        if (!next.alias) continue;
                    }
                    if (visited.emplace(next.target.index, source.index).second)
                        visit.emplace_back(next.target, source);
                }
            }
            return false;
        }

        inline void checkImportExportConflicts() {
            for (std::size_t i = 0; i < published.size(); ++i)
                for (const auto& [name, entries] : published[i])
                    for (const auto& entry : entries) {
                        if (!entry.reexport) continue;
                        const auto& scope = graph.files.at(entry.at.file);
                        const auto found = scope.imports.find(name);
                        if (found != scope.imports.end() && found->second != entry.binding)
                            error(entry.at, "resolve.duplicate-export", "Two different bindings for " + diagnosticCode(spelling(name)) + ".",
                                {{scope.importSites.at(name), "Conflicting import"}});
                    }
        }

        inline void bind(const Rule& rule) {
            auto& scope = graph.files.at(rule.file);
            auto& owner = graph.modules[scope.module.index];
            const auto& target = graph.modules[rule.target.index];
            const bool sameModule = scope.module == rule.target;
            const bool wildcard = rule.selection == Selection::Items || rule.selection == Selection::Modules;
            if (wildcard && !rule.reexport) scope.importBindings.try_emplace(rule.at, std::nullopt);
            const auto insert = [&](Symbol name, ModuleBinding binding) {
                if (rule.excluded.contains(name) || (rule.alias && interner.text(*rule.alias) == "void")) return;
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
                    if (rule.own) {
                        if (std::ranges::any_of(entries, [&](const PublishedName& entry) {
                                return entry.binding == binding && entry.own;
                            }) || hasIndependentExport(scope.module, key, binding, rule)) {
                            error(rule.at, "resolve.duplicate-own-export", "This declaration already exports " + diagnosticCode(spelling(key)) + ".");
                            return;
                        }
                        if (const auto* ref = std::get_if<DeclarationRef>(&binding); ref && graph.files.at(ref->file).module == scope.module)
                            graph.exportSites[graph.exportKey(*ref)].push_back({key, rule.at});
                    }
                    entries.push_back({binding, rule.at, true, rule.own});
                    bindName(owner, key, binding, rule.at);
                    if (rule.aliasSite || (!rule.own && (rule.selection == Selection::Item || rule.selection == Selection::Items)))
                        owner.reexportOrigins[key].push_back({
                            !rule.own && (rule.selection == Selection::Item || rule.selection == Selection::Items)
                                ? std::optional{ImportedName{rule.target, name}} : std::nullopt,
                            rule.aliasSite ? std::optional{rule.at} : std::nullopt
                        });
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
                if (it->second == binding) {
                    if (!wildcard) scope.importBindings.try_emplace(rule.at, key);
                    scope.importsForName[key].push_back(rule.at);
                    if (rule.selection == Selection::Item || rule.selection == Selection::Items)
                        scope.importOrigins[key].push_back({rule.target, name});
                }
            };
            const auto item = [&](Symbol name, const ModuleBinding& binding) {
                if (rule.itemSite) {
                    auto& use = scope.uses.at(*rule.itemSite);
                    use.target = binding;
                    if (!rule.own) use.source = ImportedName{rule.target, name};
                }
                if (rule.aliasSite) scope.uses.at(*rule.aliasSite).target = binding;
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
                    if (rule.own) {
                        if (const auto local = target.names.find(name); local != target.names.end()) {
                            item(name, local->second);
                            break;
                        }
                        if (found != target.exports.end() && found->second.size() == 1) {
                            item(name, found->second.front());
                            break;
                        }
                    }
                    if (rule.reexport && !rule.own && found != target.exports.end()) {
                        if (found->second.size() == 1) item(name, found->second.front());
                        else for (const auto& entry : found->second) insert(name, entry);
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
                    else if (!rule.own && found != target.exports.end()) {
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