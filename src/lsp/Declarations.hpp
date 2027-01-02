#pragma once

#include <algorithm>
#include <cstddef>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include "AnalysisSession.hpp"
#include "Navigation.hpp"
#include "TargetConditions.hpp"

namespace AOO::LSP {
    // NameTarget::binding can point at an import (even a wildcard). Index the
    // declaration identities separately, including individual comma declarators.
    struct Declarations {
        using Kind = SymbolKind;
        using Site = std::pair<Frontend::FileID, std::size_t>;
        using Key = std::tuple<Frontend::FileID, std::size_t, std::size_t>;
        static constexpr std::size_t fieldDefaultCharacters = 80; // Unicode code points in a single-line preview

        struct Entry {
            Frontend::SourceRange name;
            Kind kind;
            std::string signature;
            std::optional<Frontend::TypeID> type{};
            const Frontend::ComptimeParameterList* comptime = nullptr;
            const Frontend::Parameters* runtime = nullptr;
            std::optional<Frontend::SourceRange> documentation{};
            bool inferred = false;
            bool alias = false;
            bool valueParameter = false;
            std::optional<Frontend::TypeID> result{};
            bool view = false;
            std::string prototype{};
            const Frontend::ComptimeParameterList* owner = nullptr;
            std::optional<std::size_t> signatureName{};
            std::string exported{};
            std::string exportDetails{};
            bool nativeOnly = false;
            const Frontend::AliasDecl* typeAlias = nullptr;
            bool topLevel = false;
            std::optional<std::pair<std::size_t, std::size_t>> implementedReceiver;
            bool implementationParameter = false;
            bool fieldPack = false;
            std::optional<Frontend::TypeID> variantPayload;
            std::string nativeDocumentation;
            std::optional<Frontend::TypeID> receiverType;
            std::optional<Frontend::TypeID> implementationTarget;
            bool enumParameter = false;
            bool compilerVariant = false;
        };

        struct ImportBinding {
            std::string original;
            bool alias = false;
        };

        const Boot::AnalysisSession& session;
        std::map<Site, ImportBinding> importSites;
        std::map<Site, ImportBinding> importHovers;
        std::map<Site, Entry> sites;
        std::map<Frontend::FileID, std::vector<Frontend::SourceRange>> parameterMarkers;
        std::map<Site, Frontend::NameIndex::TypeMembers> traits;

        inline explicit Declarations(const Boot::AnalysisSession& session) : session(session) {
            for (const auto& file : session.syntax) syntaxTrees.emplace(file.source.id(), &file.parsed);
            for (const auto& input : session.program) {
                if (input.compilerProvided) {
                    collectCompilerVariants(input.ast);
                    continue;
                }
                collect(input.ast);
                collectImports(input.ast);
            }
            // Constraints can name a later declaration or an imported trait.
            for (auto* entry : constrained) {
                if (traitConstraint(entry->name.file, *entry->type)) entry->kind = Kind::TypeParameter;
                else {
                    entry->valueParameter = true;
                    entry->signature.insert(0, "(comptime) ");
                }
            }
        }

        inline std::string text(Frontend::SourceRange at) const {
            const auto bytes = session.sources.file(at.file).bytes();
            return std::string(bytes.substr(at.begin, at.end - at.begin));
        }

        inline const Entry* find(Frontend::SourceRange at) const {
            const auto it = sites.find({at.file, at.begin});
            return it == sites.end() ? nullptr : &it->second;
        }

        inline bool traitParameter(Site site) const {
            return traitParameters.contains(site);
        }

        inline bool compilerProvided(Frontend::FileID file) const {
            const auto input = session.index->files.find(file);
            return input != session.index->files.end() && input->second->compilerProvided;
        }

        inline const Entry* find(Frontend::DeclarationRef ref, bool variant = false) const {
            const auto& table = variant ? variants : declarations;
            const auto it = table.find({ref.file, ref.declaration.index, ref.declarator});
            return it == table.end() ? nullptr : it->second;
        }

