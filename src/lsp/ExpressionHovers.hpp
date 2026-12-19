#pragma once

#include <bit>
#include <charconv>
#include <cstdint>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "HoverBuilder.hpp"
#include "types/LiteralEvaluator.hpp"
#include "types/LiteralTyper.hpp"

namespace AOO::LSP {
    // Preserve declared spellings and use the symbolic checker for generic bodies.
    struct ExpressionHovers {
        using ID = SemanticTypeID;
        using Instance = const FunctionInstance*;
        using Results = HoverBuilder::Results;
        using Entry = Declarations::Entry;

        HoverBuilder& hover;
        const AST& ast;
        const Declarations& declarations = hover.declarations;
        const Boot::AnalysisSession& session = hover.session;
        Navigation& result = hover.result;
        const TypeTable& table = session.types.table;
        std::map<std::size_t, ExprID> initializers;
        std::set<std::size_t> conditionalBindings;
        std::set<std::size_t> instanceMembers;
        std::set<std::size_t> ambiguousTypeConstructors;
        std::map<std::size_t, std::vector<Instance>> emptyExpansions;
        std::map<std::size_t, std::vector<std::pair<Instance, ID>>> comptimeTypeExpansions;
        std::map<std::size_t, const CallExpr*> calls;
        std::map<std::size_t, TypeID> expected;
        std::map<std::size_t, ExprID> slices;
        std::map<std::size_t, std::string> literalContexts;
        std::map<std::size_t, std::string> naturalLiterals;
        std::map<std::size_t, std::optional<std::set<std::string>>> dependencyCache;
        std::map<std::size_t, ExprID> signedLiterals;
        std::map<FileID, std::map<std::size_t, const NameUse*>> parameterUses;
        std::vector<std::vector<std::pair<Instance, const TypedExpression*>>> instances;
        std::vector<const Entry*> resolved;
        std::vector<const std::vector<ID>*> symbolicCalls;
        std::vector<const TypedExpression*> definitionFacts;
        std::vector<std::optional<std::string>> sourceOperandTypes;
        ProgramTypes scratch;
        std::vector<std::optional<bool>> literalSubtrees;

        inline ExpressionHovers(HoverBuilder& hover, const AST& ast) :
            hover(hover), ast(ast), instances(ast.exprs.size()), resolved(ast.exprs.size()), symbolicCalls(ast.exprs.size()),
            definitionFacts(ast.exprs.size()), literalSubtrees(ast.exprs.size()) {}

        inline const TypedExpression& checked(ExprID id, Instance instance) const {
            if (instance) {
                auto it = instance->expressions.find(id.index);
                if (it != instance->expressions.end()) return it->second;
            }
            return session.types.files.at(ast.file).expressions[id.index];
        }

        inline std::string text(TypeID id) const { return declarations.text(ast.types[id.index].source); }

        inline ExprID ungroup(ExprID id) const {
            while (const auto* group = std::get_if<GroupExpr>(&ast.exprs[id.index].syntax)) id = group->expression;
            return id;
        }

        inline SourceRange source(const AST& tree, TypeOrExpr id) const {
            if (const auto* type = std::get_if<TypeID>(&id)) return tree.types[type->index].source;
            return tree.exprs[std::get<ExprID>(id).index].source;
        }

        // Select a slot by declaration identity. A name alone would conflate
        // the T in Buf<T*, M> with the T declared by Buf itself.
        inline std::optional<SourceRange> actual(const Entry* owner, const ComptimeArgumentList* args, SourceRange binding) const {
            if (!owner || !owner->comptime || !args) return {};
            const auto& params = owner->comptime->items;
            for (std::size_t i = 0; i < params.size(); ++i) {
                const auto& param = params[i];
                if (param.pack) break;
                if (!param.name || param.name->at.source.file != binding.file || param.name->at.source.begin != binding.begin) continue;
                for (std::size_t j = 0; j < args->items.size(); ++j) {
                    const auto* arg = std::get_if<ComptimeArgument>(&args->items[j]);
                    if (!arg || arg->expansion) return {};
                    if (arg->name ? arg->name->symbol != param.name->symbol : i != j) continue;
                    if (!arg->value) return {};
                    return source(session.index->files.at(arg->at.source.file)->ast, *arg->value);
                }
            }
            return {};
        }

        inline ExprID origin(ExprID id) const {
            id = ungroup(id);
            while (true) {
                const auto& syntax = ast.exprs[id.index].syntax;
                if (const auto* prefix = std::get_if<PrefixExpr>(&syntax)) {
                    const auto op = session.names.text(prefix->operation);
                    if (op == "dup" || op == "~") {
                        id = ungroup(prefix->operand);
                        continue;
                    }
                }
                const auto* entry = resolved[id.index];
                if (!entry || entry->name.file != ast.file || !entry->type) break;
                const auto init = initializers.find(entry->name.begin);
                if (init == initializers.end() || init->second.index >= id.index || conditionalBindings.contains(entry->name.begin)) break;
                const auto type = text(*entry->type);
                if (type != "auto" && type != "auto!") break;
                id = ungroup(init->second);
            }
            return id;
        }

        inline std::string typeArgument(FileID file, TypeOrExpr id, SourceRange binding, std::optional<ExprID> receiver = {}) {
            const auto& tree = session.index->files.at(file)->ast;
            const ComptimeArgumentList* arguments = nullptr;
            while (const auto* type = std::get_if<TypeID>(&id)) {
                const auto& syntax = tree.types[type->index].syntax;
                if (const auto* group = std::get_if<GroupType>(&syntax)) id = group->type;
                else if (const auto* qualifier = std::get_if<QualifierType>(&syntax)) id = qualifier->type;
                else {
                    if (const auto* named = std::get_if<NamedType>(&syntax); named && named->arguments) arguments = &*named->arguments;
                    if (const auto* path = std::get_if<PathType>(&syntax); path && path->segment.arguments) arguments = &*path->segment.arguments;
                    break;
                }
            }
            if (const auto* expr = std::get_if<ExprID>(&id); expr && file == ast.file) arguments = callArguments(*expr);
            const auto* use = declarations.primary(file, id);
            const auto* owner = use ? declarations.find(use->target) : nullptr;
            const auto at = actual(owner, arguments, binding);
            // The receiver can itself be a field of another generic type.
            if (!at) return {};
            return receiver ? declaredType(*receiver, *at) : declarations.text(*at);
        }

        inline std::string receiverArgument(ExprID receiver, SourceRange binding, bool dereference) const {
            receiver = ungroup(receiver);
            const auto* definition = definitionFacts[receiver.index];
            const auto& types = definition ? session.genericDefinitions->types.table : table;
            auto type = types.valueType(definition ? definition->type : checked(receiver, nullptr).type);
            if (dereference && types[type].form == TypeForm::Pointer) type = types.valueType(types[type].parts.front());
            return ownerArgument(types, type, binding);
        }

        inline std::string ownerArgument(const TypeTable& types, ID type, SourceRange binding) const {
            const auto& shape = types[type];
            if (!shape.declaration || shape.parts.empty()) return {};
            const auto& [file, declaration] = *shape.declaration;
            const auto* owner = declarations.find(DeclarationRef{file, DeclID{declaration}});
            if (!owner || !owner->comptime || owner->comptime->items.size() != shape.parts.size()) return {};
            const auto& params = owner->comptime->items;
            const auto param = std::ranges::find_if(params, [&](const auto& item) { return item.name && item.name->at.source == binding; });
            if (param == params.end()) return {};
            const auto value = shape.parts[param - params.begin()];
            if (value.index <= TypeTable::inferred.index) return {};
            return hover.spelling(value, types, &types != &table);
        }

        inline std::string argument(ExprID receiver, SourceRange binding, bool dereference = false) {
            const auto value = receiverArgument(receiver, binding, dereference);
            receiver = origin(receiver);
            if (instanceMembers.contains(receiver.index)) return {};
            const auto* base = resolved[receiver.index];
            if (!base) return value;
            if (base->kind == SymbolKind::Self) return declarations.text(binding);
            if (base->type) {
                auto source = typeArgument(base->name.file, *base->type, binding, receiver);
                if (!source.empty()) return source;
            }
            return value;
        }

        inline const ComptimeArgumentList* callArguments(ExprID id) const {
            const auto& syntax = ast.exprs[id.index].syntax;
            if (const auto* member = std::get_if<MemberExpr>(&syntax); member && member->member.arguments) return &*member->member.arguments;
            if (const auto* name = std::get_if<NameExpr>(&syntax); name && name->arguments) return &*name->arguments;
            if (const auto* path = std::get_if<PathExpr>(&syntax); path && path->segment.arguments) return &*path->segment.arguments;
            return nullptr;
        }

        inline std::optional<HoverBuilder::AliasApplication> receiverAlias(ExprID id, bool dereference = false) const {
            id = origin(id);
            const auto* entry = resolved[id.index];
            if (!entry || !entry->type || instanceMembers.contains(id.index)) return {};
            const auto file = entry->name.file;
            const auto& tree = session.index->files.at(file)->ast;
            TypeOrExpr syntax = *entry->type;
            while (const auto* part = std::get_if<TypeID>(&syntax)) {
                const auto& node = tree.types[part->index].syntax;
                if (const auto* group = std::get_if<GroupType>(&node)) syntax = group->type;
                else if (const auto* qualifier = std::get_if<QualifierType>(&node)) {
                    const auto word = session.names.text(qualifier->qualifier);
                    if (word == "*" && dereference) dereference = false;
                    else if (word != "!" && !(word == "?" && dereference)) break;
                    syntax = qualifier->type;
                }
                else break;
            }
            return hover.aliasApplication(file, syntax);
        }

