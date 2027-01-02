#pragma once

#include <limits>

#include "NavigationBuilder.hpp"
#include "types/IgnoredCode.hpp"

namespace AOO::LSP {
    struct ProjectSpan {
        std::string uri;
        std::size_t begin, end;
        auto operator<=>(const ProjectSpan&) const = default;
    };

    struct ProjectFile {
        Frontend::SourceFile source;
        std::optional<std::int64_t> version;
        bool header = false;
    };

    struct ProjectSymbol {
        std::string name, module;
        unsigned kind;
        ProjectSpan extent, selection;
        std::vector<ProjectSymbol> children;
    };

    struct ProjectIndex {
        struct SharedSpelling {
            ProjectSpan left;
            std::set<ProjectSpan> right;
            bool capture;
        };
        struct DiscardedName {
            ProjectSpan site;
            bool qualified, argument;
        };
        std::map<std::string, ProjectFile, std::less<>> files;
        std::map<ProjectSpan, std::set<ProjectSpan>> uses, related, implementations;
        std::map<ProjectSpan, std::set<ProjectSpan>> importOrigins;
        std::map<ProjectSpan, SharedSpelling> sharedSpellings;
        std::map<ProjectSpan, SymbolKind> declarations;
        std::vector<DiscardedName> discarded;
        std::set<ProjectSpan> discardedUses;
        std::map<ProjectSpan, std::set<ProjectSpan>> ignoredUses;
        std::set<ProjectSpan> unresolvedMembers, namedParameters, qualifiedNames;
        std::map<std::string, std::set<ProjectSpan>, std::less<>> visibleNames;
        std::map<ProjectSpan, ProjectSpan> traitAliases;
        std::map<std::string, std::vector<ProjectSymbol>, std::less<>> outlines;
        std::vector<ProjectSpan> typeDefinitions;
        json::Value memoryLayout = nullptr;
        std::vector<std::pair<ProjectSpan, std::string>> errors;
        std::map<std::string, ProjectSpan, std::less<>> broken;

        inline const ProjectSpan* select(const std::string& uri, const json::Object* position) const {
            const auto input = files.find(uri);
            if (input == files.end()) return nullptr;
            const auto offset = byteOffset(input->second.source, position);
            if (!offset || input->second.source.lineIndex(*offset) != static_cast<std::size_t>(*position->getInteger("line"))) return nullptr;
            const auto found = uses.upper_bound({uri, *offset, std::numeric_limits<std::size_t>::max()});
            if (found == uses.begin()) return nullptr;
            const auto& candidate = std::prev(found)->first;
            return candidate.uri == uri && candidate.begin <= *offset && *offset <= candidate.end ? &candidate : nullptr;
        }

        inline std::string text(const ProjectSpan& span) const {
            return std::string(files.at(span.uri).source.bytes().substr(span.begin, span.end - span.begin));
        }

        inline json::Object rangeOf(const ProjectSpan& span) const {
            return range(files.at(span.uri).source, span.begin, span.end);
        }

        inline json::Object location(const ProjectSpan& span) const {
            return json::Object{{"uri", span.uri}, {"range", rangeOf(span)}};
        }
    };

    struct ProjectBuilder {
        using Range = Frontend::SourceRange;
        using Decl = Frontend::DeclarationRef;
        using Module = Frontend::ModuleID;

        const Boot::AnalysisSession& session;
        SourceLocations& locations;
        const Declarations declarations{session};
        ProjectIndex index;
        std::map<Frontend::FileID, std::string> uris;
        std::map<Range, Range> aliases;
        std::set<Range> exportAliases;
        std::set<Range> labels;
        bool renaming = false;