        inline const Entry* find(const Frontend::ModuleBinding& binding, bool variant = false) const {
            if (const auto* ref = std::get_if<Frontend::DeclarationRef>(&binding)) return find(*ref, variant);
            if (const auto* id = std::get_if<Frontend::ModuleID>(&binding)) {
                const auto it = modules.find(id->index);
                if (it != modules.end()) return it->second;
            }
            return nullptr;
        }

        inline const Entry* find(const Frontend::NameTarget& target) const {
            if (target.identity) return find(*target.identity, target.kind == "variant");
            if (target.binding) return find(*target.binding);
            return nullptr;
        }

        inline std::optional<Entry> implicitTraitSelf(const Frontend::NameUse& use) const {
            if (use.target.status != Frontend::NameStatus::Deferred || use.target.kind != "type-dependent" || use.target.binding
                || !use.name || session.names.text(*use.name) != "self") return {};
            const auto* id = std::get_if<Frontend::ExprID>(&use.node);
            const auto& ast = session.index->files.at(use.range.file)->ast;
            // The resolver marks the literal inside type(self) this way when
            // it is in a trait and there is no receiver binding in scope.
            if (!id || !std::holds_alternative<Frontend::LiteralExpr>(ast.exprs[id->index].syntax)) return {};
            const Frontend::TraitDecl* owner = nullptr;
            for (auto it = traits.lower_bound({ast.file, 0}); it != traits.end() && it->first.first == ast.file; ++it) {
                const auto& trait = std::get<Frontend::TraitDecl>(ast.decls[it->first.second].syntax);
                const auto body = trait.body.at.source;
                if (trait.name && body.begin <= use.range.begin && use.range.end <= body.end
                    && (!owner || body.begin > owner->body.at.source.begin)) owner = &trait;
            }
            if (!owner) return {};
            return Entry{owner->name->at.source, Kind::Self, ownerName(*owner) + " type(self)"};
        }

        inline const Frontend::NameUse* primary(Frontend::FileID file, Frontend::TypeOrExpr id) const {
            const auto& resolved = session.resolved.at(file);
            const auto& uses = std::holds_alternative<Frontend::TypeID>(id) ?
                resolved.types[std::get<Frontend::TypeID>(id).index] :
                resolved.expressions[std::get<Frontend::ExprID>(id).index];
            return uses.empty() ? nullptr : &resolved.uses[uses.back()];
        }

        inline std::string defaultPreview(Frontend::SourceRange at) const {
            const auto bytes = text(at);
            if (bytes.empty()) return {};
            std::size_t offset = 0;
            for (std::size_t count = 0; count < fieldDefaultCharacters && offset < bytes.size(); ++count) {
                if (bytes[offset] == '\r' || bytes[offset] == '\n') return "...";
                offset += Frontend::decodeUTF8(bytes, offset).width;
            }
            return offset == bytes.size() ? std::string(bytes) : "...";
        }

    private:
        std::map<Key, const Entry*> declarations, variants;
        std::map<Key, Entry> compilerVariants;
        std::map<std::size_t, const Entry*> modules;
        std::map<Frontend::FileID, const Frontend::ParseResult*> syntaxTrees;
        std::set<Site> traitParameters;
        std::vector<Entry*> constrained;

        // Generated variants have a display and identity, but no entry in the source-site index.
        inline void collectCompilerVariants(const Frontend::AST& ast) {
            for (std::size_t i = 0; i < ast.decls.size(); ++i) {
                const auto* type = std::get_if<Frontend::EnumDecl>(&ast.decls[i].syntax);
                if (!type || !type->name) continue;
                const auto name = session.names.text(type->name->symbol);
                for (std::size_t slot = 0; slot < type->body.variants.size(); ++slot) {
                    const auto* item = std::get_if<Frontend::Variant>(&type->body.variants[slot]);
                    if (!item || !item->name) continue;
                    const Key key{ast.file, i, slot};
                    const auto at = item->name->at.source;
                    auto& entry = compilerVariants.try_emplace(key, Entry{at, Kind::EnumMember, targetVariantSignature(name, text(at))}).first->second;
                    entry.variantPayload = item->payload;
                    entry.compilerVariant = true;
                    variants.emplace(key, &entry);
                }
            }
        }

