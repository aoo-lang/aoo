#pragma once

#include <memory>
#include <type_traits>

#include "Declarations.hpp"

namespace AOO::LSP {
    // These facts belong to member uses, even when their receivers were declared
    // outside the branch. They never replace the types used by other hovers.
    struct BranchMembers {
        using Entry = Declarations::Entry;
        using Site = Declarations::Site;
        using Kind = Declarations::Kind;
        struct Arguments;
        struct Type {
            Frontend::FileID file;
            Frontend::TypeOrExpr node;
            std::shared_ptr<const Arguments> arguments{};
        };
        struct Arguments {
            std::map<Site, Type> values;
        };
        struct Match {
            bool narrowed = false;
            bool disagree = false;
            const Entry* entry = nullptr;
            std::vector<Type> owners;
        };
        struct Bindings {
            const std::map<std::size_t, Frontend::ExprID>& initializers;
            const std::set<std::size_t>& conditional;
        };

        const Declarations& declarations;
        const Frontend::AST& ast;

        inline BranchMembers(const Declarations& declarations, const Frontend::AST& ast) : declarations(declarations), ast(ast) {}

        inline void build() {
            for (const auto& node : ast.stmts)
                if (const auto* branch = std::get_if<Frontend::IfStmt>(&node.syntax); branch && !branch->head.type)
                    add(branch->head.condition, ast.stmts[branch->thenBranch.index].source);
            for (const auto& node : ast.exprs) {
                if (const auto* branch = std::get_if<Frontend::IfExpr>(&node.syntax); branch && !branch->head.type)
                    add(branch->head.condition, std::visit([&](auto id) {
                        if constexpr (std::is_same_v<decltype(id), Frontend::StmtID>) return ast.stmts[id.index].source;
                        else return ast.exprs[id.index].source;
                    }, branch->thenBranch));
            }
            if (branches.empty()) return;
            for (auto& [parameter, regions] : branches)
                std::ranges::sort(regions, [](const Region& a, const Region& b) {
                    if (a.range.begin != b.range.begin) return a.range.begin < b.range.begin;
                    return a.range.end > b.range.end;
                });
            std::ranges::sort(branchRanges, {}, &Frontend::SourceRange::begin);
            for (std::size_t i = 1; i < branchRanges.size(); ++i)
                branchRanges[i].end = std::max(branchRanges[i].end, branchRanges[i - 1].end);
            for (const auto& node : ast.exprs) if (const auto* lambda = std::get_if<Frontend::LambdaExpr>(&node.syntax))
                for (const auto& capture : lambda->captures.items)
                    if (capture.name && capture.initializer) captureInitializers.try_emplace(capture.name->at.source.begin, *capture.initializer);
            for (const auto& node : ast.stmts) {
                const auto* loop = std::get_if<Frontend::ForStmt>(&node.syntax);
                if (!loop || !loop->head) continue;
                if (const auto* head = std::get_if<Frontend::IteratorFor>(&*loop->head); head && head->name && !head->category)
                    iterables.try_emplace(head->name->at.source.begin, head->iterable);
            }
            for (const auto& use : declarations.session.resolved.at(ast.file).uses) {
                const auto* expr = std::get_if<Frontend::ExprID>(&use.node);
                if (expr && std::holds_alternative<Frontend::LambdaExpr>(ast.exprs[expr->index].syntax))
                    if (const auto* entry = declarations.find(use.target)) captures.try_emplace(use.range.begin, entry);
            }
        }

        inline Match access(const Frontend::MemberExpr& access, Frontend::Symbol name, Frontend::SourceRange at, Bindings bindings) {
            if (!inBranch(at)) return {};
            Match result;
            auto types = receiver(access.operand, at, bindings, result);
            return lookup(std::move(result), types, name, at, access.dereference ? Access::Arrow : Access::Dot);
        }

        inline Match path(const Frontend::PathExpr& path, Frontend::Symbol name, Frontend::SourceRange at) {
            if (!inBranch(at)) return {};
            Match result;
            std::vector<Owner> types;
            owners({ast.file, path.base}, at, result, types);
            return lookup(std::move(result), types, name, at, Access::Path);
        }

