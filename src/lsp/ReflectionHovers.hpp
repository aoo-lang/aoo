#pragma once

#include <span>

#include "ExpressionHovers.hpp"

namespace AOO::LSP {
    struct ReflectionHovers {
        using ID = Frontend::SemanticTypeID;
        using Instance = ExpressionHovers::Instance;
        using Fact = Frontend::ReflectionFact;
        using Range = Frontend::SourceRange;
        using Operand = Frontend::TypeOrExpr;
        using Form = Frontend::TypeForm;

        const ExpressionHovers& expressions;
        const HoverBuilder& hover = expressions.hover;
        const Declarations& declarations = hover.declarations;
        const Boot::AnalysisSession& session = hover.session;
        const Frontend::AST& ast = expressions.ast;
        const Frontend::TypeTable& table = session.types.table;
        mutable std::map<Frontend::FileID, std::multimap<std::size_t, const Frontend::NameUse*>> usesByOffset;

        struct Path {
            Operand node;
            Operand base;
            Range range;
        };

        inline std::optional<Path> path(Operand operand, Range name) const {
            return std::visit([&](auto id) -> std::optional<Path> {
                const auto match = [&](const auto& node, const auto* path) -> std::optional<Path> {
                    if (!path || !path->segment.name || path->segment.name->at.source != name) return {};
                    return Path{operand, path->base, {name.file, node.source.begin, name.end}};
                };
                if constexpr (std::is_same_v<decltype(id), Frontend::ExprID>) {
                    const auto& node = ast.exprs[id.index];
                    return match(node, std::get_if<Frontend::PathExpr>(&node.syntax));
                } else {
                    const auto& node = ast.types[id.index];
                    return match(node, std::get_if<Frontend::PathType>(&node.syntax));
                }
            }, operand);
        }

        inline std::optional<Path> path(const Frontend::NameUse& use) const {
            if (const auto* id = std::get_if<Frontend::ExprID>(&use.node)) return path(*id, use.range);
            if (const auto* id = std::get_if<Frontend::TypeID>(&use.node)) return path(*id, use.range);
            return {};
        }

        inline std::optional<Operand> subjectOf(Operand operand) const {
            if (const auto* expr = std::get_if<Frontend::ExprID>(&operand)) {
                const auto& node = ast.exprs[expr->index].syntax;
                if (const auto* index = std::get_if<Frontend::IndexExpr>(&node)) return subjectOf(index->operand);
                if (const auto* group = std::get_if<Frontend::GroupExpr>(&node)) return subjectOf(group->expression);
                if (const auto* wrapped = std::get_if<Frontend::TypeOperandExpr>(&node)) return subjectOf(wrapped->type);
            } else {
                const auto& node = ast.types[std::get<Frontend::TypeID>(operand).index].syntax;
                if (const auto* array = std::get_if<Frontend::ArrayType>(&node); array && array->length) return subjectOf(array->element);
                if (const auto* group = std::get_if<Frontend::GroupType>(&node)) return subjectOf(group->type);
            }
            const auto* prior = declarations.primary(ast.file, operand);
            if (!prior) return {};
            const auto outer = path(operand, prior->range);
            if (!outer) return {};
            if (prior->target.kind == "reflection-namespace" || prior->target.kind == "variant") return outer->base;
            if (prior->target.kind == "reflection-pack") return subjectOf(outer->base);
            return {};
        }

        inline static std::string pack(std::span<const std::string> items, std::size_t length) {
            std::string text = "(pack";
            for (const auto& item : items) {
                if (item.empty()) return {};
                text += text == "(pack" ? " " : ", ";
                text += item;
            }
            if (items.size() < length) text += ", ... " + std::to_string(length - items.size()) + " more";
            return text + ')';
        }

        inline std::string value(ID id) const {
            if (!hover.complete(id) || table.displaySize(id) > hoverDisplayLimits.instanceCharacters) return {};
            return table[id].form == Form::ValueArgument ? table.spelling(id, true) : hover.spelling(id);
        }

        inline std::string stringValue(ID id) const {
            const auto& literal = table[id];
            if (literal.form != Form::ValueArgument || literal.elements.size() > hoverDisplayLimits.instanceCharacters) return {};
            std::string text = "\"";
            for (const auto& [end, element] : literal.elements.runs) {
                const auto bits = table[element].bits;
                if (!bits || *bits > 255) return {};
            }
            for (std::uint64_t i = 0; i < literal.elements.size(); ++i) {
                const auto c = *table[literal.elements.at(i)].bits;
                switch (c) {
                    case '\\': text += "\\\\"; break;
                    case '"': text += "\\\""; break;
                    case '\n': text += "\\n"; break;
                    case '\r': text += "\\r"; break;
                    case '\t': text += "\\t"; break;
                    default:
                        if (c < 32 || c == 127) {
                            constexpr std::string_view hex = "0123456789abcdef";
                            text += "\\x";
                            text += hex[c / 16];
                            text += hex[c % 16];
                        } else text += static_cast<char>(c);
                }
            }
            return text + '"';
        }

