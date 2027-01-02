#pragma once

#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "BranchMembers.hpp"
#include "HoverBuilder.hpp"
#include "types/LiteralEvaluator.hpp"

namespace AOO::LSP {
    // Preserve declared spellings and use the symbolic checker for generic bodies.
    struct ExpressionContext {
        using ID = Frontend::SemanticTypeID;
        using Instance = const Frontend::FunctionInstance*;
        using Results = HoverBuilder::Results;
        using Entry = Declarations::Entry;

        HoverBuilder& hover;
        const Frontend::AST& ast;
        const Declarations& declarations = hover.declarations;
        const Boot::AnalysisSession& session = hover.session;
        Navigation& result = hover.result;
        const Frontend::TypeTable& table = session.types.table;
        std::map<std::size_t, Frontend::ExprID> initializers;
        std::set<std::size_t> conditionalBindings;
        std::set<std::size_t> instanceMembers;
        std::map<std::size_t, std::vector<BranchMembers::OwnerTypes>> narrowedMembers;
        std::set<std::size_t> ambiguousTypeConstructors;
        std::map<std::size_t, std::vector<Instance>> emptyExpansions;
        std::map<std::size_t, std::vector<std::pair<Instance, ID>>> comptimeTypeExpansions;
        std::map<std::size_t, const Frontend::CallExpr*> calls;
        std::map<std::size_t, Frontend::TypeID> expected;
        std::map<std::size_t, Frontend::ExprID> slices;
        std::map<std::size_t, std::string> literalContexts;
        std::map<std::size_t, std::string> naturalLiterals;
        std::map<std::size_t, std::optional<std::set<std::string>>> dependencyCache;
        std::map<std::size_t, Frontend::ExprID> signedLiterals;
        std::map<Frontend::FileID, std::map<std::size_t, const Frontend::NameUse*>> parameterUses;
        std::vector<std::vector<std::pair<Instance, const Frontend::TypedExpression*>>> instances;
        std::vector<const Entry*> resolved;
        std::vector<const std::vector<ID>*> symbolicCalls;
        std::vector<const Frontend::TypedExpression*> definitionFacts;
        std::vector<std::optional<std::string>> sourceOperandTypes;
        Frontend::ProgramTypes scratch;
        std::vector<std::optional<bool>> literalSubtrees;
        inline ExpressionContext(HoverBuilder& hover, const Frontend::AST& ast) :
            hover(hover), ast(ast), instances(ast.exprs.size()), resolved(ast.exprs.size()), symbolicCalls(ast.exprs.size()),
            definitionFacts(ast.exprs.size()), literalSubtrees(ast.exprs.size()) {}

        inline const Frontend::TypedExpression& checked(Frontend::ExprID id, Instance instance) const {
            if (instance) {
                auto it = instance->expressions.find(id.index);
                if (it != instance->expressions.end()) return it->second;
            }
            return session.types.files.at(ast.file).expressions[id.index];
        }

        inline std::string text(Frontend::TypeID id) const { return declarations.text(ast.types[id.index].source); }

        inline Frontend::ExprID ungroup(Frontend::ExprID id) const {
            while (const auto* group = std::get_if<Frontend::GroupExpr>(&ast.exprs[id.index].syntax)) id = group->expression;
            return id;
        }

        inline Frontend::SourceRange source(const Frontend::AST& tree, Frontend::TypeOrExpr id) const {
            if (const auto* type = std::get_if<Frontend::TypeID>(&id)) return tree.types[type->index].source;
            return tree.exprs[std::get<Frontend::ExprID>(id).index].source;
        }

        // Select a slot by declaration identity. A name alone would conflate
        // the T in Buf<T*, M> with the T declared by Buf itself.
        inline std::optional<Frontend::SourceRange> actual(const Entry* owner, const Frontend::ComptimeArgumentList* args, Frontend::SourceRange binding) const {
            if (!owner || !owner->comptime || !args) return {};
            const auto& params = owner->comptime->items;
            for (std::size_t i = 0; i < params.size(); ++i) {
                const auto& param = params[i];
                if (param.pack) break;
                if (!param.name || param.name->at.source.file != binding.file || param.name->at.source.begin != binding.begin) continue;
                for (std::size_t j = 0; j < args->items.size(); ++j) {
                    const auto* arg = std::get_if<Frontend::ComptimeArgument>(&args->items[j]);
                    if (!arg || arg->expansion) return {};
                    if (arg->name ? arg->name->symbol != param.name->symbol : i != j) continue;
                    if (!arg->value) return {};
                    return source(session.index->files.at(arg->at.source.file)->ast, *arg->value);
                }
            }
            return {};
        }