        static inline std::optional<Type> writtenArgument(const Declarations& declarations, Type type,
                                                           Frontend::SourceRange binding) {
            const auto* use = declarations.primary(type.file, type.node);
            const auto* owner = use ? declarations.find(use->target) : nullptr;
            const auto* args = writtenArguments(declarations.session.index->files.at(type.file)->ast, type.node);
            if (!owner || !owner->comptime || !args) return {};
            for (std::size_t i = 0; i < owner->comptime->items.size(); ++i) {
                const auto& param = owner->comptime->items[i];
                if (param.pack) break;
                if (!param.name || param.name->at.source != binding) continue;
                for (std::size_t j = 0; j < args->items.size(); ++j) {
                    const auto* arg = std::get_if<Frontend::ComptimeArgument>(&args->items[j]);
                    if (!arg || arg->expansion) return {};
                    if (arg->name ? arg->name->symbol != param.name->symbol : j != i) continue;
                    if (arg->value) return Type{type.file, *arg->value, type.arguments};
                }
                break;
            }
            return {};
        }

    private:
        enum struct Access { Dot, Arrow, Path };
        using Candidates = std::vector<Frontend::TypeOrExpr>;
        using Facts = std::map<Site, Candidates>;
        struct Region {
            Frontend::SourceRange range;
            Candidates candidates;
        };
        struct Owner {
            Type written;
            Type definition;
            std::optional<Frontend::DeclarationRef> ref;
            std::string qualifiers;
            bool unresolvedParameter = false;
        };
        std::map<Site, std::vector<Region>> branches;
        std::vector<Frontend::SourceRange> branchRanges;
        std::map<std::size_t, const Entry*> captures;
        std::map<std::size_t, Frontend::ExprID> captureInitializers;
        std::map<std::size_t, Frontend::ExprID> iterables;
        std::optional<std::map<Site, std::vector<Frontend::DeclarationRef>>> external;

        inline const Frontend::AST& tree(Frontend::FileID file) const {
            return declarations.session.index->files.at(file)->ast;
        }

        inline std::string_view word(Frontend::Symbol symbol) const { return declarations.session.names.text(symbol); }

        inline const Frontend::NameUse* use(Type type) const { return declarations.primary(type.file, type.node); }

        static inline const Frontend::DeclarationRef* identity(const Frontend::NameUse* name) {
            return name && name->target.identity ? std::get_if<Frontend::DeclarationRef>(&*name->target.identity) : nullptr;
        }

        inline auto& syntax(Frontend::DeclarationRef ref) const { return tree(ref.file).decls[ref.declaration.index].syntax; }

        static inline Site site(Frontend::DeclarationRef ref) { return {ref.file, ref.declaration.index}; }

        static inline const Frontend::ComptimeArgumentList* writtenArguments(const Frontend::AST& tree, Frontend::TypeOrExpr id) {
            if (const auto* type = std::get_if<Frontend::TypeID>(&id)) {
                const auto& node = tree.types[type->index].syntax;
                if (const auto* named = std::get_if<Frontend::NamedType>(&node); named && named->arguments) return &*named->arguments;
                if (const auto* path = std::get_if<Frontend::PathType>(&node); path && path->segment.arguments) return &*path->segment.arguments;
            } else {
                const auto& node = tree.exprs[std::get<Frontend::ExprID>(id).index].syntax;
                if (const auto* named = std::get_if<Frontend::NameExpr>(&node); named && named->arguments) return &*named->arguments;
                if (const auto* path = std::get_if<Frontend::PathExpr>(&node); path && path->segment.arguments) return &*path->segment.arguments;
            }
            return nullptr;
        }