        inline std::optional<HoverBuilder::AliasApplication> memberAlias(ExprID id) const {
            const auto& syntax = ast.exprs[id.index].syntax;
            if (const auto* access = std::get_if<MemberExpr>(&syntax)) return receiverAlias(access->operand, access->dereference);
            if (const auto* path = std::get_if<PathExpr>(&syntax)) return hover.aliasApplication(ast.file, path->base);
            return {};
        }

        // Match a directly deducible parameter, e.g. free(T!* p) with
        // storage.ptr(). The declaration site identifies T, not its spelling.
        inline std::string deduced(ExprID reference, const Entry& entry, SourceRange binding) {
            const auto call = calls.find(reference.index);
            if (call == calls.end() || !entry.runtime) return {};
            const auto& tree = session.index->files.at(entry.name.file)->ast;
            const auto& params = entry.runtime->items;
            auto next = params.begin();
            if (std::holds_alternative<MemberExpr>(ast.exprs[reference.index].syntax) && next != params.end() && next->receiver) ++next;
            for (const auto& arg : call->second->arguments.items) {
                auto param = next;
                if (arg.name) param = std::ranges::find_if(params, [&](const Parameter& p) { return p.name && p.name->symbol == arg.name->symbol; });
                else if (next != params.end()) ++next;
                if (param == params.end() || !param->type || !arg.value || arg.expansion) continue;
                const auto at = tree.types[param->type->index].source;
                const auto& uses = parameters(entry.name.file);
                const auto it = uses.find(at.begin);
                if (it == uses.end()) continue;
                const auto& use = *it->second;
                if (use.target.binding->file != binding.file || use.target.binding->begin != binding.begin) continue;
                auto suffix = declarations.text({at.file, use.range.end, at.end});
                if (suffix.ends_with('!')) suffix.pop_back();
                auto type = operandType(*arg.value);
                if (type.size() > suffix.size() && type.ends_with(suffix)) return type.substr(0, type.size() - suffix.size());
            }
            return {};
        }

        inline const std::map<std::size_t, const NameUse*>& parameters(FileID id) {
            auto [file, added] = parameterUses.try_emplace(id);
            if (added) {
                for (const auto& use : session.resolved.at(id).uses)
                    if (use.target.kind == "comptime-parameter" && use.target.binding) file->second.emplace(use.range.begin, &use);
            }
            return file->second;
        }

        inline std::string substitution(ExprID reference, const Entry& entry, SourceRange binding) {
            const auto* params = entry.comptime ? &entry.comptime->at.source : nullptr;
            if (params && binding.file == params->file && binding.begin >= params->begin && binding.end <= params->end) {
                if (const auto arg = actual(&entry, callArguments(reference), binding)) return declarations.text(*arg);
                if (auto source = deduced(reference, entry, binding); !source.empty()) return source;
                if (const auto* args = symbolicCalls[reference.index]; args && args->size() >= entry.comptime->items.size()) {
                    const auto& items = entry.comptime->items;
                    const auto param = std::ranges::find_if(items, [&](const auto& item) {
                        return item.name && item.name->at.source == binding;
                    });
                    if (param != items.end()) return symbolicArgument((*args)[args->size() - (items.end() - param)]);
                }
                return {};
            }
            const auto& syntax = ast.exprs[reference.index].syntax;
            if (const auto* access = std::get_if<MemberExpr>(&syntax)) return argument(access->operand, binding, access->dereference);
            if (const auto* path = std::get_if<PathExpr>(&syntax)) {
                if (const auto alias = hover.aliasApplication(ast.file, path->base))
                    if (const auto owner = hover.definitionAlias(*alias)) return ownerArgument(owner->table, owner->type, binding);
                return typeArgument(ast.file, path->base, binding);
            }
            return {};
        }

        inline std::string symbolicArgument(ID id) const {
            const auto& table = session.genericDefinitions->types.table;
            const auto known = [&](auto&& self, ID part) -> bool {
                if (part.index <= TypeTable::inferred.index) return false;
                if (table.abbreviated(part)) return true;
                const auto& shape = table[part];
                if (shape.form == TypeForm::Array && !shape.length && !shape.lengthParameter) return false;
                if (shape.lengthParameter && !self(self, *shape.lengthParameter)) return false;
                return std::ranges::all_of(shape.parts, [&](ID child) { return self(self, child); })
                    && std::ranges::all_of(shape.captures, [&](ID child) { return self(self, child); });
            };
            if (!known(known, id)) return {};
            const auto& shape = table[id];
            auto value = table.spelling(id, shape.form == TypeForm::ValueArgument);
            if (shape.form == TypeForm::Pack) return value.empty() ? "(pack)" : "(pack " + value + ")";
            return value;
        }

        inline const Entry* expandedPack(TypeOrExpr input, SourceRange expansion) const {
            if (const auto* expr = std::get_if<ExprID>(&input)) {
                input = ungroup(*expr);
                const auto* name = std::get_if<NameExpr>(&ast.exprs[std::get<ExprID>(input).index].syntax);
                if (!name || name->arguments) return nullptr;
            }
            else if (!std::holds_alternative<NamedType>(ast.types[std::get<TypeID>(input).index].syntax)) return nullptr;
            const auto* use = declarations.primary(ast.file, input);
            return use && use->target.kind == "pack" && use->expansion == expansion ? declarations.find(use->target) : nullptr;
        }

        inline void forwardedPacks(ExprID ref, const Entry& entry, HoverBuilder::Context& context) const {
            const auto* params = entry.comptime ? &entry.comptime->items : nullptr;
            auto supply = [&](std::string name, std::string source) {
                if (std::ranges::none_of(context.supplied, [&](const auto& pair) { return pair.first == name; }))
                    context.supplied.emplace_back(std::move(name), std::move(source));
            };
            if (const auto* args = callArguments(ref); params && args && args->items.size() == 1) {
                const auto* arg = std::get_if<ComptimeArgument>(&args->items.front());
                if (arg && arg->value && arg->expansion && !arg->expansionLabel && !arg->name) {
                    if (const auto* from = expandedPack(*arg->value, arg->at.source)) {
                        const bool isType = from->kind == SymbolKind::TypeParameter;
                        const auto compatible = [&](const auto& param) {
                            const auto* declaration = param.name ? declarations.find(param.name->at.source) : nullptr;
                            return declaration && (declaration->kind == SymbolKind::TypeParameter) == isType;
                        };
                        const auto target = std::ranges::find_if(*params, compatible);
                        if (target != params->end() && target->pack && std::ranges::count_if(*params, compatible) == 1)
                            supply(declarations.text(target->name->at.source), declarations.text(from->name));
                    }
                }
            }
            const auto found = calls.find(ref.index);
            if (found == calls.end() || !entry.runtime || found->second->arguments.items.size() != 1) return;
            const auto& runtime = entry.runtime->items;
            const auto target = std::ranges::find_if(runtime, [](const Parameter& p) { return !p.receiver; });
            if (target == runtime.end() || !target->pack || !target->type || !target->name || std::next(target) != runtime.end()) return;
            const auto& arg = found->second->arguments.items.front();
            if (!arg.expansion || !arg.value || arg.expansionLabel || arg.name) return;
            const auto* from = expandedPack(*arg.value, arg.at.source);
            if (!from || !from->type) return;
            const auto* left = declarations.primary(entry.name.file, *target->type);
            const auto* right = declarations.primary(from->name.file, *from->type);
            if (params && left && right && left->target.kind == "pack" && right->target.kind == "pack" && left->target.binding && std::ranges::any_of(*params, [&](const auto& p) {
                return p.pack && p.name && p.name->at.source == *left->target.binding;
            })) supply(declarations.text(left->range), declarations.text(right->range));
            supply(declarations.text(target->name->at.source) + ":len", declarations.text(from->name) + ":len");
        }

        inline HoverBuilder::Context receiverContext(const Entry& entry, ExprID receiver) {
            HoverBuilder::Context context;
            context.relatedAlias = receiverAlias(receiver);
            if (entry.owner) {
                for (const auto& param : entry.owner->items) {
                    if (!param.name) continue;
                    const auto binding = param.name->at.source;
                    auto value = argument(receiver, binding);
                    if (!value.empty()) context.supplied.emplace_back(declarations.text(binding), std::move(value));
                }
            }
            return context;
        }

        inline std::string success(ExprID id) {
            auto type = written(id);
            if (!type.ends_with('?')) return {};
            type.pop_back();
            return type;
        }

        inline HoverBuilder::Context describe(const Entry& entry, std::optional<ExprID> reference) {
            HoverBuilder::Context context;
            if (reference && !entry.typeAlias) {
                context.relatedAlias = memberAlias(*reference);
                for (const auto* list : {entry.owner, entry.comptime}) {
                    if (!list) continue;
                    for (const auto& param : list->items) {
                        if (!param.name) continue;
                        const auto binding = param.name->at.source;
                        auto value = substitution(*reference, entry, binding);
                        if (!value.empty()) context.supplied.emplace_back(declarations.text(binding), std::move(value));
                    }
                }
                forwardedPacks(*reference, entry, context);
            }
            if (entry.type && entry.name.file == ast.file) {
                const auto init = initializers.find(entry.name.begin);
                if (init != initializers.end()) {
                    const auto type = text(*entry.type);
                    if (type == "auto" || type == "auto!")
                        context.inferred = conditionalBindings.contains(entry.name.begin) ? success(init->second) : operandType(init->second);
                    if (context.inferred.empty()) context.dependencies = dependencies(init->second);
                }
            }
            return context;
        }

        // For these operators the selected operation depends only on the
        // written operand types. If that relation is unavailable, keep the
        // full instance context rather than inferring dependencies from samples.
        inline std::optional<std::set<std::string>> dependencies(ExprID id) {
            id = origin(id);
            const auto found = dependencyCache.find(id.index);
            if (found != dependencyCache.end()) return found->second;
            return dependencyCache.emplace(id.index, computeDependencies(id)).first->second;
        }