        inline std::optional<ProjectSpan> span(Range at) {
            if (const auto doc = uris.find(at.file); doc != uris.end()) {
                if (labels.contains(at) && session.sources.file(at.file).bytes()[at.begin] == '\'') ++at.begin;
                return ProjectSpan{doc->second, at.begin, at.end};
            }
            if (!session.imports.origin(at)) return {};
            const auto location = locations.location(at, true);
            const auto path = filePath(location.uri);
            if (!path) return {};
            const auto header = locations.headerFiles.find(*path);
            if (header == locations.headerFiles.end() || !header->second) return {};
            const auto& file = *header->second;
            if (!index.files.contains(location.uri)) {
                const auto doc = locations.workspace.documents.find(location.uri);
                const auto version = doc == locations.workspace.documents.end() ? std::nullopt : std::optional{doc->second.version};
                index.files.try_emplace(location.uri, ProjectFile{file, version, true});
            }
            const auto begin = byteOffset(file, location.range.getObject("start"));
            const auto end = byteOffset(file, location.range.getObject("end"));
            if (!begin || !end) return {};
            ProjectSpan site{location.uri, *begin, *end};
            index.uses[site].insert(site);
            return site;
        }

        inline void edge(Range from, Range to, bool replace = false) {
            if (from.begin == from.end) return;
            const auto source = span(from), target = span(to);
            if (!source || !target) return;
            auto& uses = index.uses[*source];
            if (replace) uses.clear();
            uses.insert(*target);
        }

        inline void relate(Range a, Range b) {
            const auto first = span(a), second = span(b);
            if (!first || !second || first == second) return;
            index.related[*first].insert(*second);
            index.related[*second].insert(*first);
        }

        inline void implementation(Range requirement, Range body) {
            const auto first = span(requirement), second = span(body);
            if (first && second) index.implementations[*first].insert(*second);
        }

        inline const Frontend::AST& tree(Frontend::FileID file) const {
            return session.index->files.at(file)->ast;
        }

        inline std::string_view spelling(Range at) const {
            return session.sources.file(at.file).bytes().substr(at.begin, at.end - at.begin);
        }

        inline std::string moduleName(Module id) const {
            std::string name;
            while (id.index) {
                const auto& module = session.graph.modules[id.index];
                if (module.name) {
                    if (!name.empty()) name.insert(0, ":");
                    name.insert(0, session.names.text(*module.name));
                }
                if (!module.parent) break;
                id = *module.parent;
            }
            return name;
        }

        static inline unsigned symbolKind(SymbolKind kind) {
            using enum SymbolKind;
            switch (kind) {
                case Namespace: return 2;
                case Enum: return 10;
                case Interface: return 11;
                case Function: return 12;
                case Method: return 6;
                case Operator: return 25;
                case Property: return 8;
                case Constant: return 14;
                case Mutable: return 13;
                case EnumMember: return 22;
                case Type: return 5;
                default: return 23;
            }
        }

