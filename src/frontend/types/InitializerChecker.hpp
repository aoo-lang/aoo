#pragma once

#include "OperandChecker.hpp"

namespace AOO::Frontend {
    template<typename Derived>
    struct InitializerChecker : OperandChecker<TypeChecker> {
        using OperandChecker<TypeChecker>::OperandChecker;

    protected:
        inline Derived& checker() { return static_cast<Derived&>(*this); }

        // Holes and reflection items can be valid before their value or layout is available.
        inline bool pendingConstant(FileID file, ExprID id) {
            id = ungroup(file, id);
            const auto& syntax = ast(file).exprs[id.index].syntax;
            const auto* name = use(file, id);
            const auto& checked = record(file, id);
            if (validatingDefault() && std::holds_alternative<TraitQueryExpr>(syntax)) return true;
            if (checked.layoutType || checked.builtin == "comptime-value" || (name && name->target.kind == "reflection")) return true;
            const auto pendingOperands = [&](ExprID left, ExprID right) {
                bool pending = false;
                for (auto operand : {left, right}) {
                    const auto value = knownValue(file, operand, deferred);
                    if (value != deferred) {
                        if (needsRelocation(value)) return false;
                    } else {
                        if (!pendingConstant(file, operand)) return false;
                        pending = true;
                    }
                }
                return pending;
            };
            if (checked.selectedBranch) return pendingConstant(file, *checked.selectedBranch);
            if (const auto* op = std::get_if<BinaryExpr>(&syntax))
                return !checked.target && pendingOperands(op->left, op->right);
            if (const auto* op = std::get_if<PrefixExpr>(&syntax)) {
                const auto word = interner.text(op->operation);
                return (word == "+" || word == "-" || word == "!" || word == "~") && !checked.target && pendingConstant(file, op->operand);
            }
            if (const auto* cast = std::get_if<ConversionExpr>(&syntax)) return pendingConstant(file, cast->operand);
            if (name && name->target.kind == "variant" && checked.type == deferred)
                if (const auto* ref = identity(name)) return !variantItem(*ref).payload;
            if (const auto* init = std::get_if<InitializerExpr>(&syntax)) return init->hole.has_value();
            if (const auto* make = std::get_if<ConstructionExpr>(&syntax)) return pendingConstant(file, make->initializer);
            if (const auto* compare = std::get_if<ComparisonExpr>(&syntax)) {
                const auto denotesType = [&](TypeOrExpr operand) {
                    auto expr = std::get_if<ExprID>(&operand);
                    return !expr || namesType(file, *expr);
                };
                if (denotesType(compare->left) && denotesType(compare->right)) return true;
                const auto* left = std::get_if<ExprID>(&compare->left);
                const auto* right = std::get_if<ExprID>(&compare->right);
                return left && right && !checked.target && !checked.equalityOperator && pendingOperands(*left, *right);
            }
            if (const auto* call = std::get_if<CallExpr>(&syntax)) {
                const auto target = ungroup(file, call->callee);
                const auto ready = [&](ExprID arg) {
                    return knownValue(file, arg, deferred) != deferred || pendingConstant(file, arg);
                };
                if (checked.builtin == "toBits")
                    if (const auto* member = std::get_if<MemberExpr>(&ast(file).exprs[target.index].syntax))
                        return !member->dereference && ready(member->operand);
                if (checked.builtin == "fromBits" || checked.builtin == "toBits")
                    return checked.arguments && checked.arguments->size() == 1 && ready(checked.arguments->front().value);
                const auto* callee = use(file, target);
                if (!callee || callee->target.kind != "reflection" || !callee->name || interner.text(*callee->name) != "tag_of") return false;
                if (!checked.arguments) return std::ranges::all_of(call->arguments.items,
                    [&](const auto& arg) { return arg.value && ready(*arg.value); });
                return std::ranges::all_of(*checked.arguments, [&](const auto& arg) {
                    return inExpansion(ExpansionFrame{arg.expansion}, [&] { return ready(arg.value); });
                });
            }
            return false;
        }