        inline bool traitConstraint(Frontend::FileID file, Frontend::TypeID id) const {
            const auto& syntax = session.index->files.at(file)->ast.types[id.index].syntax;
            if (const auto* group = std::get_if<Frontend::GroupType>(&syntax)) return traitConstraint(file, group->type);
            if (std::holds_alternative<Frontend::TraitCombinationType>(syntax) || std::holds_alternative<Frontend::TraitFoldType>(syntax)) return true;
            const auto* use = primary(file, id);
            const auto* entry = use ? find(use->target) : nullptr;
            return entry && (entry->kind == Kind::Interface || traitParameters.contains({entry->name.file, entry->name.begin}));
        }

        // The AST origin of a declared operator is the whole declaration.
        // Only the adjacent tokens of its name form a single semantic token.
        inline Frontend::SourceRange operatorName(Frontend::ASTOrigin origin) const {
            const auto& tree = *syntaxTrees.at(origin.source.file);
            Frontend::SourceRange name{origin.source.file, 0, 0};
            for (const auto child : tree.nodes[origin.origin].children) {
                const auto& leaf = tree.nodes[child].leaf;
                if (!leaf) continue;
                if (!name.end) {
                    if (text(leaf->range) == "op") name = leaf->range;
                }
                else if (leaf->range.begin == name.end) name.end = leaf->range.end;
                else break;
            }
            return name;
        }

        inline Entry* add(Frontend::SourceRange name, Kind kind, std::string signature, std::optional<Frontend::TypeID> type = {}) {
            if (name.begin >= name.end) return nullptr;
            return &sites.try_emplace({name.file, name.begin}, Entry{name, kind, std::move(signature), type}).first->second;
        }

        inline Kind binding(Frontend::FileID file, std::optional<Frontend::TypeID> type) const {
            if (!type) return Kind::Constant;
            const auto& syntax = session.index->files.at(file)->ast.types[type->index].syntax;
            if (const auto* group = std::get_if<Frontend::GroupType>(&syntax)) return binding(file, group->type);
            const auto* qualifier = std::get_if<Frontend::QualifierType>(&syntax);
            return qualifier && session.names.text(qualifier->qualifier) == "!" ? Kind::Mutable : Kind::Constant;
        }

        inline void comptimeParameter(const Frontend::ComptimeParameter& param, bool implementation = false) {
            if (!param.name) return;
            const auto name = param.name->at.source;
            auto* entry = add(name, param.category ? Kind::TypeParameter : Kind::Constant, text(param.at.source), param.constraint);
            if (!entry) return;
            entry->implementationParameter |= implementation;
            entry->enumParameter = param.category && session.names.text(*param.category) == "enum";
            if (param.category && session.names.text(*param.category) == "trait") traitParameters.emplace(name.file, name.begin);
            if (param.constraint) constrained.push_back(entry);
        }

        inline void parameters(const std::optional<Frontend::ComptimeParameterList>& list, Entry* owner) {
            if (!list) return;
            if (owner) owner->comptime = &*list;
            for (const auto& param : list->items) comptimeParameter(param);
        }

        inline void parameters(const Frontend::Parameters& list, Entry* owner = nullptr, const std::string& receiver = {},
            std::optional<Frontend::TypeID> receiverType = {}) {
            if (owner) owner->runtime = &list;
            for (const auto& param : list.items) {
                const auto at = param.at.source;
                if (param.transfer) parameterMarkers[at.file].push_back({at.file, at.begin, at.begin + 1});
                if (param.mutableReceiver && param.name) {
                    const auto end = param.name->at.source.end;
                    parameterMarkers[at.file].push_back({at.file, end, end + 1});
                }
                if (!param.name) continue;
                auto description = text(param.at.source);
                if (param.receiver && !receiver.empty())
                    description = (param.transfer ? "~" : "") + receiver + (param.mutableReceiver ? "! self" : " self");
                const auto kind = param.receiver ? Kind::Self : binding(param.at.source.file, param.type);
                const auto label = param.transfer ? "(local) " : "(view) ";
                if (auto* entry = add(param.name->at.source, kind, label + description, param.type)) {
                    entry->view = !param.receiver && !param.transfer;
                    if (param.receiver) entry->receiverType = receiverType;
                }
            }
        }