        inline std::string packValue(const Fact& fact) const {
            if (!fact.length || !hover.complete(fact.owner)) return {};
            const auto length = *fact.length;
            const auto limit = std::min(length, hoverDisplayLimits.packElements);
            const auto& shape = table[fact.owner];
            std::vector<std::string> items;
            if (fact.item == "args") {
                for (auto arg : shape.parts) {
                    if (items.size() == limit) break;
                    const auto& element = table[arg];
                    if (element.form == Form::Pack) {
                        for (auto part : element.parts | std::views::take(limit - items.size())) items.push_back(value(part));
                    } else items.push_back(value(arg));
                }
            } else if (fact.item == "params" || fact.item == "captures") {
                const auto& callable = shape.form == Form::Nullable ? table[shape.parts.front()] : shape;
                for (std::size_t i = 0; i < limit; ++i) {
                    if (fact.item == "captures") items.push_back(hover.spelling(callable.captures.at(i)));
                    else {
                        auto part = hover.spelling(callable.parts.at(i + 1));
                        if (!part.empty() && i < callable.transfers.size() && callable.transfers[i]) part.insert(0, "~");
                        items.push_back(std::move(part));
                    }
                }
            } else if (fact.item == "fields" && (shape.form == Form::Range || shape.form == Form::InclusiveRange)) {
                const auto owner = hover.spelling(fact.owner);
                items = {owner + ":start", owner + ":end"};
            } else if (shape.declaration) {
                const auto found = session.index->members.find(*shape.declaration);
                if (found == session.index->members.end()) return {};
                const auto& members = fact.item == "fields" ? session.types.fieldsOf(fact.owner, found->second.fields) : found->second.variants;
                const auto owner = hover.spelling(fact.owner);
                for (std::size_t i = 0; i < std::min(limit, members.size()); ++i) {
                    const auto ref = members[i];
                    const auto* entry = declarations.find(ref, fact.item == "variants");
                    if (entry && !ref.fieldElement) items.push_back(owner + ":" + declarations.text(entry->name));
                    else items.push_back(owner + "[" + std::to_string(i) + "]");
                }
            }
            return items.size() == limit ? pack(items, length) : std::string{};
        }

        inline std::string argumentHandle(const Fact& fact) const {
            if (!fact.selection || !fact.selection->argument) return {};
            const auto& owner = table[fact.owner];
            if (!owner.declaration) return {};
            const auto [file, decl] = *owner.declaration;
            const auto* entry = declarations.find(Frontend::DeclarationRef{file, Frontend::DeclID{decl}});
            if (!entry || !entry->comptime) return {};
            auto offset = fact.selection->ordinal;
            for (std::size_t i = 0; i < std::min(owner.parts.size(), entry->comptime->items.size()); ++i) {
                const auto& arg = table[owner.parts[i]];
                const auto count = arg.form == Form::Pack ? arg.parts.size() : 1;
                if (offset >= count) { offset -= count; continue; }
                const auto& param = entry->comptime->items[i];
                if (!param.name) return {};
                const auto* binding = declarations.find(param.name->at.source);
                const auto shown = value(*fact.selection->argument);
                if (!binding || shown.empty()) return {};
                auto name = declarations.text(binding->name);
                if (param.pack) name += "[" + std::to_string(offset) + "]";
                return binding->signature + "\n" + name + " = " + shown;
            }
            return {};
        }

        inline ID boundSubject(Operand operand, Instance instance) const {
            if (const auto* expr = std::get_if<Frontend::ExprID>(&operand)) {
                if (const auto found = instance->expressions.find(expr->index); found != instance->expressions.end()
                    && hover.complete(found->second.type)) return table.valueType(found->second.type);
            }
            const auto* use = declarations.primary(ast.file, operand);
            if (!use || !use->target.binding) return Frontend::TypeTable::deferred;
            const auto site = *use->target.binding;
            for (const auto& binding : instance->declarations)
                if (binding.site == site) return table.valueType(binding.type);
            const auto in = [&](const Declarations::Entry* entry, const std::vector<ID>& args) {
                if (entry && entry->comptime && args.size() >= entry->comptime->items.size()) {
                    const auto& params = entry->comptime->items;
                    for (std::size_t i = 0; i < params.size(); ++i)
                        if (params[i].name && params[i].name->at.source == site) return args[args.size() - params.size() + i];
                }
                return Frontend::TypeTable::deferred;
            };
            const auto local = in(declarations.find(Frontend::DeclarationRef{instance->source.file, instance->declaration}), instance->arguments);
            if (local != Frontend::TypeTable::deferred || !instance->owner) return local;
            const auto& owner = table[*instance->owner];
            if (!owner.declaration) return local;
            const auto [file, decl] = *owner.declaration;
            return in(declarations.find(Frontend::DeclarationRef{file, Frontend::DeclID{decl}}), owner.parts);
        }