        inline std::shared_ptr<const Arguments> appliedArguments(Type type) const {
            const auto* name = use(type);
            const auto* entry = name ? declarations.find(name->target) : nullptr;
            if (!entry || !entry->comptime || !writtenArguments(tree(type.file), type.node)) return type.arguments;
            auto args = std::make_shared<Arguments>();
            for (const auto& param : entry->comptime->items) if (param.name) {
                const auto binding = param.name->at.source;
                if (const auto value = writtenArgument(declarations, type, binding))
                    args->values.emplace(Site{binding.file, binding.begin}, *value);
            }
            return args;
        }

        inline Type ungroup(Type type) const {
            for (;;) {
                const auto& file = tree(type.file);
                if (const auto* expr = std::get_if<Frontend::ExprID>(&type.node)) {
                    const auto& node = file.exprs[expr->index].syntax;
                    if (const auto* group = std::get_if<Frontend::GroupExpr>(&node)) type.node = group->expression;
                    else if (const auto* operand = std::get_if<Frontend::TypeOperandExpr>(&node)) type.node = operand->type;
                    else return type;
                }
                else {
                    const auto& node = file.types[std::get<Frontend::TypeID>(type.node).index].syntax;
                    if (const auto* group = std::get_if<Frontend::GroupType>(&node)) type.node = group->type;
                    else return type;
                }
            }
        }

        inline std::optional<Site> parameter(Type type) const {
            const auto* name = use(type);
            if (!name || name->target.kind != "comptime-parameter" || !name->target.binding) return {};
            const auto* entry = declarations.find(name->target);
            if (!entry || entry->kind != Kind::TypeParameter) return {};
            return Site{entry->name.file, entry->name.begin};
        }

        inline bool typeOperand(Type type) const {
            if (const auto* id = std::get_if<Frontend::TypeID>(&type.node))
                return !std::holds_alternative<Frontend::ErrorType>(tree(type.file).types[id->index].syntax);
            if (const auto* name = use(type)) {
                if (name->target.kind == "type" || parameter(type)) return true;
                if (const auto* ref = identity(name)) {
                    const auto& node = syntax(*ref);
                    return std::holds_alternative<Frontend::TypeDecl>(node) || std::holds_alternative<Frontend::EnumDecl>(node)
                        || std::holds_alternative<Frontend::TraitDecl>(node) || std::holds_alternative<Frontend::AliasDecl>(node);
                }
            }
            const auto& node = tree(type.file).exprs[std::get<Frontend::ExprID>(type.node).index].syntax;
            if (const auto* postfix = std::get_if<Frontend::PostfixExpr>(&node); postfix && word(postfix->operation) == "!")
                return typeOperand(ungroup({type.file, postfix->operand}));
            const auto* literal = std::get_if<Frontend::LiteralExpr>(&node);
            return literal && word(literal->spelling) == "void";
        }

        inline Facts guarantees(Frontend::ExprID expr) const {
            const auto& node = ast.exprs[expr.index].syntax;
            if (const auto* group = std::get_if<Frontend::GroupExpr>(&node)) return guarantees(group->expression);
            if (const auto* comparison = std::get_if<Frontend::ComparisonExpr>(&node); comparison && word(comparison->operation) == "==") {
                const auto left = ungroup({ast.file, comparison->left});
                const auto right = ungroup({ast.file, comparison->right});
                Facts facts;
                if (const auto p = parameter(left); p && typeOperand(right)) facts[*p].push_back(right.node);
                if (const auto p = parameter(right); p && typeOperand(left)) facts[*p].push_back(left.node);
                return facts;
            }
            const auto* binary = std::get_if<Frontend::BinaryExpr>(&node);
            if (!binary) return {};
            const auto op = word(binary->operation);
            if (op != "&&" && op != "||") return {};
            auto left = guarantees(binary->left);
            auto right = guarantees(binary->right);
            if (op == "&&") {
                // Either side is sufficient. Prefer the smaller set when both
                // constrain the same parameter.
                for (auto& [key, values] : right) {
                    auto& slot = left[key];
                    const auto indirect = [&](const Candidates& choices) {
                        return std::ranges::count_if(choices, [&](auto value) { return parameter({ast.file, value}).has_value(); });
                    };
                    if (slot.empty() || values.size() < slot.size() || (values.size() == slot.size() && indirect(values) < indirect(slot)))
                        slot = std::move(values);
                }
            }
            else {
                std::erase_if(left, [&](const auto& fact) { return !right.contains(fact.first); });
                for (auto& [key, values] : left) {
                    const auto& other = right.at(key);
                    values.insert(values.end(), other.begin(), other.end());
                }
            }
            return left;
        }