        // Diagnose unconditional runtime inputs even when a constant is never instantiated.
        inline bool runtimeInput(FileID file, ExprID id) {
            id = ungroup(file, id);
            const auto& syntax = ast(file).exprs[id.index].syntax;
            if (const auto* call = std::get_if<CallExpr>(&syntax)) {
                const auto target = ungroup(file, call->callee);
                const auto& checked = record(file, id);
                if (checked.builtin == "toBits")
                    if (const auto* member = std::get_if<MemberExpr>(&ast(file).exprs[target.index].syntax))
                        return member->dereference || runtimeInput(file, member->operand);
                if (checked.builtin == "fromBits" || checked.builtin == "toBits")
                    return std::ranges::any_of(call->arguments.items, [&](const auto& arg) { return arg.value && runtimeInput(file, *arg.value); });
                const auto* callee = use(file, target);
                return callee
                    && (
                        callee->target.kind == "FunctionDecl"
                        || callee->target.kind == "method"
                        || callee->target.kind == "variable"
                        || callee->target.kind == "parameter"
                    );
            }
            if (const auto* op = std::get_if<BinaryExpr>(&syntax)) return runtimeInput(file, op->left) || runtimeInput(file, op->right);
            if (const auto* op = std::get_if<ComparisonExpr>(&syntax)) {
                const auto runtime = [&](TypeOrExpr operand) {
                    const auto* e = std::get_if<ExprID>(&operand);
                    return e && runtimeInput(file, *e);
                };
                return runtime(op->left) || runtime(op->right);
            }
            if (const auto* branch = std::get_if<IfExpr>(&syntax)) {
                if (runtimeInput(file, branch->head.condition)) return true;
                const auto* yes = std::get_if<ExprID>(&branch->thenBranch);
                const auto* no = std::get_if<ExprID>(&branch->otherwise);
                if (!yes || !no) return true;
                const auto* test = use(file, ungroup(file, branch->head.condition));
                if (test && test->target.kind == "literal" && test->name)
                    return runtimeInput(file, interner.text(*test->name) == "true" ? *yes : *no);
                return runtimeInput(file, *yes) && runtimeInput(file, *no);
            }
            if (const auto* lambda = std::get_if<LambdaExpr>(&syntax)) return !lambda->captures.items.empty();
            if (const auto* cast = std::get_if<ConversionExpr>(&syntax)) return runtimeInput(file, cast->operand);
            if (const auto* op = std::get_if<PrefixExpr>(&syntax))
                return interner.text(op->operation) == "*" || interner.text(op->operation) == "&" || runtimeInput(file, op->operand);
            if (const auto* member = std::get_if<MemberExpr>(&syntax)) return member->dereference || runtimeInput(file, member->operand);
            if (const auto* item = std::get_if<IndexExpr>(&syntax)) return runtimeInput(file, item->operand) || runtimeInput(file, item->index);
            if (const auto* make = std::get_if<ConstructionExpr>(&syntax)) return runtimeInput(file, make->initializer);
            if (const auto* init = std::get_if<InitializerExpr>(&syntax))
                return std::ranges::any_of(init->items, [&](const auto& item) { return item.value && runtimeInput(file, *item.value); });
            const auto* name = use(file, id);
            if (!name) return false;
            if (const auto* ref = identity(name)) {
                if (const auto* vars = std::get_if<VariableDecl>(&ast(ref->file).decls[ref->declaration.index].syntax)) {
                    if (vars->declarators[ref->declarator].comptimeParameters) return false;
                    return index.cImports.external(*ref)
                        || result.table[declarationType(*ref)].form == TypeForm::Mutable
                        || (name->target.binding && addressExposed({ref->file, name->target.binding->begin}));
                }
            }
            if (name->target.kind == "variable" && name->target.status == NameStatus::Local) return bindingValue(*name) == deferred;
            return name->target.kind == "parameter" || name->target.kind == "receiver" || name->target.kind == "capture";
        }