        inline void outline(const Frontend::AST& ast, Frontend::DeclID id, const std::string& module,
            std::vector<ProjectSymbol>& symbols, std::optional<Range> outer = {}) {
            const auto& node = ast.decls[id.index];
            if (const auto* visibility = std::get_if<Frontend::TopLevelVisibilityDecl>(&node.syntax))
                return outline(ast, visibility->declaration, module, symbols, outer.value_or(node.source));
            if (const auto* visibility = std::get_if<Frontend::MemberDecl>(&node.syntax))
                return outline(ast, visibility->declaration, module, symbols, outer.value_or(node.source));
            if (const auto* exported = std::get_if<Frontend::ExportDecl>(&node.syntax))
                return outline(ast, exported->declaration, module, symbols, outer.value_or(node.source));
            const auto extent = *span(outer.value_or(node.source));
            const auto put = [&](Range name, SymbolKind kind, std::string display = {}) -> ProjectSymbol& {
                if (display.empty()) display = declarations.text(name);
                return symbols.emplace_back(ProjectSymbol{std::move(display), module, symbolKind(kind), extent, *span(name), {}});
            };
            const auto children = [&](ProjectSymbol& parent, const auto& members) {
                for (auto child : members) outline(ast, child, module, parent.children);
            };
            if (const auto* impl = std::get_if<Frontend::TraitImplementationDecl>(&node.syntax)) {
                if (!impl->trait.empty() && impl->trait.back().name) {
                    const auto name = impl->trait.back().name->at.source;
                    const auto header = Range{ast.file, node.source.begin, std::max(name.end, impl->body.at.source.begin)};
                    children(put(name, SymbolKind::Interface, llvm::StringRef(declarations.text(header)).trim().str()), impl->body.members);
                }
                return;
            }
            if (const auto* fields = std::get_if<Frontend::FieldDecl>(&node.syntax)) {
                for (const auto& field : fields->fields) if (field.name) put(field.name->at.source, SymbolKind::Property);
                return;
            }
            if (const auto* vars = std::get_if<Frontend::VariableDecl>(&node.syntax)) {
                for (std::size_t i = 0; i < vars->declarators.size(); ++i)
                    if (const auto* entry = declarations.find(Decl{ast.file, id, i})) put(entry->name, entry->kind);
                return;
            }
            if (std::holds_alternative<Frontend::DestructorDecl>(node.syntax)) {
                put({ast.file, node.source.begin, node.source.begin + 5}, SymbolKind::Method, "~self");
                return;
            }
            const auto* entry = declarations.find(Decl{ast.file, id});
            if (!entry) return;
            auto& symbol = put(entry->name, entry->kind);
            if (const auto* type = std::get_if<Frontend::TypeDecl>(&node.syntax)) children(symbol, type->body.members);
            if (const auto* trait = std::get_if<Frontend::TraitDecl>(&node.syntax)) children(symbol, trait->body.members);
            if (const auto* enumeration = std::get_if<Frontend::EnumDecl>(&node.syntax)) {
                for (const auto& variant : enumeration->body.variants)
                    if (const auto* item = std::get_if<Frontend::Variant>(&variant); item && item->name)
                        symbol.children.push_back({declarations.text(item->name->at.source), module, 22,
                            *span(item->at.source), *span(item->name->at.source), {}});
                children(symbol, enumeration->body.members);
            }
        }

        inline void moduleDeclaration(const Frontend::AST& ast) {
            if (!ast.module) return;
            Module parent{0};
            for (const auto& segment : ast.module->segments) {
                const auto& children = session.graph.modules[parent.index].children;
                const auto next = children.find(segment.symbol);
                if (next == children.end()) break;
                parent = next->second;
                const auto at = *span(segment.at.source);
                index.declarations.emplace(at, SymbolKind::Namespace);
                index.qualifiedNames.insert(at);
                index.visibleNames[at.uri].insert(at);
                edge(segment.at.source, segment.at.source);
                if (const auto* entry = declarations.find(Frontend::ModuleBinding{parent})) relate(segment.at.source, entry->name);
            }
        }

        inline void collectAliases(const Frontend::AST& ast) {
            const auto add = [&](const auto& alias, const auto& path) {
                if (alias && !path.empty()) aliases.emplace(alias->at.source, path.back().at.source);
            };
            const auto branch = [&](this const auto& branch, const Frontend::ImportBranch& part) -> void {
                if (const auto* group = std::get_if<Frontend::ImportGroup>(&part.syntax))
                    for (const auto& child : group->branches) branch(child);
                if (const auto* item = std::get_if<Frontend::ImportName>(&part.syntax)) {
                    add(item->alias, item->path);
                    for (const auto& child : item->children) branch(child);
                }
            };
            for (const auto& node : ast.decls)
                if (const auto* item = std::get_if<Frontend::ImportDecl>(&node.syntax)) {
                    add(item->alias, item->root);
                    if (item->tail) branch(*item->tail);
                }
        }

        inline std::set<Range> exportedAliases(std::span<const Frontend::ImportedName> roots) const {
            std::set<Range> result;
            std::set<std::pair<std::size_t, std::size_t>> visited;
            std::vector<Frontend::ImportedName> pending(roots.begin(), roots.end());
            for (std::size_t i = 0; i < pending.size(); ++i) {
                const auto [module, name] = pending[i];
                if (!visited.emplace(module.index, name.index).second) continue;
                const auto& exports = session.graph.modules[module.index].reexportOrigins;
                if (const auto found = exports.find(name); found != exports.end())
                    for (const auto& origin : found->second) {
                        if (origin.alias) result.insert(*origin.alias);
                        else if (origin.source) pending.push_back(*origin.source);
                    }
            }
            return result;
        }