        inline std::optional<std::set<std::string>> computeDependencies(ExprID id) {
            const auto& syntax = ast.exprs[id.index].syntax;
            if (const auto* binary = std::get_if<BinaryExpr>(&syntax)) {
                auto left = dependencies(binary->left), right = dependencies(binary->right);
                if (!left || !right) return {};
                left->insert_range(*right);
                return left;
            }
            if (const auto* cast = std::get_if<ConversionExpr>(&syntax)) {
                if (!TypeTable::width(text(cast->target))) return {};
                return dependencies(cast->operand);
            }
            if (std::holds_alternative<LiteralExpr>(syntax)) return std::set<std::string>{};
            if (!std::holds_alternative<NameExpr>(syntax)) return {};
            const auto* entry = resolved[id.index];
            if (!entry || !entry->type) return {};
            const auto& tree = session.index->files.at(entry->name.file)->ast;
            const auto& type = tree.types[entry->type->index];
            if (const auto* use = declarations.primary(entry->name.file, *entry->type); use && use->target.kind == "comptime-parameter"
                && type.source == use->range) return std::set<std::string>{declarations.text(use->range)};
            if (TypeTable::width(declarations.text(type.source))) return std::set<std::string>{};
            return {};
        }

        inline std::string declaredType(ExprID reference, SourceRange at) {
            // A member found only on a concrete instance cannot explain the source type.
            if (instanceMembers.contains(reference.index)) return {};
            const auto* entry = resolved[reference.index];
            if (!entry || (!entry->owner && !entry->comptime)) return declarations.text(at);
            return substituteType(at, [&](SourceRange binding) { return substitution(reference, *entry, binding); });
        }

        inline std::string substituteType(SourceRange at, auto bindingValue) {
            const auto& uses = parameters(at.file);
            std::string result;
            for (auto it = uses.lower_bound(at.begin); it != uses.end() && it->first < at.end; ++it) {
                const auto& use = *it->second;
                auto value = bindingValue(*use.target.binding);
                if (value.empty() || value == "auto") return {};
                const auto suffix = declarations.text({at.file, use.range.end, at.end});
                if (const auto tail = llvm::StringRef(suffix).ltrim(); !tail.empty() && std::string_view("*?![").contains(tail.front()))
                    value = suffixBase(std::move(value));
                result += declarations.text({at.file, at.begin, use.range.begin}) + value;
                at.begin = use.range.end;
            }
            return result + declarations.text(at);
        }

        inline bool slicing(const IndexExpr& index) {
            return index.slice || written(index.index).contains("..");
        }


        static inline std::string ungroupType(std::string type) {
            auto view = llvm::StringRef(type).trim();
            while (view.starts_with("(") && view.ends_with(")")) {
                unsigned depth = 0;
                std::size_t end = 0;
                for (; end < view.size(); ++end) {
                    if (view[end] == '(') ++depth;
                    else if (view[end] == ')' && --depth == 0) break;
                }
                if (end + 1 != view.size()) break;
                view = view.drop_front().drop_back().trim();
            }
            return view.str();
        }

        inline std::string expandedAlias(ExprID reference) {
            reference = origin(reference);
            if (const auto* post = mutableMarker(reference)) reference = origin(post->operand);
            const auto* entry = resolved[reference.index];
            if (!entry || !entry->type) return {};
            auto file = entry->name.file;
            TypeID id = *entry->type;
            const auto& initialTree = session.index->files.at(file)->ast;
            if (const auto* qual = std::get_if<QualifierType>(&initialTree.types[id.index].syntax);
                qual && session.names.text(qual->qualifier) == "!") {
                const auto* base = std::get_if<TypeID>(&qual->type);
                if (!base) return {};
                id = *base;
            }
            std::set<Declarations::Site> seen;
            std::map<Declarations::Site, std::string> substitutions;
            auto render = [&](SourceRange at) {
                if (seen.empty()) return declaredType(reference, at);
                return substituteType(at, [&](SourceRange binding) -> std::string {
                    const auto found = substitutions.find({binding.file, binding.begin});
                    return found == substitutions.end() ? std::string{} : found->second;
                });
            };
            for (;;) {
                const auto& tree = session.index->files.at(file)->ast;
                while (const auto* group = std::get_if<GroupType>(&tree.types[id.index].syntax)) id = group->type;
                const auto* use = declarations.primary(file, id);
                if (!use || !use->target.identity) break;
                const auto* ref = std::get_if<DeclarationRef>(&*use->target.identity);
                if (!ref) break;
                const auto& node = session.index->files.at(ref->file)->ast.decls[ref->declaration.index];
                const auto* alias = std::get_if<AliasDecl>(&node.syntax);
                if (!alias) break;
                if (seen.contains({ref->file, ref->declaration.index})) return {};
                const ComptimeArgumentList* args = nullptr;
                const auto& syntax = tree.types[id.index].syntax;
                if (const auto* named = std::get_if<NamedType>(&syntax); named && named->arguments) args = &*named->arguments;
                if (const auto* path = std::get_if<PathType>(&syntax); path && path->segment.arguments) args = &*path->segment.arguments;
                std::map<Declarations::Site, std::string> next;
                if (alias->parameters) for (const auto& param : alias->parameters->items) {
                    if (!param.name || param.pack) continue;
                    const auto binding = param.name->at.source;
                    if (const auto arg = actual(declarations.find(*ref), args, binding))
                        next.emplace(Declarations::Site{binding.file, binding.begin}, render(*arg));
                }
                seen.emplace(ref->file, ref->declaration.index);
                substitutions = std::move(next);
                file = ref->file;
                id = alias->target;
            }
            return seen.empty() ? std::string{} : render(session.index->files.at(file)->ast.types[id.index].source);
        }

        static inline std::string pointee(std::string type) {
            type = ungroupType(std::move(type));
            if (!type.ends_with('*')) return {};
            type.pop_back();
            type = llvm::StringRef(type).rtrim().str();
            if (type.ends_with('!')) type.pop_back();
            return llvm::StringRef(type).rtrim().str();
        }

        static inline std::string suffixBase(std::string type) {
            int depth = 0;
            for (std::size_t i = 0; i < type.size(); ++i) {
                const auto rest = std::string_view(type).substr(i);
                if (depth == 0 && (rest.starts_with("..") || rest.starts_with("~>") || type[i] == '|' || type[i] == '&'))
                    return '(' + type + ')';
                if (type[i] == '<' || type[i] == '(' || type[i] == '[' || type[i] == '{') ++depth;
                else if (type[i] == '>' && i > 0 && (type[i - 1] == '~' || type[i - 1] == '-')) continue;
                else if (type[i] == '>' || type[i] == ')' || type[i] == ']' || type[i] == '}') --depth;
            }
            return type;
        }

        inline const PostfixExpr* mutableMarker(ExprID id) const {
            const auto* post = std::get_if<PostfixExpr>(&ast.exprs[ungroup(id).index].syntax);
            return post && session.names.text(post->operation) == "!" ? post : nullptr;
        }

        inline bool writtenPlace(ExprID id) {
            id = ungroup(id);
            if (const auto* post = mutableMarker(id)) return writtenPlace(post->operand);
            const auto& syntax = ast.exprs[id.index].syntax;
            if (const auto* member = std::get_if<MemberExpr>(&syntax))
                return resolved[id.index] && resolved[id.index]->kind == SymbolKind::Property
                    && (member->dereference || writtenPlace(member->operand));
            if (const auto* index = std::get_if<IndexExpr>(&syntax)) {
                const auto base = ungroupType(written(index->operand));
                return !slicing(*index) && (base.ends_with('*') || base.ends_with("[]")
                    || (base.ends_with(']') && writtenPlace(index->operand)));
            }
            if (const auto* prefix = std::get_if<PrefixExpr>(&syntax))
                return session.names.text(prefix->operation) == "*" && !prefixType(*prefix, operandType(prefix->operand)).empty();
            if (const auto* entry = resolved[id.index])
                return entry->kind == SymbolKind::Constant || entry->kind == SymbolKind::Mutable || entry->kind == SymbolKind::Self;
            return false;
        }

        inline std::string prefixType(const PrefixExpr& prefix, const std::string& operand) {
            if (operand.empty()) return {};
            const auto op = session.names.text(prefix.operation);
            if (op == "*") {
                auto type = pointee(operand);
                return type.empty() ? pointee(expandedAlias(prefix.operand)) : type;
            }
            if (op == "+") return operand;
            if (op == "&") return suffixBase(operand) + (mutableMarker(prefix.operand) ? "!*" : "*");
            return {};
        }

        inline std::string written(ExprID id, bool specialize = true) {
            id = specialize ? origin(id) : ungroup(id);
            const auto& syntax = ast.exprs[id.index].syntax;
            if (specialize && std::holds_alternative<CallExpr>(syntax)) return operandType(id);
            if (const auto* unwrap = std::get_if<UnwrapExpr>(&syntax); specialize && unwrap) return success(unwrap->operand);
            if (specialize) {
                if (const auto* post = mutableMarker(id)) return written(post->operand);
                if (const auto* prefix = std::get_if<PrefixExpr>(&syntax)) {
                    const auto op = session.names.text(prefix->operation);
                    if (op == "*" || op == "&" || op == "+") return prefixType(*prefix, operandType(prefix->operand));
                }
            }
            if (const auto* index = std::get_if<IndexExpr>(&syntax); specialize && index) {
                auto element = ungroupType(written(index->operand));
                if (!element.ends_with(']') && !element.ends_with('*')) element = ungroupType(expandedAlias(index->operand));
                if (element.ends_with(']')) {
                    unsigned depth = 1;
                    for (std::size_t i = element.size() - 1; i > 0;) {
                        --i;
                        if (element[i] == ']') ++depth;
                        else if (element[i] == '[' && --depth == 0) {
                            element.resize(i);
                            break;
                        }
                    }
                }
                else if (element.ends_with('*')) element.pop_back();
                else return {};
                if (slicing(*index)) return element + "[]";
                if (element.ends_with('!')) element.pop_back();
                return element;
            }
            if (const auto* cast = std::get_if<ConversionExpr>(&syntax)) {
                auto type = text(cast->target);
                return type == "auto" ? "" : type;
            }
            if (const auto* unwrap = std::get_if<PostfixExpr>(&syntax); unwrap && session.names.text(unwrap->operation) == "??") {
                auto base = written(unwrap->operand, specialize);
                if (base.ends_with('?')) return base.substr(0, base.size() - 1);
            }
            const auto* entry = resolved[id.index];
            if (!entry || (!specialize && entry->name.file != ast.file)) return {};
            if (!entry->type) return entry->kind == SymbolKind::Self ? "type(self)" : "";
            if (specialize && entry->name.file == ast.file && conditionalBindings.contains(entry->name.begin)) {
                const auto init = initializers.at(entry->name.begin);
                if (init.index < id.index && text(*entry->type) == "auto") return success(init);
            }
            const auto& tree = session.index->files.at(entry->name.file)->ast;
            auto type = specialize ? declaredType(id, tree.types[entry->type->index].source) : text(*entry->type);
            if (type.ends_with('!')) type.pop_back();
            return type == "auto" ? "" : type;
        }