        inline void variable(const Frontend::AST& ast, const std::optional<Frontend::SpelledName>& name, std::optional<Frontend::TypeID> type = {}, bool view = false, bool mut = false, bool capture = false) {
            if (!name) return;
            std::string signature = capture ? "(capture) " : view ? "(view) " : "(local) ";
            signature += type ? text(ast.types[type->index].source) : mut ? "auto!" :
                                                                            "auto";
            if (auto* entry = add(name->at.source, mut ? Kind::Mutable : binding(ast.file, type), signature + " " + text(name->at.source), type)) {
                entry->inferred = !type;
                entry->view = view;
            }
        }

        // The owner in a member signature uses parameter names, not constraints
        // or defaults. Impl blocks name their concrete target.
        struct Owner {
            std::string name;
            const Frontend::ComptimeParameterList* parameters = nullptr;
            bool outOfLineImplementation = false;
            std::optional<Frontend::TypeID> receiverType;
        };

        inline void members(const Frontend::AST& ast, const std::vector<Frontend::DeclID>& body, const Owner& owner, std::map<std::size_t, Owner>& owners) {
            for (auto id : body) {
                if (const auto* wrapper = std::get_if<Frontend::MemberDecl>(&ast.decls[id.index].syntax)) id = wrapper->declaration;
                owners.emplace(id.index, owner);
                if (const auto* impl = std::get_if<Frontend::TraitImplementationDecl>(&ast.decls[id.index].syntax))
                    members(ast, impl->body.members, owner, owners);
            }
        }

        inline std::string ownerName(const auto& decl) const {
            if (!decl.name) return {};
            auto owner = text(decl.name->at.source);
            if (decl.parameters) {
                owner += "<";
                for (const auto& param : decl.parameters->items) {
                    if (&param != &decl.parameters->items.front()) owner += ", ";
                    if (param.name) owner += text(param.name->at.source);
                }
                owner += ">";
            }
            return owner;
        }

        inline void label(Frontend::SourceRange at) {
            add(at, Kind::Label, "(label) " + text(at));
        }

        inline void label(const std::optional<Frontend::SpelledName>& name) {
            if (name) label(name->at.source);
        }

        inline void module(const Frontend::AST& ast) {
            if (!ast.module || session.imports.translatedFiles.contains(ast.file)) return;
            Frontend::ModuleID id{0};
            std::string path;
            const auto& segments = ast.module->segments;
            for (const auto& part : segments) {
                const auto& children = session.graph.modules[id.index].children;
                const auto child = children.find(part.symbol);
                if (child == children.end()) break;
                id = child->second;
                if (!path.empty()) path += ":";
                path += text(part.at.source);
                auto* entry = add(part.at.source, Kind::Namespace, "module " + path);
                // Prefer an explicit module over a prefix of a longer module.
                if (&part == &segments.back()) modules[id.index] = entry;
                else modules.try_emplace(id.index, entry);
            }
        }