        inline bool exportedUse(Range at, std::span<const Frontend::ImportedName> origins) {
            if (exportAliases.empty()) return false;
            const auto aliases = exportedAliases(origins);
            if (aliases.empty()) return false;
            for (const auto target : aliases) edge(at, target, target == *aliases.begin());
            return true;
        }

        inline void syntaxErrors(const Boot::AnalysisSession::Syntax& syntax) {
            const auto file = syntax.source.id();
            const auto& uri = uris.at(file);
            for (const auto* diagnostics : {&syntax.lexed.diagnostics, &syntax.parsed.diagnostics})
                for (const auto& issue : *diagnostics)
                    if (issue.severity == Frontend::DiagnosticSeverity::Error)
                        index.broken.try_emplace(uri, *span(issue.range));
            const auto boundary = [&](this const auto& boundary, const Frontend::CSTNode& node, bool last) -> std::optional<std::size_t> {
                if (node.leaf) return node.leaf->token + static_cast<std::size_t>(last);
                if (node.opaqueTokens) return last ? node.opaqueTokens->second : node.opaqueTokens->first;
                for (std::size_t i = 0; i < node.children.size(); ++i) {
                    const auto child = node.children[last ? node.children.size() - 1 - i : i];
                    if (const auto token = boundary(syntax.parsed.nodes[child], last)) return token;
                }
                return {};
            };
            for (const auto& node : syntax.parsed.nodes) {
                if (node.kind != Frontend::CSTKind::DiscardedBlock) continue;
                const auto start = boundary(node, false), end = boundary(node, true);
                if (!start || !end) continue;
                for (auto i = *start; i < *end; ++i) {
                    const auto& token = syntax.lexed.tokens[i];
                    if (token.kind != Frontend::TokenKind::Identifier) continue;
                    const bool qualified = i > *start && syntax.lexed.tokens[i - 1].range.end == token.range.begin
                        && declarations.text(syntax.lexed.tokens[i - 1].range) == ":";
                    const bool argument = i + 1 < *end && declarations.text(syntax.lexed.tokens[i + 1].range) == ":=";
                    index.discarded.push_back({*span(token.range), qualified, argument});
                }
            }
        }

        inline void ignoredUses(const Boot::AnalysisSession::Syntax& syntax) {
            const auto file = syntax.source.id();
            const auto& uri = uris.at(file);
            for (auto it = index.uses.lower_bound({uri, 0, 0}); it != index.uses.end() && it->first.uri == uri; ++it)
                if (session.types.discarded({file, it->first.begin, it->first.end})) index.discardedUses.insert(it->first);

            const Frontend::IgnoredCode code{syntax.source, syntax.lexed, syntax.parsed};
            std::optional<Frontend::FileNames> withBindings;
            std::optional<Frontend::IgnoredNameLookup> lookup;
            const auto use = [&](std::string_view text, Frontend::SourceRange at) {
                const auto name = session.names.find(text);
                if (!name) return;
                if (!lookup) {
                    const auto& resolved = session.resolved.at(file);
                    if (resolved.bindings.empty())
                        withBindings = Frontend::resolveNames(*session.index->files.at(file), *session.index, session.names, false, true);
                    lookup.emplace(*session.index, withBindings ? *withBindings : resolved, file);
                }
                const auto target = lookup->target(*name, at);
                if (target.binding && (target.status == Frontend::NameStatus::Local || aliases.contains(*target.binding))) {
                    if (const auto binding = span(*target.binding)) index.ignoredUses[*span(at)].insert(*binding);
                } else if (const auto* entry = declarations.find(target)) {
                    if (const auto binding = span(entry->name)) index.ignoredUses[*span(at)].insert(*binding);
                }
            };
            code.extensionNames(use);
            code.opaqueBranchNames(session.types, use);
        }