        inline void add(Frontend::ExprID condition, Frontend::SourceRange range) {
            auto facts = guarantees(condition);
            if (facts.empty()) return;
            branchRanges.push_back(range);
            for (auto& [parameter, candidates] : facts) branches[parameter].push_back({range, std::move(candidates)});
        }

        inline bool inBranch(Frontend::SourceRange at) const {
            const auto next = std::ranges::upper_bound(branchRanges, at.begin, {}, &Frontend::SourceRange::begin);
            return next != branchRanges.begin() && at.end <= std::prev(next)->end;
        }

        inline std::vector<Owner> elements(const std::vector<Owner>& storage, Frontend::SourceRange at, Match& match) const {
            std::vector<Owner> result;
            for (const auto& owner : storage) {
                const auto& type = owner.definition;
                const auto* id = std::get_if<Frontend::TypeID>(&type.node);
                if (!id || !owner.qualifiers.empty()) return {};
                const auto& syntax = tree(type.file).types[id->index].syntax;
                if (const auto* array = std::get_if<Frontend::ArrayType>(&syntax))
                    owners({type.file, array->element, type.arguments}, at, match, result);
                else if (const auto* slice = std::get_if<Frontend::SliceType>(&syntax))
                    owners({type.file, slice->element, type.arguments}, at, match, result);
                else return {};
            }
            return result;
        }

        inline std::vector<Owner> receiver(Frontend::ExprID id, Frontend::SourceRange at, Bindings bindings, Match& match) {
            std::vector<Owner> types;
            for (;;) {
                const auto syntax = ungroup({ast.file, id}).node;
                const auto* expr = std::get_if<Frontend::ExprID>(&syntax);
                if (!expr) return {};
                id = *expr;
                const auto& node = ast.exprs[id.index].syntax;
                if (const auto* prefix = std::get_if<Frontend::PrefixExpr>(&node); prefix && (word(prefix->operation) == "dup" || word(prefix->operation) == "~")) {
                    id = prefix->operand;
                    continue;
                }
                if (const auto* member = std::get_if<Frontend::MemberExpr>(&node); member && member->member.name && !member->handle) {
                    const auto name = member->member.name->symbol;
                    const auto site = member->member.name->at.source;
                    const auto bases = receiver(member->operand, at, bindings, match);
                    for (const auto& base : bases) {
                        if (!base.ref || base.qualifiers != (member->dereference ? "*" : "")) return {};
                        const auto* field = findMember(*base.ref, name, site, member->dereference ? Access::Arrow : Access::Dot);
                        if (!field || field->kind != Kind::Property || !field->type || field->fieldPack) return {};
                        owners({field->name.file, *field->type, appliedArguments(base.definition)}, at, match, types);
                    }
                    return types;
                }
                if (const auto* index = std::get_if<Frontend::IndexExpr>(&node); index && !index->slice
                    && !std::holds_alternative<Frontend::RangeExpr>(ast.exprs[index->index.index].syntax)) {
                    const auto storage = receiver(index->operand, at, bindings, match);
                    auto items = elements(storage, at, match);
                    if (items.empty()) match = {};
                    return items;
                }
                const auto* name = use({ast.file, id});
                if (!name) return {};
                if (name->target.kind == "receiver") {
                    owners({ast.file, id}, at, match, types);
                    return types;
                }
                if (!std::holds_alternative<Frontend::NameExpr>(node)) return {};
                auto* entry = declarations.find(name->target);
                while (entry && !entry->type && entry->name.file == ast.file) {
                    const auto capture = captures.find(entry->name.begin);
                    if (capture == captures.end() || capture->second->name.begin >= entry->name.begin) break;
                    entry = capture->second;
                }
                if (!entry) return {};
                if (entry->type) {
                    const Type type{entry->name.file, *entry->type};
                    const auto spelling = declarations.text(tree(type.file).types[entry->type->index].source);
                    if (spelling != "auto" && spelling != "auto!") {
                        owners(type, at, match, types);
                        return types;
                    }
                }
                if (entry->name.file != ast.file) return {};
                if (const auto iterable = iterables.find(entry->name.begin); iterable != iterables.end()) {
                    const auto storage = receiver(iterable->second, at, bindings, match);
                    auto items = elements(storage, at, match);
                    if (items.empty()) match = {};
                    return items;
                }
                const auto local = bindings.initializers.find(entry->name.begin);
                const auto capture = captureInitializers.find(entry->name.begin);
                const auto* init = local != bindings.initializers.end() ? &local->second :
                    capture != captureInitializers.end() ? &capture->second : nullptr;
                // Lambda bodies can precede their capture initializers in the AST arrays.
                if (!init || ast.exprs[init->index].source.end > ast.exprs[id.index].source.begin) return {};
                if (bindings.conditional.contains(entry->name.begin)) {
                    // Qualifiers are stored outside in. Let typed navigation
                    // handle enum payloads and any unproven success type.
                    auto sources = receiver(*init, at, bindings, match);
                    if (sources.empty() || !std::ranges::all_of(sources, [](const Owner& owner) {
                        return owner.qualifiers.starts_with("?*");
                    })) {
                        match = {};
                        return {};
                    }
                    for (auto& owner : sources) owner.qualifiers.erase(0, 1);
                    return sources;
                }
                id = *init;
            }
        }