        inline Frontend::ExprID origin(Frontend::ExprID id) const {
            id = ungroup(id);
            while (true) {
                const auto& syntax = ast.exprs[id.index].syntax;
                if (const auto* prefix = std::get_if<Frontend::PrefixExpr>(&syntax)) {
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

        inline std::pair<const Entry*, const Frontend::ComptimeArgumentList*> writtenArguments(Frontend::FileID file, Frontend::TypeOrExpr id) const {
            const auto& tree = session.index->files.at(file)->ast;
            const Frontend::ComptimeArgumentList* arguments = nullptr;
            while (const auto* type = std::get_if<Frontend::TypeID>(&id)) {
                const auto& syntax = tree.types[type->index].syntax;
                if (const auto* group = std::get_if<Frontend::GroupType>(&syntax)) id = group->type;
                else if (const auto* qualifier = std::get_if<Frontend::QualifierType>(&syntax)) id = qualifier->type;
                else {
                    if (const auto* named = std::get_if<Frontend::NamedType>(&syntax); named && named->arguments) arguments = &*named->arguments;
                    if (const auto* path = std::get_if<Frontend::PathType>(&syntax); path && path->segment.arguments) arguments = &*path->segment.arguments;
                    break;
                }
            }
            if (const auto* expr = std::get_if<Frontend::ExprID>(&id); expr && file == ast.file) arguments = callArguments(*expr);
            const auto* use = declarations.primary(file, id);
            const auto* owner = use ? declarations.find(use->target) : nullptr;
            return {owner, arguments};
        }

        inline std::string typeArgument(Frontend::FileID file, Frontend::TypeOrExpr id, Frontend::SourceRange binding, std::optional<Frontend::ExprID> receiver = {}) {
            const auto [owner, arguments] = writtenArguments(file, id);
            const auto at = actual(owner, arguments, binding);
            // The receiver can itself be a field of another generic type.
            if (!at) return {};
            return receiver ? declaredType(*receiver, *at) : declarations.text(*at);
        }

        inline std::string receiverArgument(Frontend::ExprID receiver, Frontend::SourceRange binding, bool dereference) const {
            receiver = ungroup(receiver);
            const auto* definition = definitionFacts[receiver.index];
            const auto& types = definition ? session.genericDefinitions->types.table : table;
            auto type = types.valueType(definition ? definition->type : checked(receiver, nullptr).type);
            if (dereference && types[type].form == Frontend::TypeForm::Pointer) type = types.valueType(types[type].parts.front());
            return ownerArgument(types, type, binding);
        }

        inline std::string ownerArgument(const Frontend::TypeTable& types, ID type, Frontend::SourceRange binding) const {
            const auto& shape = types[type];
            if (!shape.declaration || shape.parts.empty()) return {};
            const auto& [file, declaration] = *shape.declaration;
            const auto* owner = declarations.find(Frontend::DeclarationRef{file, Frontend::DeclID{declaration}});
            if (!owner || !owner->comptime || owner->comptime->items.size() != shape.parts.size()) return {};
            const auto& params = owner->comptime->items;
            const auto param = std::ranges::find_if(params, [&](const auto& item) { return item.name && item.name->at.source == binding; });
            if (param == params.end()) return {};
            const auto value = shape.parts[param - params.begin()];
            if (value.index <= Frontend::TypeTable::inferred.index) return {};
            return hover.spelling(value, types, &types != &table);
        }

        inline std::string argument(Frontend::ExprID receiver, Frontend::SourceRange binding, bool dereference = false) {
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

        inline const Frontend::ComptimeArgumentList* callArguments(Frontend::ExprID id) const {
            const auto& syntax = ast.exprs[id.index].syntax;
            if (const auto* member = std::get_if<Frontend::MemberExpr>(&syntax); member && member->member.arguments) return &*member->member.arguments;
            if (const auto* name = std::get_if<Frontend::NameExpr>(&syntax); name && name->arguments) return &*name->arguments;
            if (const auto* path = std::get_if<Frontend::PathExpr>(&syntax); path && path->segment.arguments) return &*path->segment.arguments;
            return nullptr;
        }

        inline std::optional<HoverBuilder::AliasApplication> receiverAlias(Frontend::ExprID id, bool dereference = false) const {
            id = origin(id);
            const auto* entry = resolved[id.index];
            if (!entry || !entry->type || instanceMembers.contains(id.index)) return {};
            const auto file = entry->name.file;
            const auto& tree = session.index->files.at(file)->ast;
            Frontend::TypeOrExpr syntax = *entry->type;
            while (const auto* part = std::get_if<Frontend::TypeID>(&syntax)) {
                const auto& node = tree.types[part->index].syntax;
                if (const auto* group = std::get_if<Frontend::GroupType>(&node)) syntax = group->type;
                else if (const auto* qualifier = std::get_if<Frontend::QualifierType>(&node)) {
                    const auto word = session.names.text(qualifier->qualifier);
                    if (word == "*" && dereference) dereference = false;
                    else if (word != "!" && !(word == "?" && dereference)) break;
                    syntax = qualifier->type;
                }
                else break;
            }
            return hover.aliasApplication(file, syntax);
        }

        inline std::optional<HoverBuilder::AliasApplication> memberAlias(Frontend::ExprID id) const {
            const auto& syntax = ast.exprs[id.index].syntax;
            if (const auto* access = std::get_if<Frontend::MemberExpr>(&syntax)) return receiverAlias(access->operand, access->dereference);
            if (const auto* path = std::get_if<Frontend::PathExpr>(&syntax)) return hover.aliasApplication(ast.file, path->base);
            return {};
        }

        // Match a directly deducible parameter, e.g. free(T!* p) with
        // storage.ptr(). The declaration site identifies T, not its spelling.
        inline std::string deduced(Frontend::ExprID reference, const Entry& entry, Frontend::SourceRange binding) {
            const auto call = calls.find(reference.index);
            if (call == calls.end() || !entry.runtime) return {};
            const auto& tree = session.index->files.at(entry.name.file)->ast;
            const auto& params = entry.runtime->items;
            auto next = params.begin();
            if (std::holds_alternative<Frontend::MemberExpr>(ast.exprs[reference.index].syntax) && next != params.end() && next->receiver) ++next;
            for (const auto& arg : call->second->arguments.items) {
                auto param = next;
                if (arg.name) param = std::ranges::find_if(params, [&](const Frontend::Parameter& p) { return p.name && p.name->symbol == arg.name->symbol; });
                else if (next != params.end()) ++next;
                if (param == params.end() || !param->type || !arg.value || arg.expansion) continue;
                const auto at = tree.types[param->type->index].source;
                const auto& uses = parameters(entry.name.file);
                const auto it = uses.find(at.begin);
                if (it == uses.end()) continue;
                const auto& use = *it->second;
                if (use.target.kind != "comptime-parameter") continue;
                if (use.target.binding->file != binding.file || use.target.binding->begin != binding.begin) continue;
                auto suffix = declarations.text({at.file, use.range.end, at.end});
                if (suffix.ends_with('!')) suffix.pop_back();
                auto type = operandType(*arg.value);
                if (type.size() > suffix.size() && type.ends_with(suffix)) return type.substr(0, type.size() - suffix.size());
            }
            return {};
        }

        inline const std::map<std::size_t, const Frontend::NameUse*>& parameters(Frontend::FileID id) {
            auto [file, added] = parameterUses.try_emplace(id);
            if (added) {
                for (const auto& use : session.resolved.at(id).uses)
                    if ((use.target.kind == "comptime-parameter" || use.target.kind == "pack") && use.target.binding)
                        file->second.emplace(use.range.begin, &use);
            }
            return file->second;
        }

        inline std::string forwardedPackName(const Entry* entry, const Frontend::ComptimeArgumentList* arguments, Frontend::SourceRange binding) const {
            if (!entry || !entry->comptime || !arguments) return {};
            const auto& parameters = entry->comptime->items;
            const auto destination = std::ranges::find_if(parameters, [&](const auto& param) {
                return param.pack && param.name && param.name->at.source == binding;
            });
            if (destination == parameters.end() || std::ranges::count_if(parameters, &Frontend::ComptimeParameter::pack) != 1) return {};
            const auto prefix = static_cast<std::size_t>(destination - parameters.begin());
            if (arguments->items.size() != parameters.size()) return {};
            for (std::size_t i = 0; i < parameters.size(); ++i) {
                const auto* arg = std::get_if<Frontend::ComptimeArgument>(&arguments->items[i]);
                if (!arg || !arg->value || arg->name || arg->useDefault || arg->expansion != (i == prefix)) return {};
                if (i != prefix && !parameters[i].defaults.empty()) return {};
            }
            const auto& arg = std::get<Frontend::ComptimeArgument>(arguments->items[prefix]);
            const auto* use = declarations.primary(arg.at.source.file, *arg.value);
            if (!use || use->target.kind != "pack" || use->expansion != arg.at.source || !use->target.binding
                || source(session.index->files.at(arg.at.source.file)->ast, *arg.value) != use->range) return {};
            return declarations.text(use->range);
        }

        inline std::string packSubstitution(Frontend::ExprID reference, const Entry& entry, Frontend::SourceRange binding) const {
            if (entry.comptime && entry.comptime->at.source.file == binding.file
                && entry.comptime->at.source.begin <= binding.begin && binding.end <= entry.comptime->at.source.end)
                return forwardedPackName(&entry, callArguments(reference), binding);
            const auto& syntax = ast.exprs[reference.index].syntax;
            if (const auto* access = std::get_if<Frontend::MemberExpr>(&syntax)) {
                const auto receiver = origin(access->operand);
                const auto* base = resolved[receiver.index];
                if (!base || instanceMembers.contains(receiver.index)) return {};
                if (base->kind == SymbolKind::Self) return declarations.text(binding);
                if (!base->type) return {};
                const auto [owner, arguments] = writtenArguments(base->name.file, *base->type);
                return forwardedPackName(owner, arguments, binding);
            }
            if (const auto* path = std::get_if<Frontend::PathExpr>(&syntax)) {
                const auto [owner, arguments] = writtenArguments(ast.file, path->base);
                return forwardedPackName(owner, arguments, binding);
            }
            return {};
        }

        inline std::string substitution(Frontend::ExprID reference, const Entry& entry, Frontend::SourceRange binding) {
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
            if (const auto* access = std::get_if<Frontend::MemberExpr>(&syntax)) return argument(access->operand, binding, access->dereference);
            if (const auto* path = std::get_if<Frontend::PathExpr>(&syntax)) {
                if (const auto alias = hover.aliasApplication(ast.file, path->base))
                    if (const auto owner = hover.definitionAlias(*alias)) return ownerArgument(owner->table, owner->type, binding);
                return typeArgument(ast.file, path->base, binding);
            }
            return {};
        }

        inline std::string symbolicArgument(ID id) const {
            const auto& table = session.genericDefinitions->types.table;
            const auto known = [&](auto&& self, ID part) -> bool {
                if (part.index <= Frontend::TypeTable::inferred.index) return false;
                if (table.abbreviated(part)) return true;
                const auto& shape = table[part];
                if (shape.form == Frontend::TypeForm::ValueExpression || shape.form == Frontend::TypeForm::DependentType) return false;
                if (shape.form == Frontend::TypeForm::Array && !shape.length && !shape.lengthParameter) return false;
                if (shape.lengthParameter && !self(self, *shape.lengthParameter)) return false;
                return std::ranges::all_of(shape.parts, [&](ID child) { return self(self, child); })
                    && std::ranges::all_of(shape.captures, [&](ID child) { return self(self, child); });
            };
            if (!known(known, id)) return {};
            const auto& shape = table[id];
            auto value = table.spelling(id, shape.form == Frontend::TypeForm::ValueArgument);
            if (shape.form == Frontend::TypeForm::Pack) return value.empty() ? "(pack)" : "(pack " + value + ")";
            return value;
        }

        inline const Entry* expandedPack(Frontend::TypeOrExpr input, Frontend::SourceRange expansion) const {
            if (const auto* expr = std::get_if<Frontend::ExprID>(&input)) {
                input = ungroup(*expr);
                const auto* name = std::get_if<Frontend::NameExpr>(&ast.exprs[std::get<Frontend::ExprID>(input).index].syntax);
                if (!name || name->arguments) return nullptr;
            }
            else if (!std::holds_alternative<Frontend::NamedType>(ast.types[std::get<Frontend::TypeID>(input).index].syntax)) return nullptr;
            const auto* use = declarations.primary(ast.file, input);
            return use && use->target.kind == "pack" && use->expansion == expansion ? declarations.find(use->target) : nullptr;
        }

        inline void forwardedPacks(Frontend::ExprID ref, const Entry& entry, HoverBuilder::Context& context) const {
            const auto* params = entry.comptime ? &entry.comptime->items : nullptr;
            auto supply = [&](std::string name, std::string source) {
                if (std::ranges::none_of(context.supplied, [&](const auto& pair) { return pair.first == name; }))
                    context.supplied.emplace_back(std::move(name), std::move(source));
            };
            if (const auto* args = callArguments(ref); params && args && args->items.size() == 1) {
                const auto* arg = std::get_if<Frontend::ComptimeArgument>(&args->items.front());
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
            const auto target = std::ranges::find_if(runtime, [](const Frontend::Parameter& p) { return !p.receiver; });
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

        inline HoverBuilder::Context receiverContext(const Entry& entry, Frontend::ExprID receiver) {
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

        inline std::string success(Frontend::ExprID id) {
            auto type = written(id);
            if (!type.ends_with('?')) return {};
            type.pop_back();
            return type;
        }

        inline HoverBuilder::Context describe(const Entry& entry, std::optional<Frontend::ExprID> reference) {
            HoverBuilder::Context context;
            if (reference && !entry.typeAlias) {
                const auto found = narrowedMembers.find(reference->index);
                const auto* narrowed = found == narrowedMembers.end() ? nullptr : &found->second;
                if (!narrowed) context.relatedAlias = memberAlias(*reference);
                else if (narrowed->size() == 1) {
                    const auto& written = narrowed->front().written;
                    context.relatedAlias = hover.aliasApplication(written.file, written.node);
                }
                for (const auto* list : {entry.owner, entry.comptime}) {
                    if (!list) continue;
                    for (const auto& param : list->items) {
                        if (!param.name) continue;
                        const auto binding = param.name->at.source;
                        std::string value;
                        if (!narrowed || list == entry.comptime) value = substitution(*reference, entry, binding);
                        else {
                            const auto argument = [&](const BranchMembers::Type& type) {
                                if (!type.arguments) return typeArgument(type.file, type.node, binding);
                                const auto actual = BranchMembers::writtenArgument(declarations, type, binding);
                                if (!actual) return std::string{};
                                const auto render = [&](this const auto& render, const BranchMembers::Type& value) -> std::string {
                                    const auto at = source(session.index->files.at(value.file)->ast, value.node);
                                    if (!value.arguments) return declarations.text(at);
                                    return substituteType(at, [&](Frontend::SourceRange name) {
                                        const auto next = value.arguments->values.find({name.file, name.begin});
                                        return next == value.arguments->values.end() ? declarations.text(name) : render(next->second);
                                    });
                                };
                                return render(*actual);
                            };
                            value = argument(narrowed->front().definition);
                            if (!std::ranges::all_of(*narrowed, [&](const auto& owner) { return argument(owner.definition) == value; })) value.clear();
                        }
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
        inline std::optional<std::set<std::string>> dependencies(Frontend::ExprID id) {
            id = origin(id);
            const auto found = dependencyCache.find(id.index);
            if (found != dependencyCache.end()) return found->second;
            return dependencyCache.emplace(id.index, computeDependencies(id)).first->second;
        }

        inline std::optional<std::set<std::string>> computeDependencies(Frontend::ExprID id) {
            const auto& syntax = ast.exprs[id.index].syntax;
            if (const auto* binary = std::get_if<Frontend::BinaryExpr>(&syntax)) {
                auto left = dependencies(binary->left), right = dependencies(binary->right);
                if (!left || !right) return {};
                left->insert_range(*right);
                return left;
            }
            if (const auto* cast = std::get_if<Frontend::ConversionExpr>(&syntax)) {
                if (!Frontend::TypeTable::width(text(cast->target))) return {};
                return dependencies(cast->operand);
            }
            if (std::holds_alternative<Frontend::LiteralExpr>(syntax)) return std::set<std::string>{};
            if (!std::holds_alternative<Frontend::NameExpr>(syntax)) return {};
            const auto* entry = resolved[id.index];
            if (!entry || !entry->type) return {};
            const auto& tree = session.index->files.at(entry->name.file)->ast;
            const auto& type = tree.types[entry->type->index];
            if (const auto* use = declarations.primary(entry->name.file, *entry->type); use && use->target.kind == "comptime-parameter"
                && type.source == use->range) return std::set<std::string>{declarations.text(use->range)};
            if (Frontend::TypeTable::width(declarations.text(type.source))) return std::set<std::string>{};
            return {};
        }

        inline std::string declaredType(Frontend::ExprID reference, Frontend::SourceRange at) {
            // A member found only on a concrete instance cannot explain the source type.
            if (instanceMembers.contains(reference.index)) return {};
            const auto* entry = resolved[reference.index];
            if (!entry || (!entry->owner && !entry->comptime)) return declarations.text(at);
            return substituteType(at, [&](Frontend::SourceRange binding) { return substitution(reference, *entry, binding); },
                [&](Frontend::SourceRange binding) { return packSubstitution(reference, *entry, binding); });
        }

        inline std::string substituteType(Frontend::SourceRange at, auto bindingValue, auto packValue) {
            const auto& uses = parameters(at.file);
            std::string result;
            for (auto it = uses.lower_bound(at.begin); it != uses.end() && it->first < at.end; ++it) {
                const auto& use = *it->second;
                const bool pack = use.target.kind == "pack";
                auto value = pack ? packValue(*use.target.binding) : bindingValue(*use.target.binding);
                if (value.empty() || value == "auto") return {};
                const auto suffix = declarations.text({at.file, use.range.end, at.end});
                if (const auto tail = llvm::StringRef(suffix).ltrim(); !pack && !tail.empty() && std::string_view("*?![").contains(tail.front()))
                    value = suffixBase(std::move(value));
                result += declarations.text({at.file, at.begin, use.range.begin}) + value;
                at.begin = use.range.end;
            }
            return result + declarations.text(at);
        }

        inline std::string substituteType(Frontend::SourceRange at, auto bindingValue) {
            return substituteType(at, bindingValue, [&](Frontend::SourceRange binding) { return declarations.text(binding); });
        }

        inline bool slicing(const Frontend::IndexExpr& index) {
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

        inline std::string expandedAlias(Frontend::ExprID reference) {
            reference = origin(reference);
            if (const auto* post = mutableMarker(reference)) reference = origin(post->operand);
            const auto* entry = resolved[reference.index];
            if (!entry || !entry->type) return {};
            auto file = entry->name.file;
            Frontend::TypeID id = *entry->type;
            const auto& initialTree = session.index->files.at(file)->ast;
            if (const auto* qual = std::get_if<Frontend::QualifierType>(&initialTree.types[id.index].syntax);
                qual && session.names.text(qual->qualifier) == "!") {
                const auto* base = std::get_if<Frontend::TypeID>(&qual->type);
                if (!base) return {};
                id = *base;
            }
            std::set<Declarations::Site> seen;
            std::map<Declarations::Site, std::string> substitutions;
            auto render = [&](Frontend::SourceRange at) {
                if (seen.empty()) return declaredType(reference, at);
                return substituteType(at, [&](Frontend::SourceRange binding) -> std::string {
                    const auto found = substitutions.find({binding.file, binding.begin});
                    return found == substitutions.end() ? std::string{} : found->second;
                });
            };
            for (;;) {
                const auto& tree = session.index->files.at(file)->ast;
                while (const auto* group = std::get_if<Frontend::GroupType>(&tree.types[id.index].syntax)) id = group->type;
                const auto* use = declarations.primary(file, id);
                if (!use || !use->target.identity) break;
                const auto* ref = std::get_if<Frontend::DeclarationRef>(&*use->target.identity);
                if (!ref) break;
                const auto& node = session.index->files.at(ref->file)->ast.decls[ref->declaration.index];
                const auto* alias = std::get_if<Frontend::AliasDecl>(&node.syntax);
                if (!alias) break;
                if (seen.contains({ref->file, ref->declaration.index})) return {};
                const Frontend::ComptimeArgumentList* args = nullptr;
                const auto& syntax = tree.types[id.index].syntax;
                if (const auto* named = std::get_if<Frontend::NamedType>(&syntax); named && named->arguments) args = &*named->arguments;
                if (const auto* path = std::get_if<Frontend::PathType>(&syntax); path && path->segment.arguments) args = &*path->segment.arguments;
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

        inline const Frontend::PostfixExpr* mutableMarker(Frontend::ExprID id) const {
            const auto* post = std::get_if<Frontend::PostfixExpr>(&ast.exprs[ungroup(id).index].syntax);
            return post && session.names.text(post->operation) == "!" ? post : nullptr;
        }

        inline bool writtenPlace(Frontend::ExprID id) {
            id = ungroup(id);
            if (const auto* post = mutableMarker(id)) return writtenPlace(post->operand);
            const auto& syntax = ast.exprs[id.index].syntax;
            if (const auto* member = std::get_if<Frontend::MemberExpr>(&syntax))
                return resolved[id.index] && resolved[id.index]->kind == SymbolKind::Property
                    && (member->dereference || writtenPlace(member->operand));
            if (const auto* index = std::get_if<Frontend::IndexExpr>(&syntax)) {
                const auto base = ungroupType(written(index->operand));
                return !slicing(*index) && (base.ends_with('*') || base.ends_with("[]")
                    || (base.ends_with(']') && writtenPlace(index->operand)));
            }
            if (const auto* prefix = std::get_if<Frontend::PrefixExpr>(&syntax))
                return session.names.text(prefix->operation) == "*" && !prefixType(*prefix, operandType(prefix->operand)).empty();
            if (const auto* entry = resolved[id.index])
                return entry->kind == SymbolKind::Constant || entry->kind == SymbolKind::Mutable || entry->kind == SymbolKind::Self;
            return false;
        }

        inline std::string prefixType(const Frontend::PrefixExpr& prefix, const std::string& operand) {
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

        inline std::string written(Frontend::ExprID id, bool specialize = true) {
            id = specialize ? origin(id) : ungroup(id);
            const auto& syntax = ast.exprs[id.index].syntax;
            if (specialize && std::holds_alternative<Frontend::CallExpr>(syntax)) return operandType(id);
            if (const auto* unwrap = std::get_if<Frontend::UnwrapExpr>(&syntax); specialize && unwrap) return success(unwrap->operand);
            if (specialize) {
                if (const auto* post = mutableMarker(id)) return written(post->operand);
                if (const auto* prefix = std::get_if<Frontend::PrefixExpr>(&syntax)) {
                    const auto op = session.names.text(prefix->operation);
                    if (op == "*" || op == "&" || op == "+") return prefixType(*prefix, operandType(prefix->operand));
                }
            }
            if (const auto* index = std::get_if<Frontend::IndexExpr>(&syntax); specialize && index) {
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
            if (const auto* cast = std::get_if<Frontend::ConversionExpr>(&syntax)) {
                auto type = text(cast->target);
                return type == "auto" ? "" : type;
            }
            if (const auto* unwrap = std::get_if<Frontend::PostfixExpr>(&syntax); unwrap && session.names.text(unwrap->operation) == "??") {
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

        inline std::string context(Frontend::ExprID id) const {
            const auto found = expected.find(id.index);
            if (found == expected.end()) return {};
            auto type = text(found->second);
            if (type.ends_with('!')) type.pop_back();
            return type == "auto" ? "" : type;
        }

        inline bool independentType(Frontend::TypeID id) const {
            const auto& syntax = ast.types[id.index].syntax;
            if (const auto* builtin = std::get_if<Frontend::BuiltinType>(&syntax))
                return session.names.text(builtin->spelling) != "auto";
            if (const auto* group = std::get_if<Frontend::GroupType>(&syntax)) return independentType(group->type);
            const auto nested = [&](const Frontend::TypeOrExpr& value) {
                const auto* type = std::get_if<Frontend::TypeID>(&value);
                return type && independentType(*type);
            };
            if (const auto* qualifier = std::get_if<Frontend::QualifierType>(&syntax)) return nested(qualifier->type);
            if (const auto* slice = std::get_if<Frontend::SliceType>(&syntax)) return nested(slice->element);
            if (const auto* named = std::get_if<Frontend::NamedType>(&syntax); named && !named->arguments) {
                const auto* use = declarations.primary(ast.file, id);
                if (use && use->target.status == Frontend::NameStatus::Builtin && use->target.kind == "type")
                    return declarations.text(use->range) != "auto";
                const auto* entry = use && use->target.identity ? declarations.find(*use->target.identity) : nullptr;
                return entry && entry->topLevel && !entry->comptime
                    && (entry->kind == SymbolKind::Struct || entry->kind == SymbolKind::Enum || entry->kind == SymbolKind::Type);
            }
            return false;
        }

        // Use definition facts or a fixed source type, never agreement between instances.
        inline bool independentOperand(Frontend::ExprID id) const {
            id = origin(id);
            if (const auto* post = mutableMarker(id)) return independentOperand(post->operand);
            const auto* entry = resolved[id.index];
            if (entry && entry->receiverType) return independentType(*entry->receiverType);
            if (const auto* fact = definitionFacts[id.index]; fact && fact->type > Frontend::TypeTable::inferred)
                return independentDefinitionType(fact->type);
            const auto& syntax = ast.exprs[id.index].syntax;
            if (const auto* literal = std::get_if<Frontend::LiteralExpr>(&syntax))
                return literal->tokenKind == Frontend::TokenKind::Integer || literal->tokenKind == Frontend::TokenKind::Float;
            if (!std::holds_alternative<Frontend::NameExpr>(syntax)) return false;
            if (entry) return entry->name.file == ast.file && entry->type && independentType(*entry->type);
            const auto* use = declarations.primary(ast.file, id);
            return use && use->target.status == Frontend::NameStatus::Builtin && use->target.kind == "literal";
        }

        inline bool independentDefinitionType(ID id) const {
            const auto& types = session.genericDefinitions->types.table;
            const auto concrete = [&](this const auto& concrete, ID type) -> bool {
                using Form = Frontend::TypeForm;
                if (type <= Frontend::TypeTable::inferred || types.abbreviated(type)) return false;
                const auto& shape = types[type];
                if (shape.form == Form::Parameter || shape.form == Form::ValueParameter || shape.form == Form::TraitSelf
                    || shape.form == Form::DependentType || shape.form == Form::ValueExpression || shape.form == Form::PackElement
                    || shape.lengthParameter || shape.dependentExpression || (shape.form == Form::Array && !shape.length)) return false;
                return std::ranges::all_of(shape.parts, concrete) && std::ranges::all_of(shape.captures, concrete)
                    && std::ranges::all_of(shape.elements.runs, [&](const auto& run) { return concrete(run.second); });
            };
            return concrete(id);
        }

        inline std::string sourceOperandType(Frontend::ExprID id) {
            id = origin(id);
            if (sourceOperandTypes.empty()) return computeSourceOperandType(id);
            auto& cached = sourceOperandTypes[id.index];
            if (!cached) {
                cached.emplace();
                *cached = computeSourceOperandType(id);
            }
            return *cached;
        }

        inline std::string computeSourceOperandType(Frontend::ExprID id) {
            const auto& syntax = ast.exprs[id.index].syntax;
            if (const auto* post = mutableMarker(id)) return sourceOperandType(post->operand);
            if (const auto* entry = resolved[id.index]; entry && entry->kind == SymbolKind::Self && independentOperand(id)) {
                if (entry->receiverType) return text(*entry->receiverType);
                if (const auto* fact = definitionFacts[id.index]) {
                    const auto& types = session.genericDefinitions->types.table;
                    return hover.spelling(types.valueType(fact->type), types, false);
                }
            }
            if (const auto* prefix = std::get_if<Frontend::PrefixExpr>(&syntax)) {
                auto type = prefixType(*prefix, sourceOperandType(prefix->operand));
                if (!type.empty()) return type;
            }
            if (const auto* binary = std::get_if<Frontend::BinaryExpr>(&syntax)) {
                const auto op = session.names.text(binary->operation);
                if (op == "&&" || op == "||") return "bool";
                auto type = sourceOperandType(binary->left);
                if (type.empty() || type != sourceOperandType(binary->right)) return {};
                return Frontend::TypeTable::width(type) ? type : std::string{};
            }
            if (const auto* leaf = std::get_if<Frontend::LiteralExpr>(&syntax); leaf && leaf->tokenKind == Frontend::TokenKind::Keyword) {
                const auto word = session.names.text(leaf->spelling);
                if (word == "true" || word == "false") return "bool";
                if (word == "void") return "void";
            }
            if (const auto* path = std::get_if<Frontend::PathExpr>(&syntax); path && path->segment.name) {
                const auto name = session.names.text(path->segment.name->symbol);
                const auto base = std::visit([&](auto part) -> const Frontend::PathSegment* {
                    if constexpr (std::is_same_v<decltype(part), Frontend::TypeID>) {
                        const auto* scope = std::get_if<Frontend::PathType>(&ast.types[part.index].syntax);
                        return scope ? &scope->segment : nullptr;
                    }
                    else {
                        const auto* scope = std::get_if<Frontend::PathExpr>(&ast.exprs[part.index].syntax);
                        return scope ? &scope->segment : nullptr;
                    }
                }, path->base);
                if (base && base->name && session.names.text(base->name->symbol) == "type") {
                    if (name == "size" || name == "align" || name == "len") return "usize";
                    if (name == "is_array" || name == "is_compound") return "bool";
                }
            }
            if (const auto* branch = std::get_if<Frontend::IfExpr>(&syntax)) {
                const auto* first = std::get_if<Frontend::ExprID>(&branch->thenBranch);
                const auto* second = std::get_if<Frontend::ExprID>(&branch->otherwise);
                if (first && second) {
                    auto type = sourceOperandType(*first);
                    if (!type.empty() && type == sourceOperandType(*second)) return type;
                }
                return {};
            }
            return operandType(id);
        }

        inline std::string operandType(Frontend::ExprID id) {
            id = origin(id);
            const auto& syntax = ast.exprs[id.index].syntax;
            if (std::holds_alternative<Frontend::ComparisonExpr>(syntax)) return "bool";
            if (const auto* range = std::get_if<Frontend::RangeExpr>(&syntax); range && range->first && range->last) {
                const auto a = operandType(*range->first), b = operandType(*range->last);
                if (!a.empty() && a == b) return a + (range->inclusive ? "..=" : "..") + b;
            }
            if (const auto* call = std::get_if<Frontend::CallExpr>(&syntax)) {
                const auto callee = ungroup(call->callee);
                const auto* entry = resolved[callee.index];
                if (entry && entry->result)
                    return declaredType(callee, session.index->files.at(entry->name.file)->ast.types[entry->result->index].source);
                const auto* member = std::get_if<Frontend::MemberExpr>(&ast.exprs[callee.index].syntax);
                if (!entry && member && member->member.name) {
                    const auto name = session.names.text(member->member.name->symbol);
                    const auto base = written(member->operand);
                    if (base.ends_with("[]") && name == "len") return "usize";
                    if (base.ends_with("[]") && name == "ptr") return base.substr(0, base.size() - 2) + "*";
                }
                return {};
            }
            if (const auto* leaf = std::get_if<Frontend::LiteralExpr>(&syntax); leaf && (leaf->tokenKind == Frontend::TokenKind::Integer || leaf->tokenKind == Frontend::TokenKind::Float))
                return std::string(Frontend::NumericLiteral(session.names.text(leaf->spelling), leaf->tokenKind == Frontend::TokenKind::Float).suffix);
            return written(id);
        }

        // Preserve symbolic context even when concrete instances exist.
        // Pointer offsets and overloaded operators can have a different type.
        inline void literalHints(Frontend::ExprID id, Frontend::LiteralEvaluator& evaluator) {
            const auto& syntax = ast.exprs[id.index].syntax;
            auto hint = [&](Frontend::ExprID value, std::string type) {
                if (type.ends_with('!')) type.pop_back();
                if (type.empty() || type == "auto") return;
                if (evaluator.matches(value) || std::holds_alternative<Frontend::InitializerExpr>(ast.exprs[value.index].syntax) || std::holds_alternative<Frontend::LiteralExpr>(ast.exprs[value.index].syntax))
                    literalContexts.try_emplace(value.index, std::move(type));
            };
            auto other = [&](Frontend::ExprID value, Frontend::ExprID source, bool shift = false) {
                if (!evaluator.matches(value)) return;
                auto type = operandType(source);
                if (!Frontend::TypeTable::width(type)) return;
                if (shift && type.front() == 'i') type.front() = 'u';
                hint(value, std::move(type));
            };
            if (const auto* call = std::get_if<Frontend::CallExpr>(&syntax)) {
                const auto callee = ungroup(call->callee);
                const auto* entry = resolved[callee.index];
                if (!entry || !entry->runtime) return;
                const auto& params = entry->runtime->items;
                const auto& tree = session.index->files.at(entry->name.file)->ast;
                auto next = params.begin();
                if (next != params.end() && next->receiver && std::holds_alternative<Frontend::MemberExpr>(ast.exprs[callee.index].syntax)) ++next;
                for (const auto& arg : call->arguments.items) {
                    auto param = next;
                    if (arg.name)
                        param = std::ranges::find_if(params, [&](const Frontend::Parameter& p) { return p.name && p.name->symbol == arg.name->symbol; });
                    else if (next != params.end()) ++next;
                    if (arg.expansion || param == params.end() || param->pack) break;
                    if (arg.value && param->type)
                        hint(*arg.value, declaredType(callee, tree.types[param->type->index].source));
                }
            }
            else if (const auto* match = std::get_if<Frontend::MatchExpr>(&syntax)) {
                const auto type = operandType(match->scrutinee);
                for (const auto& arm : match->body.arms) {
                    for (auto pattern : arm.patterns) {
                        const auto* operand = std::get_if<Frontend::OperandPattern>(&ast.patterns[pattern.index].syntax);
                        if (!operand) continue;
                        const auto* range = std::get_if<Frontend::RangeExpr>(&ast.exprs[ungroup(operand->expression).index].syntax);
                        if (!range) continue;
                        if (range->first) hint(*range->first, type);
                        if (range->last) hint(*range->last, type);
                    }
                }
            }
            else if (const auto* cmp = std::get_if<Frontend::ComparisonExpr>(&syntax)) {
                const auto* left = std::get_if<Frontend::ExprID>(&cmp->left);
                const auto* right = std::get_if<Frontend::ExprID>(&cmp->right);
                if (left && right) {
                    other(*left, *right);
                    other(*right, *left);
                }
            }
            else if (const auto* op = std::get_if<Frontend::BinaryExpr>(&syntax)) {
                const auto name = session.names.text(op->operation);
                const bool shift = name == "<<" || name == ">>";
                if (!shift) other(op->left, op->right);
                other(op->right, op->left, shift);
                if ((name == "+" || name == "-") && written(op->left).ends_with('*') && evaluator.matches(op->right))
                    naturalLiterals.try_emplace(ungroup(op->right).index);
            }
            else if (const auto* op = std::get_if<Frontend::AssignmentExpr>(&syntax)) other(op->right, op->left);
            else if (const auto* index = std::get_if<Frontend::IndexExpr>(&syntax)) {
                const auto type = written(index->operand);
                if (!type.ends_with(']')) return;
                const auto key = ungroup(index->index);
                if (const auto* range = std::get_if<Frontend::RangeExpr>(&ast.exprs[key.index].syntax)) {
                    if (range->first) hint(*range->first, "usize");
                    if (range->last) hint(*range->last, "usize");
                }
                else hint(index->index, "usize");
            }
            else if (const auto* range = std::get_if<Frontend::RangeExpr>(&syntax)) {
                if (auto it = expected.find(id.index); it != expected.end()) {
                    if (const auto* type = std::get_if<Frontend::RangeType>(&ast.types[it->second.index].syntax)) {
                        if (range->first) hint(*range->first, text(type->first));
                        if (range->last) hint(*range->last, text(type->last));
                    }
                }
                if (range->first && range->last) {
                    other(*range->first, *range->last);
                    other(*range->last, *range->first);
                }
            }
            else if (const auto* init = std::get_if<Frontend::InitializerExpr>(&syntax)) {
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
    };
} // namespace AOO::LSP