        inline void lexical(const Frontend::AST& ast, const Navigation& nav, const NavigationBuilder& builder, bool hasDiscarded) {
            const auto& resolved = session.resolved.at(ast.file);
            const auto& scope = session.graph.files.at(ast.file);
            auto& visible = index.visibleNames[uris.at(ast.file)];
            if (hasDiscarded) for (const auto* bindings : {&scope.names, &scope.imports, &session.graph.modules[scope.module.index].names})
                for (const auto& [name, binding] : *bindings)
                    if (const auto* entry = declarations.find(binding))
                        if (auto site = span(entry->name); site && !index.files.at(site->uri).header) visible.insert(*site);
            for (const auto& [offset, import] : scope.uses) {
                if (aliases.contains(import.name.at.source) || !import.target) continue;
                if (renaming && import.source && exportedUse(import.name.at.source, std::span(&*import.source, 1))) continue;
                if (const auto* entry = declarations.find(*import.target)) edge(import.name.at.source, entry->name, true);
            }
            for (auto it = aliases.lower_bound({ast.file, 0, 0}); it != aliases.end() && it->first.file == ast.file; ++it) {
                const auto [at, original] = *it;
                const auto uses = scope.uses.find(original.begin);
                if (uses == scope.uses.end() || !uses->second.target) continue;
                const auto alias = *span(at);
                index.declarations.emplace(alias, SymbolKind::Constant);
                visible.insert(alias);
                edge(at, at, true);
                if (exportAliases.contains(at)) index.qualifiedNames.insert(alias);
                if (const auto* entry = declarations.find(*uses->second.target))
                    if (const auto target = span(entry->name)) index.importOrigins[alias].insert(*target);
            }
            for (const auto& use : resolved.uses) {
                if (!use.name || use.range.begin == use.range.end || use.target.status == Frontend::NameStatus::Error
                    || use.target.kind == "current-module") continue;
                if (use.target.binding && aliases.contains(*use.target.binding)) {
                    edge(use.range, *use.target.binding, true);
                    continue;
                }
                if (renaming) {
                    if (use.target.kind.ends_with("-label") && use.target.binding) {
                        index.declarations.emplace(*span(*use.target.binding), SymbolKind::Label);
                        edge(*use.target.binding, *use.target.binding, true);
                        edge(use.range, *use.target.binding, true);
                        continue;
                    }
                    if (use.target.qualifiedModule) {
                        const Frontend::ImportedName origin{*use.target.qualifiedModule, *use.name};
                        if (exportedUse(use.range, std::span(&origin, 1))) continue;
                    }
                    if (use.target.status == Frontend::NameStatus::Import && use.target.binding) {
                        const auto found = scope.importOrigins.find(*use.name);
                        if (found != scope.importOrigins.end() && exportedUse(use.range, found->second)) continue;
                    }
                }
                if (nav.refinedPatternNames.contains(use.range.begin)) continue;
                const auto at = *span(use.range);
                if (const auto match = index.uses.find(at); match != index.uses.end() && !match->second.empty()) continue;
                if (const auto* entry = declarations.find(use.target)) edge(use.range, entry->name);
                else if ((use.target.kind == "member" || use.target.kind == "type-dependent") && !use.target.reflection) {
                    const auto highlight = nav.highlights.find(use.range.begin);
                    if (highlight != nav.highlights.end() && highlight->second.builtin) continue;
                    const auto reflections = session.types.reflections.find(ast.file);
                    if (reflections != session.types.reflections.end() && reflections->second.contains(use.range)) continue;
                    if (const auto* entry = builder.writtenPackMember(use)) edge(use.range, entry->name);
                    else index.unresolvedMembers.insert(at);
                }
            }
            for (const auto& [at, equivalent] : resolved.equivalentBindings)
                for (auto binding : equivalent) relate(at, binding);
        }

        inline void registerDeclarations(Frontend::FileID file) {
            for (auto it = declarations.sites.lower_bound({file, 0}); it != declarations.sites.end() && it->first.first == file; ++it) {
                const auto& entry = it->second;
                if (const auto key = span(entry.name)) {
                    index.declarations.emplace(*key, entry.kind);
                    index.uses[*key].insert(*key);
                }
                const auto parameters = [&](const auto* list) {
                    if (list) for (const auto& parameter : list->items)
                        if (parameter.name) index.namedParameters.insert(*span(parameter.name->at.source));
                };
                parameters(entry.comptime);
                if (entry.kind != SymbolKind::Operator) parameters(entry.runtime);
            }
            for (const auto& [name, binding] : session.graph.files.at(file).names)
                if (const auto* ref = std::get_if<Decl>(&binding); ref && session.graph.isExported(*ref))
                    if (const auto* entry = declarations.find(*ref)) index.qualifiedNames.insert(*span(entry->name));
        }