        inline std::string context(ExprID id) const {
            const auto found = expected.find(id.index);
            if (found == expected.end()) return {};
            auto type = text(found->second);
            if (type.ends_with('!')) type.pop_back();
            return type == "auto" ? "" : type;
        }

        inline std::string sourceOperandType(ExprID id) {
            id = origin(id);
            if (sourceOperandTypes.empty()) return computeSourceOperandType(id);
            auto& cached = sourceOperandTypes[id.index];
            if (!cached) {
                cached.emplace();
                *cached = computeSourceOperandType(id);
            }
            return *cached;
        }

        inline std::string computeSourceOperandType(ExprID id) {
            const auto& syntax = ast.exprs[id.index].syntax;
            if (const auto* prefix = std::get_if<PrefixExpr>(&syntax)) {
                auto type = prefixType(*prefix, sourceOperandType(prefix->operand));
                if (!type.empty()) return type;
            }
            if (const auto* binary = std::get_if<BinaryExpr>(&syntax)) {
                const auto op = session.names.text(binary->operation);
                if (op == "&&" || op == "||") return "bool";
                auto type = sourceOperandType(binary->left);
                if (type.empty() || type != sourceOperandType(binary->right)) return {};
                return TypeTable::width(type) ? type : std::string{};
            }
            if (const auto* leaf = std::get_if<LiteralExpr>(&syntax); leaf && leaf->tokenKind == TokenKind::Keyword) {
                const auto word = session.names.text(leaf->spelling);
                if (word == "true" || word == "false") return "bool";
                if (word == "void") return "void";
            }
            if (const auto* path = std::get_if<PathExpr>(&syntax); path && path->segment.name) {
                const auto name = session.names.text(path->segment.name->symbol);
                const auto base = std::visit([&](auto part) -> const PathSegment* {
                    if constexpr (std::is_same_v<decltype(part), TypeID>) {
                        const auto* scope = std::get_if<PathType>(&ast.types[part.index].syntax);
                        return scope ? &scope->segment : nullptr;
                    }
                    else {
                        const auto* scope = std::get_if<PathExpr>(&ast.exprs[part.index].syntax);
                        return scope ? &scope->segment : nullptr;
                    }
                }, path->base);
                if (base && base->name && session.names.text(base->name->symbol) == "type") {
                    if (name == "size" || name == "align" || name == "len") return "usize";
                    if (name == "is_array" || name == "is_compound") return "bool";
                }
            }
            if (const auto* branch = std::get_if<IfExpr>(&syntax)) {
                const auto* first = std::get_if<ExprID>(&branch->thenBranch);
                const auto* second = std::get_if<ExprID>(&branch->otherwise);
                if (first && second) {
                    auto type = sourceOperandType(*first);
                    if (!type.empty() && type == sourceOperandType(*second)) return type;
                }
                return {};
            }
            return operandType(id);
        }

        inline std::string operandType(ExprID id) {
            id = origin(id);
            const auto& syntax = ast.exprs[id.index].syntax;
            if (std::holds_alternative<ComparisonExpr>(syntax)) return "bool";
            if (const auto* range = std::get_if<RangeExpr>(&syntax); range && range->first && range->last) {
                const auto a = operandType(*range->first), b = operandType(*range->last);
                if (!a.empty() && a == b) return a + (range->inclusive ? "..=" : "..") + b;
            }
            if (const auto* call = std::get_if<CallExpr>(&syntax)) {
                const auto callee = ungroup(call->callee);
                const auto* entry = resolved[callee.index];
                if (entry && entry->result)
                    return declaredType(callee, session.index->files.at(entry->name.file)->ast.types[entry->result->index].source);
                const auto* member = std::get_if<MemberExpr>(&ast.exprs[callee.index].syntax);
                if (!entry && member && member->member.name) {
                    const auto name = session.names.text(member->member.name->symbol);
                    const auto base = written(member->operand);
                    if (base.ends_with("[]") && name == "len") return "usize";
                    if (base.ends_with("[]") && name == "ptr") return base.substr(0, base.size() - 2) + "*";
                }
                return {};
            }
            if (const auto* leaf = std::get_if<LiteralExpr>(&syntax); leaf && (leaf->tokenKind == TokenKind::Integer || leaf->tokenKind == TokenKind::Float))
                return std::string(NumericLiteral(session.names.text(leaf->spelling), leaf->tokenKind == TokenKind::Float).suffix);
            return written(id);
        }

        // Preserve symbolic context even when concrete instances exist.
        // Pointer offsets and overloaded operators can have a different type.
        inline void literalHints(ExprID id, LiteralEvaluator& evaluator) {
            const auto& syntax = ast.exprs[id.index].syntax;
            auto hint = [&](ExprID value, std::string type) {
                if (type.ends_with('!')) type.pop_back();
                if (type.empty() || type == "auto") return;
                if (evaluator.matches(value) || std::holds_alternative<InitializerExpr>(ast.exprs[value.index].syntax) || std::holds_alternative<LiteralExpr>(ast.exprs[value.index].syntax))
                    literalContexts.try_emplace(value.index, std::move(type));
            };
            auto other = [&](ExprID value, ExprID source, bool shift = false) {
                if (!evaluator.matches(value)) return;
                auto type = operandType(source);
                if (!TypeTable::width(type)) return;
                if (shift && type.front() == 'i') type.front() = 'u';
                hint(value, std::move(type));
            };
            if (const auto* call = std::get_if<CallExpr>(&syntax)) {
                const auto callee = ungroup(call->callee);
                const auto* entry = resolved[callee.index];
                if (!entry || !entry->runtime) return;
                const auto& params = entry->runtime->items;
                const auto& tree = session.index->files.at(entry->name.file)->ast;
                auto next = params.begin();
                if (next != params.end() && next->receiver && std::holds_alternative<MemberExpr>(ast.exprs[callee.index].syntax)) ++next;
                for (const auto& arg : call->arguments.items) {
                    auto param = next;
                    if (arg.name)
                        param = std::ranges::find_if(params, [&](const Parameter& p) { return p.name && p.name->symbol == arg.name->symbol; });
                    else if (next != params.end()) ++next;
                    if (arg.expansion || param == params.end() || param->pack) break;
                    if (arg.value && param->type)
                        hint(*arg.value, declaredType(callee, tree.types[param->type->index].source));
                }
            }
            else if (const auto* match = std::get_if<MatchExpr>(&syntax)) {
                const auto type = operandType(match->scrutinee);
                for (const auto& arm : match->body.arms) {
                    for (auto pattern : arm.patterns) {
                        const auto* operand = std::get_if<OperandPattern>(&ast.patterns[pattern.index].syntax);
                        if (!operand) continue;
                        const auto* range = std::get_if<RangeExpr>(&ast.exprs[ungroup(operand->expression).index].syntax);
                        if (!range) continue;
                        if (range->first) hint(*range->first, type);
                        if (range->last) hint(*range->last, type);
                    }
                }
            }
            else if (const auto* cmp = std::get_if<ComparisonExpr>(&syntax)) {
                const auto* left = std::get_if<ExprID>(&cmp->left);
                const auto* right = std::get_if<ExprID>(&cmp->right);
                if (left && right) {
                    other(*left, *right);
                    other(*right, *left);
                }
            }
            else if (const auto* op = std::get_if<BinaryExpr>(&syntax)) {
                const auto name = session.names.text(op->operation);
                const bool shift = name == "<<" || name == ">>";
                if (!shift) other(op->left, op->right);
                other(op->right, op->left, shift);
                if ((name == "+" || name == "-") && written(op->left).ends_with('*') && evaluator.matches(op->right))
                    naturalLiterals.try_emplace(ungroup(op->right).index);
            }
            else if (const auto* op = std::get_if<AssignmentExpr>(&syntax)) other(op->right, op->left);
            else if (const auto* index = std::get_if<IndexExpr>(&syntax)) {
                const auto type = written(index->operand);
                if (!type.ends_with(']')) return;
                const auto key = ungroup(index->index);
                if (const auto* range = std::get_if<RangeExpr>(&ast.exprs[key.index].syntax)) {
                    if (range->first) hint(*range->first, "usize");
                    if (range->last) hint(*range->last, "usize");
                }
                else hint(index->index, "usize");
            }
            else if (const auto* range = std::get_if<RangeExpr>(&syntax)) {
                if (auto it = expected.find(id.index); it != expected.end()) {
                    if (const auto* type = std::get_if<RangeType>(&ast.types[it->second.index].syntax)) {
                        if (range->first) hint(*range->first, text(type->first));
                        if (range->last) hint(*range->last, text(type->last));
                    }
                }
                if (range->first && range->last) {
                    other(*range->first, *range->last);
                    other(*range->last, *range->first);
                }
            }
            else if (const auto* init = std::get_if<InitializerExpr>(&syntax)) {
                auto type = context(id);
                if (const auto it = literalContexts.find(id.index); type.empty() && it != literalContexts.end()) type = it->second;
                if (!type.ends_with(']') || !type.contains('[')) return;
                const auto element = type.substr(0, type.rfind('['));
                for (const auto& item : init->items) {
                    if (item.value && !item.spread) hint(*item.value, element);
                    if (item.repeat) hint(*item.repeat, "usize");
                }
            }
        }