        inline void owners(Type type, std::optional<Frontend::SourceRange> at, Match& match, std::vector<Owner>& out,
                           std::string qualifiers = {}, std::set<Site> substituted = {}, std::set<Site> aliases = {},
                           std::optional<Type> written = {}) const {
            type = ungroup(type);
            const auto& file = tree(type.file);
            if (const auto* id = std::get_if<Frontend::TypeID>(&type.node)) {
                if (const auto* qualifier = std::get_if<Frontend::QualifierType>(&file.types[id->index].syntax)) {
                    const auto op = word(qualifier->qualifier);
                    if (op == "*" || op == "?") qualifiers += op;
                    return owners({type.file, qualifier->type, type.arguments}, at, match, out, std::move(qualifiers), std::move(substituted), std::move(aliases), written);
                }
            }
            else if (const auto* modifier = std::get_if<Frontend::PostfixExpr>(&file.exprs[std::get<Frontend::ExprID>(type.node).index].syntax);
                     modifier && word(modifier->operation) == "!") {
                return owners({type.file, modifier->operand, type.arguments}, at, match, out, std::move(qualifiers), std::move(substituted), std::move(aliases), written);
            }
            if (const auto p = parameter(type)) {
                if (type.arguments) if (const auto found = type.arguments->values.find(*p); found != type.arguments->values.end())
                    return owners(found->second, at, match, out, std::move(qualifiers), std::move(substituted), std::move(aliases));
                const auto found = branches.find(*p);
                if (at && found != branches.end() && substituted.insert(*p).second) {
                    const auto& regions = found->second;
                    auto next = std::ranges::upper_bound(regions, at->begin, {}, [](const Region& region) { return region.range.begin; });
                    while (next != regions.begin()) {
                        const auto& region = *--next;
                        if (at->end > region.range.end) continue;
                        Match candidate;
                        std::vector<Owner> resolved;
                        for (auto value : region.candidates) owners({ast.file, value}, at, candidate, resolved, qualifiers, substituted, aliases);
                        if (std::ranges::any_of(resolved, &Owner::unresolvedParameter)) continue;
                        match.narrowed = true;
                        out.insert(out.end(), resolved.begin(), resolved.end());
                        return;
                    }
                }
                out.push_back({written.value_or(type), type, {}, std::move(qualifiers), true});
                return;
            }
            const auto* name = use(type);
            if (const auto* ref = identity(name)) {
                const auto& node = syntax(*ref);
                if (const auto* alias = std::get_if<Frontend::AliasDecl>(&node); alias && aliases.insert(site(*ref)).second)
                    return owners({ref->file, alias->target, at ? appliedArguments(type) : type.arguments}, at, match, out,
                        std::move(qualifiers), std::move(substituted), std::move(aliases), written.value_or(type));
                if (std::holds_alternative<Frontend::TypeDecl>(node) || std::holds_alternative<Frontend::EnumDecl>(node) || std::holds_alternative<Frontend::TraitDecl>(node)) {
                    out.push_back({written.value_or(type), type, *ref, std::move(qualifiers)});
                    return;
                }
            }
            if (at && name && name->target.kind == "receiver" && name->target.binding) {
                const auto receiver = *name->target.binding;
                for (const auto& [owner, members] : declarations.session.index->members)
                    if (std::ranges::any_of(members.typeBodies, [&](const auto& body) {
                        return body.file == receiver.file && body.begin <= receiver.begin && receiver.end <= body.end;
                    })) {
                        out.push_back({type, type, Frontend::DeclarationRef{owner.first, Frontend::DeclID{owner.second}}, std::move(qualifiers)});
                        return;
                    }
            }
            out.push_back({written.value_or(type), type, {}, std::move(qualifiers)});
        }