        inline ID constantInstance(FileID file, ExprID id, DeclarationRef ref) {
            const auto at = ast(file).exprs[id.index].source;
            const auto* args = typeArguments(file, id);
            if (!args) return fail(at, "type.constant-arguments", "Supply the arguments of this parametric constant.");
            const auto& definition = ast(ref.file).decls[ref.declaration.index];
            const auto& vars = std::get<VariableDecl>(definition.syntax);
            const auto& item = vars.declarators[ref.declarator];
            const auto& params = *item.comptimeParameters;
            const Site site{ref.file, item.name->at.source.begin};
            const auto generic = parameterPattern({ref.file, ref.declaration.index}, params);
            if (!generic) return deferred;
            std::vector<ID> arguments(params.items.size(), deferred);
            std::vector<bool> supplied(arguments.size());
            if (auto issue = checker().explicitArguments(file, *args, params, *generic, arguments, supplied)) return *issue;
            for (std::size_t i = 0; i < arguments.size(); ++i) {
                if (arguments[i] != deferred) continue;
                if (params.items[i].defaults.empty() && !params.items[i].pack)
                    return fail(at, "type.constant-arguments", "Supply the missing compile-time argument.");
                arguments[i] = defaultArgument(params, *generic, arguments, i);
                if (arguments[i].index <= inferred.index) return arguments[i];
            }
            const auto lexical = environment(definition.source, ref.declaration);
            const std::optional<std::size_t> parent = lexical.instance ? std::optional{lexical.id} : std::nullopt;
            if (!std::ranges::all_of(arguments, [&](ID argument) { return concreteType(argument); })) return deferred;
            auto [cached, fresh] = constantInstances.try_emplace({site, parent, arguments});
            if (fresh) {
                // A failed constant has a cache slot of its own. Propagate
                // the error through its callers and keep checking other uses.
                if (auto limit = evaluationLimit(constantUse.value_or(at))) {
                    cached->second.value = fail(std::move(*limit));
                    return error;
                }
                const auto outerUse = constantUse;
                if (!constantUse) constantUse = at;
                auto callerScope = std::exchange(local, {});
                constantCallers.push_back({current, currentID, &callerScope});
                const auto savedSlot = std::exchange(constantSlot, ref.declarator);
                currentID = result.instances.size();
                cached->second.index = currentID;
                current = &result.instances.emplace_back(FunctionInstance{definition.source, ref.declaration, arguments, {}, parent});
                if (lexical.instance) current->owner = lexical.instance->owner;
                for (std::size_t i = 0; i < arguments.size(); ++i) bind(params.items[i].name, fixedType(arguments[i]));
                const auto want = valueTypeAt(type(ref.file, vars.type), ast(ref.file).types[vars.type.index].source);
                const auto actual = constantExpression(ref.file, item.initializer, {want, writtenPattern(ref.file, vars.type, want)});
                auto value = knownValue(ref.file, item.initializer, want);
                if (actual == error || want == error) value = error;
                else if (value == deferred ? !pendingConstant(ref.file, item.initializer) : needsRelocation(value))
                    value = invalidConstantInitializer(ast(ref.file).exprs[item.initializer.index].source);
                cached->second.value = value;
                current->signature = value.index <= inferred.index ? value : result.table[value].parts.front();
                current = constantCallers.back().instance;
                currentID = constantCallers.back().id;
                constantCallers.pop_back();
                local = std::move(callerScope);
                constantSlot = savedSlot;
                constantUse = outerUse;
            }
            if (!cached->second.value) return fail(constantUse.value_or(at), "type.constant-cycle", "This parametric constant depends on the same instantiation.");
            const auto value = *cached->second.value;
            if (value == deferred) {
                record(file, id).builtin = "comptime-value";
                return deferred;
            }
            if (value == error) {
                explainFailure();
                return error;
            }
            setConstant(file, id, value);
            record(file, id).constantInstance = cached->second.index;
            record(file, id).builtin = "comptime-value";
            return result.table[value].parts.front();
        }