        inline std::optional<SourceRange> token(std::size_t begin, std::size_t end, std::string_view word = {}) const {
            auto it = std::ranges::lower_bound(result.tokens, begin, {}, &SourceRange::begin);
            for (; it != result.tokens.end() && it->end <= end; ++it)
                if (word.empty() || declarations.text(*it) == word) return *it;
            return {};
        }

        inline void show(SourceRange at, const Results& lines, std::string docs) {
            auto code = hover.format(lines);
            if (code.empty()) return;
            result.hovers.insert_or_assign(at.begin, Navigation::Hover{at, std::move(code), std::move(docs)});
        }

        inline void each(ExprID id, auto visit) const {
            if (instances[id.index].empty()) visit(nullptr, checked(id, nullptr));
            else
                for (const auto& [instance, value] : instances[id.index]) visit(instance, *value);
        }

        inline void traitQuery(ExprID id, const TraitQueryExpr& query) {
            const auto at = token(source(ast, query.trait).end, source(ast, query.subject).begin, "in");
            if (!at) return;
            Results lines;
            each(id, [&](Instance instance, const TypedExpression& value) {
                const auto& type = table[value.type];
                if (!value.constantBits) return;
                if (type.name == "bool" || table[value.expected].name == "bool" || !*value.constantBits) {
                    lines.add(declarations.text(ast.exprs[id.index].source), *value.constantBits ? "true" : "false", instance);
                    return;
                }
                if (type.form != TypeForm::TraitImplementation) return;
                auto subject = type.parts[0];
                if (table[subject].form == TypeForm::TraitSelf && instance && instance->owner) subject = *instance->owner;
                auto owner = hover.spelling(subject);
                auto trait = hover.spelling(type.parts[1]);
                if (!owner.empty() && !trait.empty()) lines.add({}, "trait " + trait + " in " + owner, instance);
            });
            show(*at, lines, {});
        }

        inline void packAccess(ExprID id) {
            const auto& node = ast.exprs[id.index];
            Results lines;
            std::optional<SourceRange> at;
            if (const auto* definition = definitionFacts[id.index]) {
                if (const auto* index = std::get_if<IndexExpr>(&node.syntax); index && definition->packElement) {
                    at = token(ast.exprs[index->operand.index].source.end, node.source.end, "[");
                    lines.add(declarations.text(node.source), symbolicArgument(definition->constantValue.value_or(definition->type)), nullptr);
                }
                else if (const auto* path = std::get_if<PathExpr>(&node.syntax); path && path->segment.name
                    && definition->builtin == "pack-length" && definition->constantBits) {
                    at = path->segment.name->at.source;
                    lines.add(declarations.text(node.source), std::to_string(*definition->constantBits), nullptr);
                }
                if (at && !lines.groups.empty()) return show(*at, lines, {});
            }
            each(id, [&](Instance instance, const TypedExpression& value) {
                if (const auto* index = std::get_if<IndexExpr>(&node.syntax); index && value.packElement) {
                    at = token(ast.exprs[index->operand.index].source.end, node.source.end, "[");
                    lines.add(declarations.text(node.source), hover.argumentSpelling(value.constantValue.value_or(value.type)), instance);
                } else if (const auto* path = std::get_if<PathExpr>(&node.syntax); path && path->segment.name
                    && value.builtin == "pack-length" && value.constantBits) {
                    at = path->segment.name->at.source;
                    lines.add(declarations.text(node.source), std::to_string(*value.constantBits), instance);
                }
            });
            if (at) show(*at, lines, {});
        }

        inline void packExpansion(const Argument& arg) {
            if (!arg.expansion || !arg.value) return;
            const auto pattern = ast.exprs[arg.value->index].source;
            const auto at = token(arg.at.source.begin, pattern.begin, "...");
            if (!at) return;
            if (showPackDeclaration(*arg.value, arg.at.source, *at)) return;
            std::vector<std::pair<Instance, std::vector<ID>>> types;
            for (const auto& [caller, value] : instances[arg.value->index]) {
                if (!hover.complete(value->type)) continue;
                if (types.empty() || types.back().first != caller) types.emplace_back(caller, std::vector<ID>{});
                types.back().second.push_back(value->type);
            }
            if (const auto empty = emptyExpansions.find(arg.at.source.begin); empty != emptyExpansions.end())
                for (auto instance : empty->second) types.emplace_back(instance, std::vector<ID>{});
            Results lines;
            const auto limit = hoverDisplayLimits.packElements;
            for (const auto& [caller, elements] : types) {
                auto text = std::string("(pack");
                for (std::size_t i = 0; i < std::min(limit, elements.size()); ++i) {
                    text += i == 0 ? " " : ", ";
                    text += hover.spelling(elements[i]);
                }
                if (elements.size() > limit) text += ", ... " + std::to_string(elements.size() - limit) + " more";
                lines.add(declarations.text(pattern), text + ')', caller);
            }
            show(*at, lines, {});
        }

        inline bool showPackDeclaration(TypeOrExpr expression, SourceRange expansion, SourceRange at) {
            const auto* pack = expandedPack(expression, expansion);
            if (!pack) return false;
            auto signature = pack->signature;
            if (signature.starts_with("(view) ")) signature.erase(0, 7);
            else if (signature.starts_with("(local) ")) signature.erase(0, 8);
            else if (signature.starts_with("(comptime) ")) signature.erase(0, 11);
            result.hovers.insert_or_assign(at.begin, Navigation::Hover{at, std::move(signature)});
            return true;
        }

        inline void comptimeExpansion(const ComptimeArgumentList* args) {
            if (!args) return;
            for (const auto& item : args->items) {
                const auto* arg = std::get_if<ComptimeArgument>(&item);
                if (!arg || !arg->expansion || !arg->value) continue;
                const auto pattern = source(ast, *arg->value);
                const auto at = token(arg->at.source.begin, pattern.begin, "...");
                if (!at || showPackDeclaration(*arg->value, arg->at.source, *at)) continue;
                const auto* expr = std::get_if<ExprID>(&*arg->value);
                std::map<Instance, std::vector<std::string>> values;
                auto append = [&](Instance instance, auto spelling) {
                    auto& pack = values[instance];
                    if (pack.size() >= hoverDisplayLimits.packElements + 1) return;
                    auto text = spelling();
                    if (!text.empty()) pack.push_back(std::move(text));
                };
                if (const auto types = comptimeTypeExpansions.find(pattern.begin); types != comptimeTypeExpansions.end()) {
                    for (const auto& [instance, type] : types->second) append(instance, [&] { return hover.spelling(type); });
                }
                else if (expr) {
                    for (const auto& [instance, value] : instances[expr->index]) append(instance, [&] {
                        return value->constantValue ? hover.argumentSpelling(*value->constantValue)
                            : value->constantBits ? number(hover.spelling(value->type), *value->constantBits) : hover.spelling(value->type);
                    });
                }
                Results lines;
                if (const auto empty = emptyExpansions.find(arg->at.source.begin); empty != emptyExpansions.end())
                    for (auto instance : empty->second) lines.add(declarations.text(pattern), "(pack)", instance);
                for (const auto& [instance, elements] : values) {
                    if (elements.empty()) continue;
                    std::string text = "(pack";
                    for (std::size_t i = 0; i < std::min(elements.size(), hoverDisplayLimits.packElements); ++i)
                        text += (i ? ", " : " ") + elements[i];
                    if (elements.size() > hoverDisplayLimits.packElements) text += ", ...";
                    lines.add(declarations.text(pattern), text + ')', instance);
                }
                show(*at, lines, {});
            }
        }

        static inline std::string bounds(bool inclusive) {
            return inclusive ? "Includes start and end." : "Includes start, excludes end.";
        }

        inline void rangeType(const RangeType& range, SourceRange at) {
            const auto op = token(ast.types[range.first.index].source.end, ast.types[range.last.index].source.begin, range.inclusive ? "..=" : "..");
            if (!op) return;
            Results lines;
            const auto type = declarations.text(at);
            lines.add({}, type, nullptr);
            show(*op, lines, bounds(range.inclusive));
        }

        inline std::optional<TypeID> typeSyntax(TypeOrExpr part) const {
            if (const auto* type = std::get_if<TypeID>(&part)) return *type;
            const auto* wrapped = std::get_if<TypeOperandExpr>(&ast.exprs[ungroup(std::get<ExprID>(part)).index].syntax);
            return wrapped ? std::optional{wrapped->type} : std::nullopt;
        }

        inline const TypeSyntax* ungroupedTypeSyntax(TypeOrExpr part) const {
            auto type = typeSyntax(part);
            if (!type) return nullptr;
            while (const auto* group = std::get_if<GroupType>(&ast.types[type->index].syntax)) type = group->type;
            return &ast.types[type->index].syntax;
        }

        inline bool wholeTypePack(TypeOrExpr part) const {
            const auto* expr = std::get_if<ExprID>(&part);
            const auto* use = declarations.primary(ast.file, expr ? TypeOrExpr{ungroup(*expr)} : part);
            return use && use->target.kind == "pack" && !use->expansion;
        }

        inline bool typePackIndex(const ArrayType& array) const {
            return array.length && wholeTypePack(array.element);
        }