        inline std::optional<std::size_t> parameterPackLength(Operand operand, const Frontend::NameUse& use, Instance instance) const {
            const auto& argument = table[boundSubject(operand, instance)];
            if (argument.form == Form::Pack) return argument.parts.size();
            const auto* entry = declarations.find(Frontend::DeclarationRef{instance->source.file, instance->declaration});
            if (!entry || !entry->runtime || !use.target.binding) return {};
            const auto& params = entry->runtime->items;
            const auto param = std::ranges::find_if(params, [&](const auto& item) {
                return item.pack && item.name && item.name->at.source == *use.target.binding;
            });
            if (param == params.end() || instance->parameterSlots.size() + 1 != table[instance->signature].parts.size()) return {};
            return static_cast<std::size_t>(std::ranges::count(instance->parameterSlots, static_cast<std::size_t>(param - params.begin())));
        }

        inline bool matches(const Fact& fact, const Frontend::TypedExpression& checked) const {
            if (fact.value && fact.value == checked.constantValue) return true;
            if (!fact.value) return false;
            const auto& constant = table[*fact.value];
            if (checked.constantBits && checked.type == fact.type && checked.constantBits == constant.bits) return true;
            if (!checked.stringUnits || checked.stringUnits->size() != constant.elements.size()) return false;
            for (std::size_t i = 0; i < checked.stringUnits->size(); ++i)
                if (table[constant.elements.at(i)].bits != (*checked.stringUnits)[i]) return false;
            return true;
        }

        inline Range source(Frontend::FileID file, Operand operand) const {
            const auto& tree = session.index->files.at(file)->ast;
            if (const auto* expr = std::get_if<Frontend::ExprID>(&operand)) return tree.exprs[expr->index].source;
            return tree.types[std::get<Frontend::TypeID>(operand).index].source;
        }

        inline bool dependentPath(Range range, std::set<Range>& visited, const std::set<Range>& aliasParameters = {}) const {
            if (!visited.insert(range).second) return false;
            auto [file, fresh] = usesByOffset.try_emplace(range.file);
            const auto& names = session.resolved.at(range.file);
            if (fresh) for (const auto& name : names.uses)
                file->second.emplace(name.range.begin, &name);
            const auto& uses = file->second;
            for (auto it = uses.lower_bound(range.begin); it != uses.end() && it->first < range.end; ++it) {
                const auto& target = it->second->target;
                if (target.binding) {
                    const auto binding = *target.binding;
                    if (target.kind == "comptime-parameter" || target.kind == "pack") {
                        if (!aliasParameters.contains(binding)) return true;
                        continue;
                    }
                    if (const auto bound = session.resolved.find(binding.file); bound != session.resolved.end()) {
                        const auto& bindings = bound->second.reflectionBindings;
                        if (const auto handle = bindings.find(binding.begin); handle != bindings.end()) {
                            if (dependentPath(handle->second.pack, visited, aliasParameters)) return true;
                            continue;
                        }
                    }
                    if (const auto* entry = declarations.find(target); entry && entry->type) {
                        if (dependentPath(source(entry->name.file, *entry->type), visited, aliasParameters)) return true;
                        if (entry->inferred && entry->name.file == ast.file)
                            if (const auto initializer = expressions.initializers.find(entry->name.begin);
                                initializer != expressions.initializers.end() && dependentPath(source(ast.file, initializer->second), visited, aliasParameters))
                                return true;
                    }
                }
                if (!target.identity) continue;
                const auto* ref = std::get_if<Frontend::DeclarationRef>(&*target.identity);
                if (!ref) continue;
                const auto& tree = session.index->files.at(ref->file)->ast;
                if (const auto* alias = std::get_if<Frontend::AliasDecl>(&tree.decls[ref->declaration.index].syntax)) {
                    auto formal = aliasParameters;
                    if (alias->parameters) for (const auto& param : alias->parameters->items)
                        if (param.name) formal.insert(param.name->at.source);
                    if (dependentPath(source(ref->file, alias->target), visited, formal)) return true;
                }
            }
            return false;
        }

        inline bool symbolicOwner(Range at) const {
            if (!session.genericDefinitions) return false;
            const auto& definitions = session.genericDefinitions->types;
            const auto file = definitions.reflections.find(at.file);
            if (file == definitions.reflections.end()) return false;
            const auto found = file->second.find(at);
            return found != file->second.end() && std::ranges::any_of(found->second, [&](const Fact& fact) {
                return fact.owner.index > Frontend::TypeTable::inferred.index && !hover.complete(fact.owner, definitions.table);
            });
        }