        inline void implementationMethods(const Declarations::Entry& requirement, const Declarations::Entry& method) {
            relate(requirement.name, method.name);
            implementation(requirement.name, method.name);
        }

        inline void relationships(const Frontend::AST& ast) {
            for (std::size_t i = 0; i < ast.decls.size(); ++i) {
                const auto& node = ast.decls[i];
                if (const auto* alias = std::get_if<Frontend::AliasDecl>(&node.syntax); alias && alias->trait && alias->name)
                    if (const auto ref = nominalTarget(ast, alias->target))
                        if (const auto* target = declarations.find(*ref))
                            index.traitAliases.emplace(*span(alias->name->at.source), *span(target->name));
                const auto* impl = std::get_if<Frontend::TraitImplementationDecl>(&node.syntax);
                const auto* enumeration = std::get_if<Frontend::EnumDecl>(&node.syntax);
                std::vector<Range> names;
                if (impl && !impl->trait.empty() && impl->trait.back().name) names.push_back(impl->trait.back().name->at.source);
                if (enumeration && enumeration->trait) {
                    const auto traits = [&](this const auto& traits, Frontend::TypeID type) -> void {
                        const auto& syntax = ast.types[type.index].syntax;
                        if (const auto* group = std::get_if<Frontend::GroupType>(&syntax)) traits(group->type);
                        else if (const auto* combination = std::get_if<Frontend::TraitCombinationType>(&syntax)) {
                            traits(combination->left);
                            traits(combination->right);
                        } else if (const auto* use = declarations.primary(ast.file, type)) names.push_back(use->range);
                    };
                    traits(*enumeration->trait);
                }
                for (auto name : names) relateImplementation(ast, name, enumeration && enumeration->name ? enumeration->name->at.source : name, impl);
            }
        }

        inline std::optional<Decl> nominalTarget(const Frontend::AST& ast, Frontend::TypeID type) const {
            const auto* node = &ast.types[type.index];
            while (const auto* group = std::get_if<Frontend::GroupType>(&node->syntax)) {
                type = group->type;
                node = &ast.types[type.index];
            }
            if (!std::holds_alternative<Frontend::NamedType>(node->syntax) && !std::holds_alternative<Frontend::PathType>(node->syntax)) return {};
            const auto* use = declarations.primary(ast.file, type);
            const auto* ref = use && use->target.identity ? std::get_if<Decl>(&*use->target.identity) : nullptr;
            return ref ? std::optional{*ref} : std::nullopt;
        }

        inline const Frontend::NameIndex::TypeMembers* implementationReceiver(const Frontend::AST& ast,
            const Frontend::TraitImplementationDecl& impl) const {
            const auto& members = session.index->members;
            if (!impl.target) {
                for (const auto& [owner, body] : members)
                    for (auto ref : body.implementations)
                        if (ref.file == ast.file && &std::get<Frontend::TraitImplementationDecl>(ast.decls[ref.declaration.index].syntax) == &impl)
                            return &body;
                return nullptr;
            }
            auto ref = nominalTarget(ast, *impl.target);
            std::set<Declarations::Site> visited;
            while (ref && visited.emplace(ref->file, ref->declaration.index).second) {
                const auto owner = session.graph.blockOwner(*ref);
                if (auto body = members.find({owner.file, owner.declaration.index}); body != members.end()) return &body->second;
                const auto& declaration = tree(ref->file);
                const auto* alias = std::get_if<Frontend::AliasDecl>(&declaration.decls[ref->declaration.index].syntax);
                if (!alias || alias->trait) break;
                ref = nominalTarget(declaration, alias->target);
            }
            return nullptr;
        }