        inline void typeConstructors() {
            // Only postfix constructors and grouping extend a qualifier's type.
            // Callable parameters, captures and iterator endpoints start their own chains.
            std::vector<std::optional<TypeOrExpr>> parents(ast.types.size()), expressionParents(ast.exprs.size());
            const auto parent = [&](TypeOrExpr part) -> std::optional<TypeOrExpr>& {
                if (const auto id = typeSyntax(part)) return parents[id->index];
                return expressionParents[ungroup(std::get<ExprID>(part)).index];
            };
            for (std::size_t i = 0; i < ast.types.size(); ++i) {
                const auto link = [&](TypeOrExpr part) { parent(part) = TypeID{i}; };
                const auto& syntax = ast.types[i].syntax;
                if (const auto* group = std::get_if<GroupType>(&syntax)) link(group->type);
                else if (const auto* qualifier = std::get_if<QualifierType>(&syntax)) link(qualifier->type);
                else if (const auto* array = std::get_if<ArrayType>(&syntax); array && !typePackIndex(*array)) link(array->element);
                else if (const auto* slice = std::get_if<SliceType>(&syntax)) link(slice->element);
            }
            for (auto i : ambiguousTypeConstructors) {
                const auto& syntax = ast.exprs[i].syntax;
                if (const auto* postfix = std::get_if<PostfixExpr>(&syntax)) parent(postfix->operand) = ExprID{i};
                else if (const auto* index = std::get_if<IndexExpr>(&syntax)) parent(index->operand) = ExprID{i};
            }
            const auto endToken = [&](SourceRange at, std::string_view word) -> std::optional<SourceRange> {
                return at.end - at.begin >= word.size() ? token(at.end - word.size(), at.end, word) : std::nullopt;
            };
            const auto quoted = [&](SourceRange at) {
                auto value = declarations.text(at);
                if (!result.markdown || value.empty()) return value;
                std::string fence = "`";
                while (value.contains(fence)) fence += '`';
                const auto padding = value.starts_with('`') || value.ends_with('`') ? " " : "";
                return fence + padding + value + padding + fence;
            };
            const auto pointer = [&](const TypeSyntax* syntax) {
                const auto* qualifier = syntax ? std::get_if<QualifierType>(syntax) : nullptr;
                return qualifier && session.names.text(qualifier->qualifier) == "*";
            };
            const auto put = [&](std::optional<SourceRange> sign, SourceRange type, const std::string& docs) {
                if (sign) result.hovers.try_emplace(sign->begin, Navigation::Hover{*sign, declarations.text(type), docs});
            };
            const auto parameters = [&](SourceRange at, SourceRange type, const std::string& docs) {
                put(token(at.begin, std::min(at.end, at.begin + 1), "("), type, docs);
                put(endToken(at, ")"), type, docs);
            };
            const auto arrayHover = [&](SourceRange at, SourceRange element, std::optional<ExprID> length, bool inferLength) {
                auto docs = "Array of " + quoted(element) + " elements";
                if (inferLength) docs += " with length inferred from context";
                else if (length) docs += " with length " + quoted(ast.exprs[length->index].source);
                docs += '.';
                put(token(element.end, at.end, "["), at, docs);
                put(endToken(at, "]"), at, docs);
            };
            const auto mutableType = [&](std::optional<SourceRange> mark, TypeOrExpr part, TypeOrExpr type) {
                if (!mark) return;
                auto outer = parent(type);
                while (outer) {
                    const auto id = typeSyntax(*outer);
                    if (!id || !std::holds_alternative<GroupType>(ast.types[id->index].syntax)) break;
                    outer = parent(*outer);
                }
                const auto* enclosing = outer ? ungroupedTypeSyntax(*outer) : nullptr;
                const auto* base = ungroupedTypeSyntax(part);
                if (const auto* nullable = base ? std::get_if<QualifierType>(base) : nullptr;
                    nullable && session.names.text(nullable->qualifier) == "?") base = ungroupedTypeSyntax(nullable->type);
                const char* subject = "the value";
                if (pointer(enclosing)) subject = "the pointed-to value";
                else if (enclosing && std::holds_alternative<SliceType>(*enclosing)) subject = "the elements of the slice";
                else if (pointer(base)) subject = "the pointer itself";
                else if (base && std::holds_alternative<SliceType>(*base)) subject = "the slice itself";
                else if (const auto* array = base ? std::get_if<ArrayType>(base) : nullptr; array && !typePackIndex(*array)) subject = "the array";
                else if (const auto* expr = std::get_if<ExprID>(&part)) {
                    const auto id = ungroup(*expr);
                    if (ambiguousTypeConstructors.contains(id.index) && std::holds_alternative<IndexExpr>(ast.exprs[id.index].syntax))
                        subject = "the array";
                }
                const auto docs = "Makes " + std::string(subject) + " mutable: " + quoted(source(ast, part)) + ".";
                while (const auto root = parent(type)) type = *root;
                put(mark, source(ast, type), docs);
            };
            for (std::size_t i = 0; i < ast.types.size(); ++i) {
                const auto& node = ast.types[i];
                if (const auto* qualifier = std::get_if<QualifierType>(&node.syntax)) {
                    const auto word = session.names.text(qualifier->qualifier);
                    const auto part = source(ast, qualifier->type);
                    const auto mark = token(part.end, node.source.end, word);
                    if (!mark) continue;
                    if (word == "*") put(mark, node.source, "Pointer to " + quoted(part) + ".");
                    else if (word == "?") {
                        const auto* base = ungroupedTypeSyntax(qualifier->type);
                        const auto* closure = base ? std::get_if<ClosureType>(base) : nullptr;
                        const auto kind = pointer(base) ? "the pointer" : closure && closure->captures.empty() ? "the closure without captures" : "the type";
                        put(mark, node.source, "Makes " + std::string(kind) + " nullable: " + quoted(part) + ".");
                    }
                    else if (word == "!") mutableType(mark, qualifier->type, TypeID{i});
                }
                else if (const auto* array = std::get_if<ArrayType>(&node.syntax)) {
                    if (typePackIndex(*array)) continue;
                    arrayHover(node.source, source(ast, array->element), array->length, array->inferLength);
                }
                else if (const auto* slice = std::get_if<SliceType>(&node.syntax)) {
                    const auto element = source(ast, slice->element);
                    const auto docs = "Slice of " + quoted(element) + " elements.";
                    put(token(element.end, node.source.end, "["), node.source, docs);
                    put(endToken(node.source, "]"), node.source, docs);
                }
                else if (const auto* function = std::get_if<FunctionType>(&node.syntax))
                    parameters(function->parameters.at.source, node.source, "Parameter list of the function type.");
                else if (const auto* closure = std::get_if<ClosureType>(&node.syntax)) {
                    const auto result = ast.types[closure->result.index].source;
                    const auto lastCapture = closure->captures.empty() ? node.source.begin : ast.types[closure->captures.back().index].source.end;
                    put(token(node.source.begin, result.begin, "["), node.source, "Capture list of the closure type.");
                    put(token(lastCapture, result.begin, "]"), node.source, "Capture list of the closure type.");
                    parameters(closure->parameters.at.source, node.source, "Parameter list of the closure type.");
                }
                else if (const auto* iterator = std::get_if<IteratorType>(&node.syntax)) {
                    const auto yielded = source(ast, iterator->yielded);
                    const auto returned = ast.types[iterator->returned.index].source;
                    put(token(yielded.end, returned.begin, "~>"), node.source, "Yield type " + quoted(yielded) + ", return type " + quoted(returned) + ".");
                }
            }
            for (auto i : ambiguousTypeConstructors) {
                const auto& node = ast.exprs[i];
                if (const auto* postfix = std::get_if<PostfixExpr>(&node.syntax))
                    mutableType(token(source(ast, postfix->operand).end, node.source.end, "!"), postfix->operand, ExprID{i});
                else if (const auto* index = std::get_if<IndexExpr>(&node.syntax))
                    arrayHover(node.source, source(ast, index->operand), index->index, false);
                else if (const auto* call = std::get_if<CallExpr>(&node.syntax))
                    parameters(call->arguments.at.source, node.source, "Parameter list of the function type.");
            }
        }

        inline void rangeValue(ExprID id, const RangeExpr& range, LiteralEvaluator& evaluator) {
            const auto at = ast.exprs[id.index].source;
            const auto sign = range.inclusive ? "..=" : "..";
            auto op = token(range.first ? ast.exprs[range.first->index].source.end : at.begin, at.end, sign);
            if (!op) return;
            const auto slice = slices.find(id.index);
            auto docs = bounds(range.inclusive);
            auto declared = context(id);
            if (declared.empty() && range.first && range.last) {
                auto a = operandType(*range.first), b = operandType(*range.last);
                if (auto it = literalContexts.find(range.first->index); a.empty() && it != literalContexts.end()) a = it->second;
                if (auto it = literalContexts.find(range.last->index); b.empty() && it != literalContexts.end()) b = it->second;
                if (a.empty() && evaluator.matches(*range.first)) a = b;
                if (b.empty() && evaluator.matches(*range.last)) b = a;
                if (!a.empty() && a == b) declared = a + sign + b;
                if (declared.empty() && naturalLiterals.contains(range.first->index) && naturalLiterals.contains(range.last->index))
                    if (const auto& type = naturalLiterals.at(range.first->index); !type.empty()) declared = type + sign + type;
            }
            if (slice != slices.end()) {
                const auto base = slice->second;
                if (!range.first) docs += "\n\nstart = 0";
                if (!range.last) {
                    auto end = declarations.text(ast.exprs[base.index].source) + ".len()";
                    const auto type = written(base);
                    if (type.ends_with(']') && !type.ends_with("[]") && type.contains('[') && !type.ends_with("[auto]"))
                        end = type.substr(type.rfind('[') + 1, type.size() - type.rfind('[') - 2);
                    if (!end.empty()) docs += "\n\nend = " + end;
                }
            }
            Results lines;
            // A match pattern records checked expressions for its bounds, but
            // not for the range itself. Follow their instances in that case.
            const bool literals = range.first && range.last && evaluator.matches(*range.first) && evaluator.matches(*range.last);
            const auto facts = literals && instances[id.index].empty() ? *range.first : id;
            each(facts, [&](Instance instance, const TypedExpression&) {
                auto type = declared.empty() ? hover.spelling(checked(id, instance).type) : declared;
                if (type.empty() && literals) {
                    const auto first = hover.spelling(checked(*range.first, instance).type);
                    const auto last = hover.spelling(checked(*range.last, instance).type);
                    type = !first.empty() && first == last ? first + sign + last : declarations.text(at);
                }
                if (type.empty() && slice != slices.end()) type = std::string("usize") + sign + "usize";
                if (type.empty()) return;
                lines.add({}, type, !declared.empty() || slice != slices.end() ? nullptr : instance);
            });
            show(*op, lines, docs);
        }