        inline ID bindingValue(const NameUse& use) {
            if (!use.target.binding) return deferred;
            const auto at = *use.target.binding;
            const Site site{at.file, at.begin};
            const auto* ref = identity(&use);
            if (ref && evaluatingDefault && evaluatingDefault->contains(use.range)) {
                if (const auto found = exposures.find(site); found != exposures.end()) {
                    // Taking an address for a compile-time argument does not read the stored value.
                    for (auto place : found->second)
                        if (place.file == use.range.file && place.begin <= use.range.begin && use.range.end <= place.end) return deferred;
                    defaultReads.emplace_back(evaluatingDefault->expression, site);
                }
            }
            else if (addressExposed(site)) return deferred;
            if (const auto param = valueBinding(&use); result.table[param].form == TypeForm::ValueArgument) return param;
            if (!ref) {
                checker().bindDefinitionReflection(site);
                const auto it = constantsByBinding.find({environment(at).instance, site});
                return it == constantsByBinding.end() ? deferred : it->second;
            }
            const auto* vars = std::get_if<VariableDecl>(&ast(ref->file).decls[ref->declaration.index].syntax);
            if (!vars || index.cImports.external(*ref)) return deferred;
            const auto declared = declarationType(*ref);
            if (declared.index <= inferred.index || result.table[declared].form == TypeForm::Mutable) return deferred;
            const auto init = vars->declarators[ref->declarator].initializer;
            if (needConstant && global.initialized.insert({ref->file, ref->declaration.index, ref->declarator}).second)
                expression(ref->file, init, {declared, writtenPattern(ref->file, vars->type, declared)});
            const auto value = knownValue(ref->file, init, declared);
            return value != deferred && !needsRelocation(value) ? value : deferred;
        }