        inline void relateImplementation(const Frontend::AST& ast, Range name, Range destination, const Frontend::TraitImplementationDecl* impl) {
            const auto& uses = session.resolved.at(ast.file).uses;
            const auto use = std::ranges::find(uses, name, &Frontend::NameUse::range);
            if (use == uses.end() || !use->target.identity) return;
            const auto* direct = std::get_if<Decl>(&*use->target.identity);
            if (!direct) return;
            auto trait = *direct;
            std::set<Declarations::Site> visited;
            while (const auto* alias = std::get_if<Frontend::AliasDecl>(&tree(trait.file).decls[trait.declaration.index].syntax)) {
                if (!visited.emplace(trait.file, trait.declaration.index).second) break;
                const auto* target = declarations.primary(trait.file, alias->target);
                const auto* ref = target && target->target.identity ? std::get_if<Decl>(&*target->target.identity) : nullptr;
                if (!ref) break;
                trait = *ref;
            }
            const auto found = declarations.traits.find({trait.file, trait.declaration.index});
            const auto* entry = declarations.find(trait);
            if (!entry || found == declarations.traits.end()) return;
            implementation(entry->name, destination);
            Frontend::NameIndex::TypeMembers members;
            if (impl) Frontend::NameIndex::addMembers(members, ast, impl->body.members);
            const auto* receiver = impl ? implementationReceiver(ast, *impl) : nullptr;
            for (const auto& [symbol, required] : found->second.names) {
                if (required.kind == "requirement" && receiver) {
                    const auto actual = receiver->names.find(symbol);
                    if (actual != receiver->names.end() && actual->second.kind == "field")
                        if (const auto* need = declarations.find(required))
                            if (const auto* field = declarations.find(actual->second)) relate(need->name, field->name);
                }
                if (required.kind != "method") continue;
                const auto* method = declarations.find(required);
                if (!method) continue;
                if (const auto actual = members.names.find(symbol); actual != members.names.end()) {
                    if (const auto* specific = declarations.find(actual->second)) implementationMethods(*method, *specific);
                } else implementation(method->name, destination);
            }
        }