        inline bool builtinMember(const Owner& owner, std::string_view name) const {
            const auto& file = tree(owner.definition.file);
            const auto source = std::visit([&](auto id) {
                if constexpr (std::is_same_v<decltype(id), Frontend::TypeID>) return file.types[id.index].source;
                else return file.exprs[id.index].source;
            }, owner.definition.node);
            const auto spelling = declarations.text(source);
            return ((spelling == "f32" || spelling == "f64") && (name == "toBits" || name == "fromBits" || name == "inf" || name == "nan"))
                || (spelling.ends_with("[]") && (name == "len" || name == "ptr"))
                || (spelling.contains("..") && (name == "start" || name == "end"));
        }

        inline Match lookup(Match result, const std::vector<Owner>& types, Frontend::Symbol name, Frontend::SourceRange at, Access access) {
            if (!result.narrowed) return {};
            if (std::ranges::all_of(types, [&](const Owner& owner) { return builtinMember(owner, word(name)); })) return {};
            for (const auto& owner : types) {
                const bool shape = access == Access::Arrow ? owner.qualifiers == "*" : owner.qualifiers.empty();
                const auto* entry = shape && owner.ref ? findMember(*owner.ref, name, at, access) : nullptr;
                if (result.owners.empty()) result.entry = entry;
                else result.disagree |= result.entry != entry;
                result.owners.push_back(owner.written);
            }
            if (result.disagree) result.entry = nullptr;
            return result;
        }

        inline const Entry* findMember(Frontend::DeclarationRef ref, Frontend::Symbol name, Frontend::SourceRange at, Access access) {
            const bool trait = std::holds_alternative<Frontend::TraitDecl>(syntax(ref));
            const auto& tables = trait ? declarations.traits : declarations.session.index->members;
            const auto table = tables.find(site(ref));
            if (table == tables.end()) return nullptr;
            if (const auto member = table->second.names.find(name); member != table->second.names.end()) {
                if (access != Access::Path && !visibleMember(table->second, name, at, trait)) return nullptr;
                const auto* target = member->second.identity ? std::get_if<Frontend::DeclarationRef>(&*member->second.identity) : nullptr;
                if (!target) return nullptr;
                if (const auto* fn = std::get_if<Frontend::FunctionDecl>(&syntax(*target))) {
                    if (fn->condition || (access != Access::Path && (fn->parameters.items.empty() || !fn->parameters.items.front().receiver))) return nullptr;
                    if (trait && access == Access::Arrow && (fn->parameters.items.front().transfer || fn->comptimeParameters)) return nullptr;
                }
                return declarations.find(member->second);
            }
            if (trait || access == Access::Path) return nullptr;
            return implementationMember(ref, table->second, name, at);
        }