        inline void member(ExprID id, const MemberExpr& access) {
            if (!access.member.name || resolved[id.index] || instanceMembers.contains(id.index)) return;
            const auto at = access.member.name->at.source;
            const auto name = declarations.text(at);
            const bool method = name == "len" || name == "ptr";
            if (!method && name != "start" && name != "end") return;
            auto receiver = [&](bool specialize) {
                auto type = written(access.operand, specialize);
                if (access.dereference && type.ends_with('*')) {
                    type.pop_back();
                    if (type.ends_with('!')) type.pop_back();
                }
                return type;
            };
            // Classify tokens from the declaration and checked facts only.
            // Hover substitution may reveal or hide the receiver's shape.
            const auto original = receiver(false);
            const auto declared = receiver(true);
            auto matches = [&](const std::string& type) { return method ? type.ends_with("[]") : type.contains(".."); };
            bool highlight = false;
            Results lines;
            each(id, [&](Instance instance, const TypedExpression& expr) {
                auto owner = checked(access.operand, instance).type;
                if (access.dereference && table[owner].form == TypeForm::Pointer) owner = table.valueType(table[owner].parts.front());
                const auto checkedType = original.empty() || declared.empty() ? hover.spelling(owner) : "";
                const auto& shape = original.empty() ? checkedType : original;
                if (!shape.empty() && (matches(shape) || expr.builtin == name)) highlight = true;
                const auto& type = declared.empty() ? checkedType : declared;
                if (type.empty()) return;
                std::string code;
                if (method && type.ends_with("[]")) {
                    auto returns = name == "len" ? "usize" : type.substr(0, type.size() - 2) + "*";
                    code = returns + " " + type + ":" + name + "(self)";
                }
                else if (!method && type.contains("..")) code = "(field) " + type.substr(0, type.find("..")) + " " + type + ":" + name;
                else if (expr.builtin == name) {
                    auto value = expr.type;
                    if (method && !table[value].parts.empty()) value = table[value].parts.front();
                    code = (method ? "" : "(field) ") + hover.spelling(value) + " " + type + ":" + name + (method ? "(self)" : "");
                }
                else return;
                lines.add({}, code, !declared.empty() && matches(declared) ? nullptr : instance);
            });
            if (highlight) result.highlights.try_emplace(at.begin, Navigation::Highlight{at, method ? SymbolKind::Method : SymbolKind::Property, false, false, false, true});
            show(at, lines, method ? "Built-in method." : "Built-in field.");
        }

        static inline std::string number(std::string_view type, std::uint64_t bits) {
            if (type == "bool") return bits ? "true" : "false";
            if (type.starts_with('f')) {
                char buffer[64];
                auto end = type == "f32" ?
                    std::to_chars(buffer, buffer + sizeof(buffer), std::bit_cast<float>(static_cast<std::uint32_t>(bits))).ptr :
                    std::to_chars(buffer, buffer + sizeof(buffer), std::bit_cast<double>(bits)).ptr;
                return {buffer, end};
            }
            if (type.starts_with('i') && TypeTable::width(type)) {
                const auto extended = IntegerValue{TypeTable::width(type), true}.extend(bits);
                return std::to_string(std::bit_cast<std::int64_t>(extended));
            }
            return std::to_string(bits);
        }

        // For bodies that have never been checked, reuse the front end's exact
        // evaluator in an isolated table. Do not specialize a generic function.
        inline std::string evaluate(ExprID id, std::string declared, const LiteralExpr* leaf, LiteralEvaluator& evaluator, TypedExpression& value) {
            const auto at = ast.exprs[id.index].source;
            const auto word = leaf ? session.names.text(leaf->spelling) : std::string_view{};
            auto& types = scratch.table;
            if (word == "true" || word == "false") {
                value.constantBits = word == "true";
                return "bool";
            }
            if (word == "void" && declared.ends_with('?')) {
                value.constantBits = 0;
                return declared;
            }
            if (leaf && (leaf->tokenKind == TokenKind::Character || leaf->tokenKind == TokenKind::String)) {
                auto target = TypeTable::deferred;
                for (auto encoding : {"u8", "u16", "u32"}) {
                    if (!declared.starts_with(encoding)) continue;
                    target = types.primitive(encoding);
                    if (declared.ends_with("[]")) target = types.wrap(TypeForm::Slice, target);
                    else if (declared.contains('[')) target = types.wrap(TypeForm::Array, target);
                    else if (declared.contains('*')) {
                        target = types.wrap(TypeForm::Pointer, target);
                        if (declared.ends_with('?')) target = types.wrap(TypeForm::Nullable, target);
                    }
                }
                auto type = LiteralTyper{types, scratch.diagnostics, at, value}.quoted(word, leaf->tokenKind == TokenKind::Character, target);
                return type == TypeTable::error ? "" : types.spelling(type);
            }
            if (leaf && leaf->tokenKind != TokenKind::Integer && leaf->tokenKind != TokenKind::Float) return {};
            const auto* comparison = std::get_if<ComparisonExpr>(&ast.exprs[id.index].syntax);
            if (!leaf && !comparison && !evaluator.matches(id)) return {};
            auto& exprs = scratch.files[ast.file].expressions;
            if (exprs.empty()) exprs.resize(ast.exprs.size());
            if (comparison) {
                const auto* left = std::get_if<ExprID>(&comparison->left);
                const auto* right = std::get_if<ExprID>(&comparison->right);
                if (!left || !right || !evaluator.matches(*left) || !evaluator.matches(*right)) return {};
                if (evaluator.compare(id, *left, *right, session.names.text(comparison->operation)) == TypeTable::error) return {};
                value = exprs[id.index];
                return "bool";
            }
            const auto suffix = leaf ? NumericLiteral(word, leaf->tokenKind == TokenKind::Float).suffix : std::string_view{};
            if (const auto negative = signedLiterals.find(id.index); negative != signedLiterals.end()) id = negative->second;
            const auto target = TypeTable::width(declared) ? types.primitive(declared) : TypeTable::deferred;
            const auto type = evaluator.number(id, target, suffix);
            if (type == TypeTable::error) return {};
            value = exprs[id.index];
            value.expected = target;
            return types.spelling(type);
        }

        inline void literal(ExprID id, LiteralEvaluator& evaluator) {
            const auto& node = ast.exprs[id.index];
            if (const auto* name = std::get_if<NameExpr>(&node.syntax); name && name->name) {
                const auto word = session.names.text(name->name->symbol);
                if ((word == "true" || word == "false") && !resolved[id.index])
                    result.hovers.insert_or_assign(node.source.begin, Navigation::Hover{node.source, "(literal) bool = " + std::string(word)});
                return;
            }
            const auto* leaf = std::get_if<LiteralExpr>(&node.syntax);
            const auto word = leaf ? session.names.text(leaf->spelling) : std::string_view{};
            if (word == "void") {
                auto it = result.highlights.find(node.source.begin);
                if (it != result.highlights.end() && it->second.kind == SymbolKind::Type) return;
                result.highlights.try_emplace(node.source.begin, Navigation::Highlight{node.source, SymbolKind::Literal});
            }
            const bool numeric = evaluator.matches(id);
            if (!leaf && !numeric && !std::holds_alternative<ComparisonExpr>(node.syntax)) return;
            if (word == "self") return;
            auto declared = context(id);
            if (declared.empty()) {
                const auto it = literalContexts.find(id.index);
                if (it != literalContexts.end()) declared = it->second;
            }
            Results lines;
            std::string docs;
            bool nullPointer = false, nullClosure = false;
            const auto negative = signedLiterals.find(id.index);
            const auto inferred = naturalLiterals.find(id.index);
            const bool natural = inferred != naturalLiterals.end()
                || (expected.contains(id.index) && text(expected.at(id.index)) == "auto");
            each(negative == signedLiterals.end() ? id : negative->second, [&](Instance instance, const TypedExpression& expr) {
                auto type = hover.spelling(expr.type);
                const auto* value = &expr;
                TypedExpression fallback;
                if (table[expr.type].form == TypeForm::Literal && !natural) return;
                if ((type.empty() || natural) && (natural || !instance) && expr.type != TypeTable::error) {
                    type = evaluate(id, inferred != naturalLiterals.end() && !inferred->second.empty() ? inferred->second : declared,
                        leaf, evaluator, fallback);
                    if (numeric && declared.empty() && !natural) {
                        if (fallback.constantBits) lines.add({}, "(literal) " + number(type, *fallback.constantBits), nullptr);
                        else if (leaf) lines.add({}, "(literal) " + std::string(word), nullptr);
                        return;
                    }
                    value = &fallback;
                }
                if (type.empty() || (!leaf && !value->numericLiteral)) return;
                auto display = type;
                if (!declared.empty() && !declared.contains("auto") && (numeric || word == "void" || value->stringUnits || (leaf && leaf->tokenKind == TokenKind::Character))) {
                    display = declared;
                }
                auto code = "(literal) " + display;
                if (value->stringUnits) {
                    docs = "Length: " + std::to_string(value->stringUnits->size());
                    if (word.substr(0, word.find('"')).contains('c')) docs += " (excluding the terminating zero).";
                    else {
                        TypedExpression plain;
                        const auto defaultType = LiteralTyper{scratch.table, scratch.diagnostics, node.source, plain}.quoted(word, false, TypeTable::deferred);
                        const auto ordinary = scratch.table.spelling(defaultType);
                        if (defaultType != TypeTable::error && ordinary != type) {
                            const std::string tick = result.markdown ? "`" : "";
                            docs = "Type inferred from context, otherwise " + tick + ordinary + tick + ".\n" + docs;
                        }
                    }
                }
                else if (value->constantBits) {
                    code += " = " + (word == "void" ? "void" : number(type, *value->constantBits));
                    if (word == "void") {
                        const auto& shape = table[table.valueType(expr.type)];
                        if (shape.form == TypeForm::Nullable) {
                            const auto form = table[shape.parts.front()].form;
                            nullPointer |= form == TypeForm::Pointer;
                            nullClosure |= form == TypeForm::Closure;
                        }
                        else if (value == &fallback) {
                            // Uninstantiated bodies have only the written target type.
                            nullPointer |= type.ends_with("*?");
                            nullClosure |= type.ends_with(")?");
                        }
                    }
                    if (numeric) docs = (natural || value->expected == TypeTable::deferred) && declared.empty() && !type.starts_with('f') ?
                        "Smallest integer type that holds the value." :
                        "Type inferred from context.";
                }
                else return;
                const bool writtenContext = !declared.empty() && type == display && (TypeTable::width(declared) || value->stringUnits || word == "void")
                    || (leaf && (leaf->tokenKind == TokenKind::Integer || leaf->tokenKind == TokenKind::Float)
                        && !NumericLiteral(word, leaf->tokenKind == TokenKind::Float).suffix.empty());
                const bool symbolicContext = !declared.empty() && display == declared && (numeric || value->stringUnits);
                lines.add({}, code, writtenContext || symbolicContext || natural || word == "true" || word == "false" ? nullptr : instance);
            });
            if (lines.groups.empty()) return;
            if (word == "void") {
                if (nullPointer && !nullClosure) docs = "The null value of a nullable pointer. It points to no object.";
                else if (nullClosure && !nullPointer) docs = "The null value of a nullable closure. No function is bound.";
                else docs = "The null value of a nullable pointer or closure.";
            }
            // The exact result belongs to the entire literal subtree, including
            // grouping parentheses and operators. Discard any inner signatures.
            result.hovers.erase(result.hovers.lower_bound(node.source.begin), result.hovers.lower_bound(node.source.end));
            show(node.source, lines, docs);
        }