        inline ProjectIndex build(llvm::StringRef method, const std::string& uri, const json::Object* position,
            unsigned pointerBits, llvm::function_ref<void()> check) {
            const bool symbols = method == "workspace/symbol" || method == "textDocument/documentSymbol";
            renaming = method == "textDocument/rename" || method == "textDocument/prepareRename";
            if (renaming) {
                for (const auto& module : session.graph.modules)
                    for (const auto& [name, routes] : module.reexportOrigins)
                        for (const auto& route : routes) if (route.alias) exportAliases.insert(*route.alias);
                for (const auto& [file, names] : session.resolved)
                    for (const auto& use : names.uses)
                        if (use.target.kind.ends_with("-label") && use.target.binding) {
                            labels.insert(use.range);
                            labels.insert(*use.target.binding);
                        }
            }
            for (const auto& syntax : session.syntax) {
                const auto& source = syntax.source;
                if (source.path().starts_with('<') && !uri.starts_with("untitled:")) continue;
                const auto where = locations.location({source.id(), 0, 0});
                uris.try_emplace(source.id(), where.uri);
                const auto open = locations.workspace.documents.find(where.uri);
                const auto version = open == locations.workspace.documents.end() ? std::nullopt : std::optional{open->second.version};
                index.files.try_emplace(where.uri, ProjectFile{source, version});
                if (!symbols) collectAliases(tree(source.id()));
            }
            for (const auto& syntax : session.syntax) {
                check();
                const auto file = syntax.source.id();
                const auto path = uris.find(file);
                if (path == uris.end()) continue;
                const auto& ast = tree(file);
                if (symbols) {
                    if (method == "textDocument/documentSymbol" && path->second != uri) continue;
                    auto& items = index.outlines[path->second];
                    const auto name = moduleName(session.graph.files.at(file).module);
                    auto* container = &items;
                    if (ast.module && !ast.module->segments.empty()) {
                        const auto at = *span(ast.module->segments.back().at.source);
                        auto& module = items.emplace_back(ProjectSymbol{name, {}, 2, {path->second, 0, syntax.source.bytes().size()}, at, {}});
                        container = &module.children;
                    }
                    for (auto root : ast.declarations) outline(ast, root, name, *container);
                    continue;
                }
                if (method == "textDocument/typeDefinition" && path->second != uri) continue;
                registerDeclarations(file);
                moduleDeclaration(ast);
                const auto previousDiscarded = index.discarded.size();
                syntaxErrors(syntax);
                auto ordinary = ResolvedNavigation(declarations, locations, syntax, false).ordinaryNames();
                NavigationBuilder builder(declarations, locations, syntax, false, pointerBits);
                auto navigation = builder.build(ordinary);
                if (method == "textDocument/typeDefinition") {
                    if (const auto offset = byteOffset(syntax.source, position))
                        for (auto target : builder.typeDefinitions(*offset, navigation))
                            if (auto place = span(target)) index.typeDefinitions.push_back(std::move(*place));
                    continue;
                }
                for (const auto* map : {&navigation.referenceSites, &navigation.referenceBindings})
                    for (const auto& [offset, site] : *map)
                        for (auto target : site.targets) {
                            const auto* entry = declarations.find(target);
                            if (entry && (entry->kind == SymbolKind::Property || entry->kind == SymbolKind::EnumMember)
                                && spelling(site.range) != spelling(target) && uris.contains(target.file)) continue;
                            if (spelling(site.range) != "module") edge(site.range, target);
                        }
                lexical(ast, navigation, builder, previousDiscarded != index.discarded.size());
                for (const auto& role : builder.refactorSites()) {
                    index.uses.erase(*span(role.at));
                    for (auto target : role.targets) edge(role.at, target);
                    if (role.left) {
                        edge(role.at, *role.left);
                        auto& spelling = index.sharedSpellings.emplace(*span(role.at),
                            ProjectIndex::SharedSpelling{*span(*role.left), {}, role.capture}).first->second;
                        for (auto target : role.targets) spelling.right.insert(*span(target));
                    }
                }
                if (renaming) ignoredUses(syntax);
                relationships(ast);
            }
            if (symbols || method == "textDocument/typeDefinition") return std::move(index);
            for (const auto& [site, blocks] : session.graph.blocks)
                if (const auto* owner = declarations.find(Decl{site.first, Frontend::DeclID{site.second}}))
                    for (auto ref : blocks) if (const auto* entry = declarations.find(ref)) {
                        relate(owner->name, entry->name);
                        if (owner->comptime && entry->comptime && owner->comptime->items.size() == entry->comptime->items.size())
                            for (std::size_t i = 0; i < owner->comptime->items.size(); ++i) {
                                const auto& first = owner->comptime->items[i].name;
                                const auto& second = entry->comptime->items[i].name;
                                if (first && second) relate(first->at.source, second->at.source);
                            }
                    }
            for (const auto& [at, target] : session.documentation.referenceSites) {
                const auto import = session.documentation.referenceImports.find(at);
                if (renaming) {
                    if (const auto found = session.documentation.referenceQualifiedNames.find(at);
                        found != session.documentation.referenceQualifiedNames.end() && exportedUse(at, std::span(&found->second, 1))) continue;
                    if (import != session.documentation.referenceImports.end() && !aliases.contains(import->second))
                        if (const auto name = session.names.find(spelling(at))) {
                            const auto& origins = session.graph.files.at(at.file).importOrigins;
                            if (const auto found = origins.find(*name); found != origins.end() && exportedUse(at, found->second)) continue;
                        }
                }
                edge(at, import != session.documentation.referenceImports.end() && aliases.contains(import->second) ? import->second : target);
            }
            session.forEachDiagnostic([&](const Frontend::Diagnostic& d) {
                if (d.severity == Frontend::DiagnosticSeverity::Error)
                    if (auto at = span(d.range)) {
                        if (llvm::StringRef(d.code).starts_with("parse.")) index.broken.try_emplace(at->uri, *at);
                        index.errors.emplace_back(std::move(*at), d.code + " " + d.message);
                    }
            }, [](const Boot::HeaderDiagnostic&, std::string_view, Frontend::DiagnosticSeverity) {});
            return std::move(index);
        }
    };
} // namespace AOO::LSP