        inline void collectImports(const Frontend::AST& ast) {
            const auto& scope = session.graph.files.at(ast.file);
            for (auto id : ast.declarations) {
                if (const auto* wrapper = std::get_if<Frontend::ExportDecl>(&ast.decls[id.index].syntax)) id = wrapper->declaration;
                const auto* decl = std::get_if<Frontend::ImportDecl>(&ast.decls[id.index].syntax);
                if (!decl || decl->reexport) continue;
                auto item = [&](const Frontend::SpelledName& original, const std::optional<Frontend::SpelledName>& alias) {
                    if (alias && session.names.text(alias->symbol) == "void") return;
                    const auto at = original.at.source;
                    const auto use = scope.uses.find(at.begin);
                    if (use == scope.uses.end() || !use->second.target) return;
                    ImportBinding binding{text(at)};
                    importHovers.emplace(Site{ast.file, at.begin}, binding);
                    binding.alias = alias.has_value();
                    const auto site = alias ? alias->at.source : at;
                    importSites.emplace(Site{ast.file, site.begin}, binding);
                    if (alias) importHovers.emplace(Site{ast.file, site.begin}, std::move(binding));
                };
                auto walk = [&](auto&& self, const Frontend::ImportBranch& part) -> void {
                    if (const auto* name = std::get_if<Frontend::ImportName>(&part.syntax)) {
                        if (name->children.empty() && !name->path.empty()) item(name->path.back(), name->alias);
                        for (const auto& child : name->children) self(self, child);
                    }
                    else if (const auto* group = std::get_if<Frontend::ImportGroup>(&part.syntax))
                        for (const auto& child : group->branches) self(self, child);
                    else if (const auto* star = std::get_if<Frontend::ImportWildcard>(&part.syntax))
                        importSites.emplace(Site{ast.file, star->at.source.begin}, ImportBinding{});
                };
                if (decl->tail) walk(walk, *decl->tail);
                else if (!decl->root.empty()) item(decl->root.back(), decl->alias);
            }
        }