        inline bool visibleMember(const Frontend::NameIndex::TypeMembers& table, Frontend::Symbol name,
                                  Frontend::SourceRange at, bool trait) const {
            return (trait && !table.fieldVisibility.contains(name)) || table.fieldVisible(name, at, declarations.session.names);
        }

        inline void indexExternal() {
            if (external) return;
            external.emplace();
            for (const auto& module : declarations.session.graph.modules) for (auto ref : module.implementations) {
                const auto& impl = std::get<Frontend::TraitImplementationDecl>(syntax(ref));
                if (!impl.target) continue;
                Match unused;
                std::vector<Owner> types;
                owners({ref.file, *impl.target}, {}, unused, types);
                for (const auto& type : types)
                    if (type.ref && type.qualifiers.empty()) (*external)[site(*type.ref)].push_back(ref);
            }
        }

        inline bool visibleTrait(Frontend::DeclarationRef trait, Frontend::FileID file) const {
            const auto& scope = declarations.session.graph.files.at(file);
            const auto same = [&](const auto& name) {
                const auto* ref = std::get_if<Frontend::DeclarationRef>(&name.second);
                if (!ref) return false;
                if (site(*ref) == site(trait)) return true;
                const auto* alias = std::get_if<Frontend::AliasDecl>(&syntax(*ref));
                if (!alias || !alias->trait) return false;
                Match unused;
                std::vector<Owner> types;
                owners({ref->file, alias->target}, {}, unused, types);
                return std::ranges::any_of(types, [&](const Owner& type) { return type.ref && site(*type.ref) == site(trait); });
            };
            return std::ranges::any_of(scope.names, same) || std::ranges::any_of(scope.imports, same);
        }

        inline const Entry* implementationMember(Frontend::DeclarationRef owner, const Frontend::NameIndex::TypeMembers& members,
                                                 Frontend::Symbol name, Frontend::SourceRange at) {
            indexExternal();
            auto implementations = members.implementations;
            if (const auto found = external->find(site(owner)); found != external->end())
                implementations.insert(implementations.end(), found->second.begin(), found->second.end());
            const Entry* result = nullptr;
            for (auto ref : implementations) {
                const auto& impl = std::get<Frontend::TraitImplementationDecl>(syntax(ref));
                if (impl.trait.empty() || !impl.trait.back().name) continue;
                const auto& uses = declarations.session.resolved.at(ref.file).uses;
                const auto begin = impl.trait.back().name->at.source.begin;
                const auto use = std::ranges::find_if(uses, [&](const auto& use) { return use.range.begin == begin && identity(&use); });
                if (use == uses.end()) continue;
                const auto trait = *identity(&*use);
                const auto table = declarations.traits.find(site(trait));
                if (table == declarations.traits.end() || !visibleTrait(trait, at.file)) continue;
                const auto requirement = table->second.names.find(name);
                if (requirement == table->second.names.end() || requirement->second.kind != "method") continue;
                if (result || impl.condition || impl.forwarding || (!impl.inlineImplementation && !members.complete) || impl.trait.back().arguments) return nullptr;
                if (!visibleMember(table->second, name, at, true)) return nullptr;
                const auto* requirementRef = std::get_if<Frontend::DeclarationRef>(&*requirement->second.identity);
                const auto& fn = std::get<Frontend::FunctionDecl>(syntax(*requirementRef));
                if (fn.condition || fn.parameters.items.empty() || !fn.parameters.items.front().receiver) return nullptr;
                Frontend::NameIndex::TypeMembers body;
                Frontend::NameIndex::addMembers(body, tree(ref.file), impl.body.members);
                if (const auto found = body.names.find(name); found != body.names.end()) result = declarations.find(found->second);
                else if (fn.body) result = declarations.find(requirement->second);
                if (!result) return nullptr;
            }
            return result;
        }
    };
} // namespace AOO::LSP