        inline std::string declarationType(std::span<const Fact> facts, std::string_view base,
                                           std::string_view owner, const Frontend::HandleItem* handle, bool dependent) const {
            const auto& fact = facts.front();
            using enum Frontend::ReflectionKind;
            if (fact.kind == Pack) return "auto...";
            if (fact.kind == Type) return "type";
            if (fact.kind == Trait) return "trait";
            const auto* item = fact.space ? Frontend::reflectionItem(*fact.space, fact.item) : nullptr;
            const auto produces = item ? item->produces : handle ? handle->produces : std::string_view{"usize"};
            if (fact.kind != Function && fact.item != "tag" && fact.item != "default_value" && fact.item != "value")
                return std::string(produces);
            auto common = Frontend::TypeTable::deferred;
            for (const auto& choice : facts) {
                if (dependent) break;
                auto type = choice.type;
                if (choice.kind == Function && type.index > Frontend::TypeTable::inferred.index && !table[type].parts.empty())
                    type = table[type].parts.front();
                if (!hover.complete(type)) continue;
                if (common != Frontend::TypeTable::deferred && common != type) { common = Frontend::TypeTable::deferred; break; }
                common = type;
            }
            if (const auto type = hover.spelling(common); !type.empty()) return type;
            if (fact.item == "default_value" && !base.empty()) return std::string(base) + ":Type";
            if (fact.item == "tag_of" || fact.item == "tag") return owner.empty() ? "auto" : std::string(owner) + ":enum:TagType";
            return "auto";
        }

        inline std::string item(Range at, std::string written, std::string base, std::string owner, std::span<const Fact> facts,
                                const Path* path, const Frontend::HandleItem* handle) const {
            const auto& fact = facts.front();
            std::set<Range> visited;
            const bool dependent = path && (dependentPath(path->range, visited) || symbolicOwner(at));
            const auto type = declarationType(facts, base, owner, handle, dependent);
            auto code = type + " " + written;
            using enum Frontend::ReflectionKind;
            if (fact.kind == Function) return code + "(" + (owner.empty() ? std::string("auto") : owner) + " value)";
            std::vector<std::string> values;
            for (const auto& choice : facts) {
                if (fact.kind == Pack) values.push_back(packValue(choice));
                else if (fact.kind == Type || fact.kind == Trait) values.push_back(hover.spelling(choice.type));
                else if (choice.value) values.push_back(choice.item == "name" || choice.item == "module"
                    ? stringValue(*choice.value) : value(*choice.value));
                else values.emplace_back();
            }
            const auto first = std::ranges::find_if(values, [](const auto& value) { return !value.empty(); });
            if (first == values.end()) return code;
            if (!dependent && std::ranges::all_of(values, [&](const auto& value) { return value == *first; }))
                return (fact.kind == Pack ? std::string{} : code + "\n") + written + " = " + *first;
            if (!dependent || !path) return code;
            const auto source = subjectOf(path->base);
            const auto* expr = std::get_if<Frontend::ExprID>(&path->node);
            HoverBuilder::Results rows;
            for (const auto& instance : session.types.instances) {
                if (!instance.contains(path->range)) continue;
                if (std::ranges::any_of(instance.checkedBranches, [&](const auto& branch) {
                    return !branch.second && branch.first.first <= at.begin && at.end <= branch.first.second;
                })) continue;
                const auto bound = source ? boundSubject(*source, &instance) : Frontend::TypeTable::deferred;
                std::string_view selected;
                const auto accept = [&](const Frontend::TypedExpression* evaluated) {
                    bool found = false;
                    for (std::size_t i = 0; i < facts.size(); ++i) {
                        if (evaluated ? !matches(facts[i], *evaluated) : !hover.complete(bound) || facts[i].owner != bound) continue;
                        if (values[i].empty() || (!selected.empty() && selected != values[i])) return false;
                        selected = values[i];
                        found = true;
                    }
                    return found;
                };
                bool evaluated = false;
                bool consistent = true;
                if (expr && fact.kind == Value) {
                    for (const auto& [caller, checked] : expressions.instances[expr->index]) if (caller == &instance) {
                        consistent &= accept(checked);
                        evaluated = true;
                    }
                }
                // A reflection pack's length is fixed by its owner even if
                // a declaration condition leaves no checked operand.
                if (!evaluated) consistent = (fact.kind != Value || fact.item == "len") && accept(nullptr);
                if (consistent && !selected.empty()) rows.add(written, std::string(selected), &instance);
            }
            if (auto details = hover.format(rows); !details.empty()) code += "\n" + details;
            return code;
        }
    };
} // namespace AOO::LSP