        inline void collect(const Frontend::AST& ast) {
            module(ast);
            std::set<std::size_t> top;
            std::map<std::size_t, std::string_view> exports;
            std::map<std::size_t, Owner> owners;
            std::map<std::size_t, std::size_t> implementationTargets;
            for (auto id : ast.declarations) {
                if (auto* wrapper = std::get_if<Frontend::ExportDecl>(&ast.decls[id.index].syntax)) {
                    id = wrapper->declaration;
                    exports[id.index] = wrapper->cLinkage ? "export \"C\" " : "export ";
                }
                if (const auto* wrapper = std::get_if<Frontend::TopLevelVisibilityDecl>(&ast.decls[id.index].syntax)) {
                    id = wrapper->declaration;
                    exports[id.index] = session.names.text(wrapper->effectiveVisibility) == "public" ? "public " : "private ";
                }
                top.insert(id.index);
                const auto& syntax = ast.decls[id.index].syntax;
                auto collectBody = [&](const auto& decl) { members(ast, decl.body.members, {ownerName(decl), decl.parameters ? &*decl.parameters : nullptr}, owners); };
                if (auto* type = std::get_if<Frontend::TypeDecl>(&syntax)) collectBody(*type);
                if (auto* enumeration = std::get_if<Frontend::EnumDecl>(&syntax)) collectBody(*enumeration);
                if (auto* trait = std::get_if<Frontend::TraitDecl>(&syntax)) collectBody(*trait);
                if (auto* impl = std::get_if<Frontend::TraitImplementationDecl>(&syntax); impl && impl->target)
                    members(ast, impl->body.members, {text(ast.types[impl->target->index].source), nullptr, true, impl->target}, owners);
            }
            for (std::size_t i = 0; i < ast.decls.size(); ++i) {
                const auto& node = ast.decls[i];
                if (const auto* impl = std::get_if<Frontend::TraitImplementationDecl>(&node.syntax); impl && impl->target) {
                    const auto at = ast.types[impl->target->index].source;
                    implementationTargets.emplace(at.begin, at.end);
                }
                const auto found = owners.find(i);
                const auto owner = found == owners.end() ? std::string{} : found->second.name;
                const auto receiverType = found == owners.end() ? std::nullopt : found->second.receiverType;
                const auto prefix = owner.empty() ? std::string{} : owner + ":";
                auto signature = [&](std::size_t end, std::optional<Frontend::SourceRange> name = {}) {
                    auto value = llvm::StringRef(text({ast.file, node.source.begin, std::max(node.source.begin, end)})).rtrim(" \t\r\n;").str();
                    if (name && !prefix.empty() && name->begin >= node.source.begin && name->begin - node.source.begin <= value.size())
                        value.insert(name->begin - node.source.begin, prefix);
                    return value;
                };
                auto declare = [&](Frontend::SourceRange name, Kind kind, std::string description, std::size_t slot = 0, std::optional<Frontend::TypeID> type = {}, std::optional<std::size_t> nameOffset = {}) {
                    std::string prototype, nativeDocumentation;
                    bool nativeOnly = false;
                    if (!nameOffset && top.contains(i) && name.begin >= node.source.begin)
                        nameOffset = name.begin - node.source.begin;
                    if (auto it = session.cDisplay.find({ast.file, i}); it != session.cDisplay.end()) {
                        const auto& native = it->second;
                        prototype = native.prototype;
                        nativeDocumentation = native.documentation;
                        if (native.parameters) {
                            // Keep the translated types, but discard synthetic parameter names.
                            const auto& fn = std::get<Frontend::FunctionDecl>(node.syntax);
                            description = text(ast.types[fn.result.index].source) + " ";
                            nameOffset = description.size();
                            description += text(name) + "(";
                            for (std::size_t index = 0; index < native.parameters->size(); ++index) {
                                if (index) description += ", ";
                                const auto& translated = fn.parameters.items.at(index);
                                if (translated.type) description += "~" + text(ast.types[translated.type->index].source);
                                if (!(*native.parameters)[index].empty()) description += " " + (*native.parameters)[index];
                            }
                            if (native.variadic) description += native.parameters->empty() ? "..." : ", ...";
                            description += ")";
                        }
                        else {
                            nativeOnly = !nameOffset || *nameOffset >= description.size();
                            if (nativeOnly) description = prototype;
                        }
                    }
                    auto* entry = add(name, kind, std::move(description), type);
                    if (entry) {
                        entry->prototype = std::move(prototype);
                        entry->nativeDocumentation = std::move(nativeDocumentation);
                        entry->nativeOnly = nativeOnly;
                        entry->topLevel = top.contains(i);
                        entry->signatureName = nameOffset;
                        if (const auto found = exports.find(i); found != exports.end()) entry->exported = found->second;
                        const auto& sites = session.graph.exportSites;
                        const auto owner = session.graph.blockOwner({ast.file, Frontend::DeclID{i}, slot});
                        if (const auto found = sites.find(session.graph.exportKey(owner)); found != sites.end()) {
                            for (const auto& [alias, at] : found->second) {
                                const auto& source = session.sources.file(at.file);
                                if (!entry->exportDetails.empty()) entry->exportDetails += "\n\n";
                                entry->exportDetails += "Exported as " + Frontend::diagnosticCode(session.names.text(alias))
                                    + " in " + std::string(source.path()) + ":" + std::to_string(source.lineIndex(at.begin) + 1) + ".";
                            }
                        }
                        if (found != owners.end()) {
                            entry->owner = found->second.parameters;
                            entry->implementationTarget = receiverType;
                        }
                    }
                    declarations[{ast.file, i, slot}] = entry;
                    return entry;
                };
                auto named = [&](const auto& decl, Kind kind, std::size_t end) {
                    auto* entry = decl.name ? declare(decl.name->at.source, kind, signature(end)) : nullptr;
                    parameters(decl.parameters, entry);
                    return entry;
                };
                if (const auto* fn = std::get_if<Frontend::FunctionDecl>(&node.syntax)) {
                    const auto end = fn->body ? ast.stmts[fn->body->index].source.begin : node.source.end;
                    const auto kind = top.contains(i) ? Kind::Function : Kind::Method;
                    auto* entry = fn->name ? declare(fn->name->at.source, kind, signature(end, fn->name->at.source)) : nullptr;
                    if (entry) {
                        entry->result = fn->result;
                        if (found != owners.end() && found->second.outOfLineImplementation)
                            entry->implementedReceiver = std::pair{fn->name->at.source.begin - node.source.begin, owner.size()};
                    }
                    parameters(fn->parameters, entry, owner, receiverType);
                    parameters(fn->comptimeParameters, entry);
                }
                else if (const auto* op = std::get_if<Frontend::OperatorDecl>(&node.syntax)) {
                    const auto end = op->body ? ast.stmts[op->body->index].source.begin : node.source.end;
                    auto name = operatorName(op->operation.at);
                    auto* entry = declare(name, Kind::Operator, signature(end, name));
                    if (entry) {
                        entry->documentation = node.source;
                        entry->result = op->result;
                    }
                    parameters(op->comptimeParameters, entry);
                    parameters(op->parameters, entry, owner, receiverType);
                }
                else if (const auto* type = std::get_if<Frontend::TypeDecl>(&node.syntax)) named(*type, Kind::Struct, type->body.at.source.begin);
                else if (const auto* trait = std::get_if<Frontend::TraitDecl>(&node.syntax)) {
                    named(*trait, Kind::Interface, trait->body.at.source.begin);
                    auto& table = traits[{ast.file, i}];
                    table.typeBodies.push_back(trait->body.at.source);
                    Frontend::NameIndex::addMembers(table, ast, trait->body.members);
                }
                else if (const auto* alias = std::get_if<Frontend::AliasDecl>(&node.syntax)) {
                    if (auto* entry = named(*alias, alias->trait ? Kind::Interface : Kind::Type, node.source.end)) {
                        entry->alias = true;
                        if (!alias->trait) entry->typeAlias = alias;
                    }
                }
                else if (const auto* enumeration = std::get_if<Frontend::EnumDecl>(&node.syntax)) {
                    named(*enumeration, Kind::Enum, enumeration->body.at.source.begin);
                    const auto& items = enumeration->body.variants;
                    for (std::size_t slot = 0; slot < items.size(); ++slot) {
                        const auto* item = std::get_if<Frontend::Variant>(&items[slot]);
                        if (item && item->name) {
                            auto* entry = add(item->name->at.source, Kind::EnumMember, "(variant) " + ownerName(*enumeration) + ":" + text(item->at.source));
                            if (entry) entry->variantPayload = item->payload;
                            variants[{ast.file, i, slot}] = entry;
                        }
                    }
                }
                else if (const auto* vars = std::get_if<Frontend::VariableDecl>(&node.syntax)) {
                    for (std::size_t slot = 0; slot < vars->declarators.size(); ++slot) {
                        const auto& var = vars->declarators[slot];
                        if (!var.name) {
                            parameters(var.comptimeParameters, nullptr);
                            continue;
                        }
                        auto name = var.name->at.source;
                        std::string description = var.comptimeParameters ? "(comptime) " : top.contains(i) ? "(global) " :
                                                                                                             "(local) ";
                        description += text(ast.types[vars->type.index].source) + " ";
                        const auto nameOffset = description.size();
                        description += text(name);
                        if (var.comptimeParameters) description += text(var.comptimeParameters->at.source);
                        parameters(var.comptimeParameters, declare(name, var.comptimeParameters ? Kind::Constant : binding(ast.file, vars->type), std::move(description), slot, vars->type, nameOffset));
                    }
                }
                else if (const auto* fields = std::get_if<Frontend::FieldDecl>(&node.syntax)) {
                    for (std::size_t slot = 0; slot < fields->fields.size(); ++slot) {
                        const auto& field = fields->fields[slot];
                        if (!field.name) continue;
                        auto name = field.name->at.source;
                        auto description = "(field) " + text(ast.types[fields->type.index].source) + " " + prefix + text(name);
                        if (field.initializer) {
                            const auto preview = defaultPreview(ast.exprs[field.initializer->index].source);
                            if (!preview.empty()) description += " = " + preview;
                        }
                        if (auto* entry = declare(name, Kind::Property, std::move(description), slot, fields->type)) entry->fieldPack = fields->pack;
                    }
                }
                else if (const auto* field = std::get_if<Frontend::FieldRequirementDecl>(&node.syntax)) {
                    if (field->name) declare(field->name->at.source, Kind::Property, "(field) " + signature(node.source.end, field->name->at.source), 0, field->type);
                }
                else if (const auto* dtor = std::get_if<Frontend::DestructorDecl>(&node.syntax)) {
                    if (dtor->receiver)
                        add(dtor->receiver->at.source, Kind::Self, "(local) ~" + owner + (dtor->mutableReceiver ? "! self" : " self"));
                }
            }
            for (const auto& node : ast.stmts) {
                if (const auto* loop = std::get_if<Frontend::ForStmt>(&node.syntax)) {
                    label(loop->label);
                    if (loop->head) {
                        if (const auto* head = std::get_if<Frontend::IteratorFor>(&*loop->head)) variable(ast, head->name, head->type, true);
                        if (const auto* head = std::get_if<Frontend::ConditionHead>(&*loop->head)) variable(ast, head->name, head->type);
                    }
                }
                else if (const auto* branch = std::get_if<Frontend::IfStmt>(&node.syntax)) {
                    label(branch->label);
                    variable(ast, branch->head.name, branch->head.type);
                }
                else if (const auto* unpack = std::get_if<Frontend::DestructuringStmt>(&node.syntax)) {
                    for (const auto& slot : unpack->bindings)
                        if (const auto* name = unpack->names(slot).first) variable(ast, *name, {}, false, unpack->mutableBindings);
                }
            }
            const auto targetParameter = [&](const Frontend::ComptimeParameter& param) {
                const auto at = param.at.source;
                const auto after = implementationTargets.upper_bound(at.begin);
                if (after != implementationTargets.begin() && at.end <= std::prev(after)->second) comptimeParameter(param, true);
            };
            const auto targetArguments = [&](const std::optional<Frontend::ComptimeArgumentList>& args) {
                if (!args || implementationTargets.empty()) return;
                for (const auto& item : args->items)
                    if (const auto* param = std::get_if<Frontend::ComptimeParameter>(&item)) targetParameter(*param);
            };
            for (const auto& node : ast.exprs) {
                if (const auto* branch = std::get_if<Frontend::IfExpr>(&node.syntax)) {
                    label(branch->label);
                    variable(ast, branch->head.name, branch->head.type);
                }
                else if (const auto* match = std::get_if<Frontend::MatchExpr>(&node.syntax)) label(match->label);
                else if (const auto* lambda = std::get_if<Frontend::LambdaExpr>(&node.syntax)) {
                    parameters(lambda->parameters);
                    for (const auto& item : lambda->captures.items) variable(ast, item.name, item.type, false, false, true);
                }
                else if (const auto* name = std::get_if<Frontend::NameExpr>(&node.syntax)) targetArguments(name->arguments);
                else if (const auto* path = std::get_if<Frontend::PathExpr>(&node.syntax)) targetArguments(path->segment.arguments);
                else if (const auto* member = std::get_if<Frontend::MemberExpr>(&node.syntax)) targetArguments(member->member.arguments);
            }
            for (const auto& node : ast.types) {
                if (const auto* fn = std::get_if<Frontend::FunctionType>(&node.syntax)) parameters(fn->parameters);
                else if (const auto* fn = std::get_if<Frontend::ClosureType>(&node.syntax)) parameters(fn->parameters);
                else if (const auto* param = std::get_if<Frontend::ImplementationParameterType>(&node.syntax)) targetParameter(param->parameter);
                else if (const auto* array = std::get_if<Frontend::ArrayType>(&node.syntax); array && array->lengthParameter) targetParameter(*array->lengthParameter);
                else if (const auto* name = std::get_if<Frontend::NamedType>(&node.syntax)) targetArguments(name->arguments);
                else if (const auto* path = std::get_if<Frontend::PathType>(&node.syntax)) targetArguments(path->segment.arguments);
            }
            // Pattern bindings can be expressions syntactically.
            for (const auto& use : session.resolved.at(ast.file).uses) {
                if (use.target.status != Frontend::NameStatus::Local || !use.target.binding || find(*use.target.binding)) continue;
                const auto at = *use.target.binding;
                if (use.target.kind == "expansion-label") label(at);
                else add(at, Kind::Constant, text(at));
            }
        }
    };
} // namespace AOO::LSP