        inline void conversion(ExprID id, ExprID operand, std::optional<TypeID> target, LiteralEvaluator& evaluator) {
            const auto at = ast.exprs[id.index].source;
            const auto lhs = ast.exprs[operand.index].source;
            auto op = token(lhs.end, at.end, target ? "as" : "??");
            if (!op) return;
            if (target && evaluator.matches(operand)) {
                auto it = result.hovers.find(lhs.begin);
                if (it != result.hovers.end()) {
                    auto value = it->second;
                    value.range = *op;
                    result.hovers.insert_or_assign(op->begin, std::move(value));
                }
                return;
            }
            auto from = written(operand);
            if (from.empty()) from = sourceOperandType(operand);
            auto to = target ? text(*target) : written(id);
            if (to == "auto") to.clear();
            Results observed;
            observed.dependencies = dependencies(id);
            Navigation::Hover value{*op};
            std::optional<std::string> docs;
            const auto note = [&](std::string text) {
                if (!docs) docs = std::move(text);
                else if (*docs != text) docs->clear();
            };
            const auto pointer = [](const std::string& type) {
                const auto shape = ungroupType(type);
                return shape.ends_with('*') || shape.ends_with("*?");
            };
            const auto declared = !from.empty() && !to.empty() && ((!target && from.ends_with('?'))
                || ((TypeTable::width(from) || pointer(from)) && (TypeTable::width(to) || pointer(to))));
            const auto original = result.hovers.find(op->begin);
            each(id, [&](Instance instance, const TypedExpression& expr) {
                if (expr.type == TypeTable::error) return;
                const auto* entry = expr.target ? declarations.find(*expr.target) : nullptr;
                const auto a = declared || !instance ? from.empty() ? hover.spelling(checked(operand, instance).type) : from
                    : hover.spelling(checked(operand, instance).type);
                const auto b = to.empty() ? hover.spelling(expr.type) : to;
                if (a.empty() || b.empty()) return;
                const auto expression = a + " as " + b;
                std::string signature;
                if (entry) {
                    if (!instance && original != result.hovers.end() && !original->second.code.empty()) {
                        signature = original->second.code;
                        value.details = original->second.details;
                    }
                    else signature = entry->signature;
                    note(hover.documentation(entry->documentation.value_or(entry->name)));
                }
                else if (hover.complete(expr.type) || !target || (a.contains('*') && b.contains('*'))) {
                    signature = a + ":op " + b + "(~self)";
                    note("Built-in operator.");
                }
                if (!instance || (declared && !entry)) {
                    value.expression = expression;
                    value.code = std::move(signature);
                }
                else {
                    observed.add({}, expression, instance);
                    observed.add({}, std::move(signature), instance);
                }
            });
            auto extra = hover.format(observed);
            if (!extra.empty()) value.details = std::move(extra);
            value.documentation = docs.value_or("");
            if (!value.expression.empty() || !value.details.empty()) result.hovers.insert_or_assign(op->begin, std::move(value));
        }

        inline void build() {
            LiteralEvaluator evaluator{ast, session.names, scratch, nullptr, literalSubtrees};
            typeConstructors();
            for (const auto& node : ast.types) {
                if (const auto* range = std::get_if<RangeType>(&node.syntax)) rangeType(*range, node.source);
                if (const auto* name = std::get_if<NamedType>(&node.syntax); name && name->arguments) comptimeExpansion(&*name->arguments);
                if (const auto* path = std::get_if<PathType>(&node.syntax); path && path->segment.arguments) comptimeExpansion(&*path->segment.arguments);
            }
            for (const auto& node : ast.exprs) {
                if (const auto* index = std::get_if<IndexExpr>(&node.syntax)) slices.emplace(ungroup(index->index).index, index->operand);
                if (const auto* cast = std::get_if<ConversionExpr>(&node.syntax)) expected.emplace(cast->operand.index, cast->target);
            }
            for (const auto& node : ast.stmts) {
                if (const auto* statement = std::get_if<ExpressionStmt>(&node.syntax))
                    naturalLiterals.try_emplace(ungroup(statement->expression).index);
                const auto* loop = std::get_if<ForStmt>(&node.syntax);
                if (!loop || !loop->head) continue;
                const auto* iter = std::get_if<IteratorFor>(&*loop->head);
                const auto* simple = std::get_if<RangeFor>(&*loop->head);
                if (!iter && !simple) continue;
                if (const auto* range = std::get_if<RangeExpr>(&ast.exprs[ungroup(iter ? iter->iterable : simple->range).index].syntax)) {
                    if (!iter || !iter->type) {
                        if (range->first && range->last && evaluator.matches(*range->first) && evaluator.matches(*range->last)) {
                            auto& expressions = scratch.files[ast.file].expressions;
                            if (expressions.empty()) expressions.resize(ast.exprs.size());
                            const auto type = evaluator.commonBounds(*range->first, *range->last);
                            if (type != TypeTable::error) {
                                naturalLiterals.emplace(range->first->index, scratch.table[type].name);
                                naturalLiterals.emplace(range->last->index, scratch.table[type].name);
                            }
                        }
                        continue;
                    }
                    auto type = text(*iter->type);
                    if (type.ends_with('!')) type.pop_back();
                    if (type == "auto") continue;
                    for (auto bound : {range->first, range->last})
                        if (bound) literalContexts.emplace(bound->index, type);
                }
            }
            // Parents supply expected types before their operands are visited.
            for (std::size_t i = ast.exprs.size(); i-- > 0;) {
                const auto* prefix = std::get_if<PrefixExpr>(&ast.exprs[i].syntax);
                if (prefix && session.names.text(prefix->operation) == "-" && !evaluator.signedSuffix(prefix->operand).empty())
                    signedLiterals.emplace(ungroup(prefix->operand).index, ExprID{i});
                if (!instances[i].empty() || checked(ExprID{i}, nullptr).type == TypeTable::deferred) literalHints(ExprID{i}, evaluator);
            }
            for (std::size_t i = 0; i < ast.exprs.size(); ++i) {
                const auto& syntax = ast.exprs[i].syntax;
                ExprID id{i};
                comptimeExpansion(callArguments(id));
                if (const auto* range = std::get_if<RangeExpr>(&syntax)) rangeValue(id, *range, evaluator);
                else if (const auto* access = std::get_if<MemberExpr>(&syntax)) member(id, *access);
                else if (const auto* query = std::get_if<TraitQueryExpr>(&syntax)) traitQuery(id, *query);
                else if (const auto* call = std::get_if<CallExpr>(&syntax)) {
                    for (const auto& arg : call->arguments.items) packExpansion(arg);
                }
                else if (const auto* cast = std::get_if<ConversionExpr>(&syntax)) conversion(id, cast->operand, cast->target, evaluator);
                else if (const auto* postfix = std::get_if<PostfixExpr>(&syntax); postfix && session.names.text(postfix->operation) == "??")
                    conversion(id, postfix->operand, {}, evaluator);
                else literal(id, evaluator);
                if (std::holds_alternative<IndexExpr>(syntax) || std::holds_alternative<PathExpr>(syntax)) packAccess(id);
            }
        }
    };
} // namespace AOO::LSP