        inline ID initializer(FileID file, ExprID id, const InitializerExpr& init, Expected context) {
            const auto expected = context.type;
            const auto at = ast(file).exprs[id.index].source;
            record(file, id).shorthands.clear();
            if (init.hole || expected == error) return expected;
            if (valueTypeAt(expected, at) == error) return error;
            const auto& shape = result.table[expected];
            const auto* members = membersOf(expected);
            if (members && !members->complete && shape.parts.empty()) return expected;
            if (members && members->enumeration) {
                if (init.named && init.items.empty() && enumTag(*members) == result.table.primitive("void")) return expected;
                return fail(at, "type.enum-initializer", "Construct an enum with one of its variants.");
            }
            if (!members && shape.form != TypeForm::Array) {
                if ((expected == deferred && (context.allowUntyped || evaluatingDefault)) || shape.form == TypeForm::Parameter) return deferred;
                return fail(at, "type.initializer", "An initializer list requires a known compound or array type.");
            }
            if (init.named && !members) return fail(at, "type.array-initializer", "Use a positional initializer for an array.");
            if (!init.named && members && !members->positional)
                return fail(at, "type.positional-initializer", "This type requires named field initializers.");
            std::vector<std::pair<InitializerItem, ExpansionFrame>> initializers;
            for (const auto& item : init.items) {
                if (!item.expansion) initializers.emplace_back(item, expansionContext());
                else {
                    if (!item.value || init.named) return fail(item.at.source, "type.pack-expansion", "A pack expansion requires a positional initializer.");
                    const auto before = result.diagnostics.size();
                    const auto frames = expand(item.at.source);
                    if (!frames) return before == result.diagnostics.size() ? deferred : error;
                    for (const auto& frame : *frames) initializers.emplace_back(item, frame);
                }
            }
            auto& lowered = record(file, id).initializers;
            lowered.emplace();
            for (const auto& [item, frame] : initializers) lowered->emplace_back(item, frame.path);
            std::set<std::tuple<FileID, std::size_t, std::optional<std::size_t>>> supplied;
            std::vector<std::uint64_t> counts;
            std::uint64_t explicitCount = 0;
            std::optional<std::uint64_t> capacity = members ? std::optional<std::uint64_t>{members->fields.size()} : shape.length;
            for (const auto& [item, frame] : initializers) {
                std::uint64_t count = item.spread ? 0 : 1;
                if (item.repeat) {
                    if (expression(file, *item.repeat, fixedType(result.table.primitive("usize"))) == error) return error;
                    const auto value = record(file, *item.repeat).constantBits;
                    if (!value && validatingDefault() && pendingConstant(file, *item.repeat)) return deferred;
                    if (!value) return fail(item.at.source, "type.repeat-count", "A repetition count must be compile-time known.");
                    if (!*value) return fail(item.at.source, "type.repeat-count", "A repetition count must be positive.");
                    count = *value;
                }
                if (count > UINT64_MAX - explicitCount) return fail(item.at.source, "type.repeat-count", "The element count does not fit in `usize`.");
                counts.push_back(count);
                explicitCount += count;
            }
            std::uint64_t position = 0;
            bool expanded = false, bad = false;
            bool known = !members || (members->completeBody && members->destructors.empty());
            std::vector<ID> fields(members ? members->fields.size() : 0, deferred);
            ConstantElements elements;
            ID spreadValue = deferred;
            for (std::size_t i = 0; i < initializers.size(); ++i) {
                const auto& [item, frame] = initializers[i];
                if (item.spread && item.value) {
                    const auto source = finalExpression(file, *item.value, context);
                    bad |= source == error;
                    spreadValue = knownValue(file, *item.value, expected);
                    known &= spreadValue != deferred;
                    if (!init.named) {
                        if (expanded) return fail(item.at.source, "type.positional-expansion", "Only one expansion can fill a positional initializer.");
                        if (!capacity) capacity = result.table[source].length;
                        if (capacity) {
                            if (*capacity < explicitCount) return fail(item.at.source, "type.initializer-count", "The explicit elements exceed the available positions.");
                            const auto end = position + *capacity - explicitCount;
                            if (!members && spreadValue != deferred) {
                                std::uint64_t start = 0;
                                for (auto [limit, part] : result.table[spreadValue].elements.runs) {
                                    const auto first = std::max(start, position), last = std::min(limit, end);
                                    if (first < last) elements.append(part, last - first);
                                    start = limit;
                                }
                            }
                            position = end;
                        }
                    }
                    expanded = true;
                    continue;
                }
                const auto count = counts[i];
                ID element = members ? deferred : shape.parts.front();
                ID pattern = members ? deferred : elementPattern(context.pattern);
                std::size_t firstField = static_cast<std::size_t>(position);
                if (members) {
                    const SpelledName* field = item.field ? &*item.field : nullptr;
                    if (!field && init.named && item.value) {
                        const auto* name = std::get_if<NameExpr>(&ast(file).exprs[item.value->index].syntax);
                        if (name && name->name) field = &*name->name;
                    }
                    if (!init.named && (position >= members->fields.size() || count > members->fields.size() - position))
                        return fail(item.at.source, "type.initializer-count", "Too many positional field initializers.");
                    for (std::uint64_t n = 0; n < count; ++n) {
                        DeclarationRef ref{};
                        if (!init.named) ref = members->fields[static_cast<std::size_t>(position + n)];
                        else {
                            if (!field) return error;
                            const auto found = members->names.find(field->symbol);
                            if (found == members->names.end() || found->second.kind != "field")
                                return fail(field->at.source, "type.initializer-field", "This type has no field with that name.");
                            ref = *identityOf(found->second);
                            firstField = std::ranges::find_if(members->fields, [&](const auto& f) { return f == ref; }) - members->fields.begin();
                        }
                        const auto& binding = fieldBinding(ref);
                        if (!binding.name) continue;
                        if (!memberVisible(*members, binding.name->symbol, at))
                            return fail(item.at.source, "type.private-field", "This field is private here.");
                        if (!supplied.emplace(ref.file, binding.name->at.source.begin, ref.fieldElement).second)
                            return fail(item.at.source, "type.duplicate-field", "This field already has an initializer.");
                        const auto fieldType = concreteField(expected, ref);
                        if (n && fieldType != element) return fail(item.at.source, "type.repeat-type", "Repeated fields must have the same type.");
                        element = fieldType;
                        pattern = ref.fieldElement ? fieldType : specializeType(context.pattern, declarationType(ref));
                        if (item.useDefault && !binding.initializer && !index.cImports.translatedFiles.contains(ref.file))
                            return fail(item.at.source, "type.field-default", "This field has no default value.");
                    }
                }
                if (item.value && inExpansion(frame, [&] { return finalExpression(file, *item.value, {element, pattern}); }) == error) bad = true;
                ID shorthandValue = deferred;
                if (!item.value && item.field && !item.useDefault) {
                    const auto offset = item.field->at.source.begin;
                    const auto& resolvedNames = names.at(file);
                    const auto use = resolvedNames.shorthandFields.find(offset);
                    if (use != resolvedNames.shorthandFields.end()) {
                        const auto& entry = resolvedNames.uses[use->second];
                        const auto actual = result.table.valueType(resolved(&entry, false, element));
                        const auto target = result.table.valueType(element);
                        if (actual == error) bad = true;
                        else if (!result.table.accepts(target, actual, false)) {
                            mismatch(entry.range, target, actual);
                            bad = true;
                        } else {
                            record(file, id).shorthands.emplace_back(offset, TypedShorthand{use->second, actual, implicitConversions(actual, target)});
                            if (known && !bad) shorthandValue = convertConstant(bindingValue(entry), target);
                        }
                    }
                }
                if (known && !bad && !item.useDefault) {
                    const auto value = item.value ? inExpansion(frame, [&] { return knownValue(file, *item.value, element); }) : shorthandValue;
                    known = value != deferred;
                    if (known && members) std::fill_n(fields.begin() + firstField, count, value);
                    else if (known) elements.append(value, count);
                }
                position += count;
            }
            if (!members) {
                if (shape.length && position != *shape.length) return fail(closing(at), "type.initializer-count", "The initializer must fill every array element.");
                if (bad) return error;
                const auto array = result.table.wrap(TypeForm::Array, shape.parts.front(), position);
                if (known && elements.size() == position) {
                    SemanticType value{TypeForm::ValueArgument, {}, {array}};
                    value.elements = std::move(elements);
                    record(file, id).constantValue = result.table.intern(std::move(value));
                }
                return array;
            }
            for (auto ref : members->fields) {
                const auto& binding = fieldBinding(ref);
                if (!binding.name || supplied.contains({ref.file, binding.name->at.source.begin, ref.fieldElement}) || result.table[concreteField(expected, ref)].name == "void") continue;
                if (expanded && !memberVisible(*members, binding.name->symbol, at))
                    return fail(at, "type.private-field", "Expanding this value would read a private field.");
                if (!expanded && ref.fieldElement)
                    return fail(closing(at), "type.initializer-count", "The initializer must supply every field pack element.");
                if (!expanded && !binding.initializer && !index.cImports.translatedFiles.contains(ref.file))
                    return fail(initializerSite(at, init), "type.missing-field", "The required field " + diagnosticCode(interner.text(binding.name->symbol)) + " has no initializer.");
            }
            if (known && !bad) {
                for (std::size_t i = 0; i < fields.size(); ++i) {
                    const auto ref = members->fields[i];
                    const auto& field = fieldBinding(ref);
                    if (fields[i] == deferred && spreadValue != deferred && field.name && !supplied.contains({ref.file, field.name->at.source.begin, ref.fieldElement}))
                        fields[i] = result.table[spreadValue].elements.at(i);
                    if (fields[i] == deferred) fields[i] = fieldDefault(ref, expected, concreteField(expected, ref));
                    if (fields[i] == error) return error;
                    if (fields[i] == deferred) return expected;
                    elements.append(fields[i]);
                }
                SemanticType value{TypeForm::ValueArgument, {}, {expected}};
                value.elements = std::move(elements);
                record(file, id).constantValue = result.table.intern(std::move(value));
            }
            return bad ? error : expected;
        }
    };
} // namespace AOO::Frontend