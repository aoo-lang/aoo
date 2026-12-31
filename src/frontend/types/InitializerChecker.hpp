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
            return runtimePresence(file, id) == RuntimePresence::Always;
        }

        inline bool invalidAtConstantDefinition(FileID file, TypeID written, ExprID initializer) {
            if (runtimeInput(file, initializer)) return true;
            const auto id = ungroup(file, initializer);
            if (argumentKind(file, id) != ArgumentKind::Quoted) return false;
            if (const auto* literal = std::get_if<LiteralExpr>(&ast(file).exprs[id.index].syntax);
                literal && literal->tokenKind != TokenKind::String) return false;
            return result.table[type(file, written)].form == TypeForm::Slice;
        }

        inline RuntimePresence runtimePresence(FileID file, ExprID id, const DefinitionRuntimeInputs* definition = nullptr) {
            using Input = RuntimePresence;
            id = ungroup(file, id);
            const auto& syntax = ast(file).exprs[id.index].syntax;
            const auto reads = [&](ExprID operand, bool condition = false) {
                const auto input = runtimePresence(file, operand, definition);
                return definition && condition && input != Input::Always ? std::max(input, definition->operation(operand, true)) : input;
            };
            const auto either = [&](Input first, ExprID second) {
                return first == Input::Always ? first : std::max(first, reads(second));
            };
            const auto inputs = [&](const auto& items) {
                auto presence = Input::None;
                for (const auto& item : items) {
                    if (item.value) presence = either(presence, *item.value);
                    if (presence == Input::Always) break;
                }
                return presence;
            };
            const auto present = [](bool runtime) { return runtime ? Input::Always : Input::None; };
            const auto operation = [&](Input input) {
                return definition && input != Input::Always ? std::max(input, definition->operation(id, false)) : input;
            };
            if (const auto* call = std::get_if<CallExpr>(&syntax)) {
                const auto target = ungroup(file, call->callee);
                const auto& calleeSyntax = ast(file).exprs[target.index].syntax;
                const auto& checked = record(file, id);
                if (checked.builtin == "toBits")
                    if (const auto* member = std::get_if<MemberExpr>(&calleeSyntax))
                        return either(present(member->dereference), member->operand);
                if (checked.builtin == "fromBits" || checked.builtin == "toBits")
                    return inputs(call->arguments.items);
                const auto* callee = use(file, target);
                if (definition) {
                    if (callee && (callee->target.kind == "variant"
                        || (callee->target.kind == "reflection" && callee->name && interner.text(*callee->name) == "tag_of")))
                        return inputs(call->arguments.items);
                    // A callable expression, such as an immediately invoked lambda, may have no name use.
                    if (!std::holds_alternative<NameExpr>(calleeSyntax) && !std::holds_alternative<PathExpr>(calleeSyntax)
                        && !std::holds_alternative<MemberExpr>(calleeSyntax)) return Input::Always;
                }
                if (const auto* path = std::get_if<PathExpr>(&calleeSyntax)) {
                    if (pathTraitDeclaration(file, *path)) return Input::Always;
                    auto owner = path->base;
                    if (const auto* expr = std::get_if<ExprID>(&owner)) {
                        const auto& base = ast(file).exprs[ungroup(file, *expr).index].syntax;
                        if (std::holds_alternative<TraitQueryExpr>(base)) return Input::Always;
                        if (const auto* type = std::get_if<TypeOperandExpr>(&base)) owner = type->type;
                    }
                    const auto* name = operandName(file, owner);
                    if ((!callee || callee->target.kind == "type-dependent") && name && name->target.kind == "comptime-parameter") {
                        const auto pattern = bindingPattern(name, deferred);
                        if (traitKindParameters.contains(pattern)) return Input::Always;
                        if (result.table[pattern].form == TypeForm::Parameter && inputs(call->arguments.items) == Input::Always)
                            return Input::Always;
                    }
                }
                if (!callee) return Input::None;
                const auto kind = callee->target.kind;
                return present(kind == "FunctionDecl" || kind == "method" || kind == "member" || kind == "variable"
                    || kind == "parameter" || kind == "capture" || kind == "unwrap" || kind == "loop-variable"
                    || kind == "match-payload" || kind == "destructuring");
            }
            if (const auto* op = std::get_if<BinaryExpr>(&syntax)) {
                const auto token = interner.text(op->operation);
                const bool logical = token == "&&" || token == "||";
                const auto left = reads(op->left, logical);
                const auto input = left == Input::Always ? left : std::max(left, reads(op->right, logical));
                return logical ? input : operation(input);
            }
            if (const auto* op = std::get_if<ComparisonExpr>(&syntax)) {
                const auto runtime = [&](TypeOrExpr operand) {
                    const auto* e = std::get_if<ExprID>(&operand);
                    return e ? reads(*e) : Input::None;
                };
                const auto left = runtime(op->left);
                return operation(left == Input::Always ? left : std::max(left, runtime(op->right)));
            }
            if (const auto* branch = std::get_if<IfExpr>(&syntax)) {
                if (branch->head.type) return Input::Always;
                const auto condition = reads(branch->head.condition, true);
                if (condition == Input::Always) return condition;
                const auto arm = [&](const BodySyntax& body) {
                    const auto* expr = std::get_if<ExprID>(&body);
                    return expr ? reads(*expr) : Input::Always;
                };
                if (condition == Input::None) {
                    const auto test = branch->head.condition;
                    auto selected = definition ? definition->boolean(test) : knownBranchTest(file, test);
                    if (!selected && !definition && !current
                        && (std::holds_alternative<StmtID>(branch->thenBranch) || std::holds_alternative<StmtID>(branch->otherwise))
                        && checker().definitionConditionInput(file, test, checker())) {
                        selected = checker().checkingTrial([&](Derived& trial) -> std::optional<bool> {
                            if (trial.constantExpression(file, test, fixedType(deferred)) == error || !trial.result.diagnostics.empty()) return {};
                            return trial.knownCondition(file, test);
                        });
                        if (selected) independentBranchTests.emplace(Site{file, ungroup(file, test).index}, *selected);
                    }
                    if (selected) return arm(*selected ? branch->thenBranch : branch->otherwise);
                }
                const auto left = arm(branch->thenBranch);
                const auto right = arm(branch->otherwise);
                return left == right ? std::max(left, condition) : Input::Possible;
            }
            if (const auto* match = std::get_if<MatchExpr>(&syntax)) {
                const auto subject = checker().matchSubject(file, match->scrutinee);
                const auto input = reads(subject);
                if (input == Input::Always) return input;
                const auto arm = [&](const MatchArm& candidate) {
                    const auto* expr = std::get_if<ExprID>(&candidate.body);
                    return expr ? reads(*expr) : Input::Always;
                };
                if (!definition) if (const auto selected = readRecord(file, id).selectedMatch)
                    return std::max(input, arm(match->body.arms[selected->arm]));
                if (match->body.arms.empty()) return Input::Always;
                const auto first = arm(match->body.arms.front());
                return std::ranges::all_of(match->body.arms, [&](const MatchArm& candidate) { return arm(candidate) == first; })
                    ? std::max(input, first) : Input::Possible;
            }
            if (std::holds_alternative<UnwrapExpr>(syntax)
                || std::holds_alternative<AssignmentExpr>(syntax) || std::holds_alternative<IterationExpr>(syntax)
                || std::holds_alternative<FormatExpr>(syntax)) return Input::Always;
            if (const auto* op = std::get_if<PostfixExpr>(&syntax)) {
                const auto token = interner.text(op->operation);
                return token == "++" || token == "--" || token == "??" ? Input::Always : reads(op->operand);
            }
            if (const auto* range = std::get_if<RangeExpr>(&syntax)) {
                const auto first = range->first ? reads(*range->first) : Input::None;
                return range->last ? either(first, *range->last) : first;
            }
            if (const auto* lambda = std::get_if<LambdaExpr>(&syntax)) return present(!lambda->captures.items.empty());
            if (const auto* cast = std::get_if<ConversionExpr>(&syntax)) return operation(reads(cast->operand));
            if (const auto* op = std::get_if<PrefixExpr>(&syntax)) {
                const auto token = interner.text(op->operation);
                if (token == "&" && definition && definition->allowStorageAddress) return Input::Possible;
                if (token == "*" || token == "&" || token == "~") return Input::Always;
                const auto input = reads(op->operand, token == "!");
                return token == "!" ? input : operation(input);
            }
            if (const auto* member = std::get_if<MemberExpr>(&syntax)) return operation(either(present(member->dereference), member->operand));
            if (const auto* item = std::get_if<IndexExpr>(&syntax)) return operation(either(reads(item->operand), item->index));
            if (const auto* make = std::get_if<ConstructionExpr>(&syntax)) return operation(reads(make->initializer));
            if (const auto* init = std::get_if<InitializerExpr>(&syntax)) return inputs(init->items);
            const auto* name = use(file, id);
            if (!name) return Input::None;
            if (const auto* ref = identity(name)) {
                if (const auto* vars = std::get_if<VariableDecl>(&ast(ref->file).decls[ref->declaration.index].syntax)) {
                    if (vars->declarators[ref->declarator].comptimeParameters) return Input::None;
                    if (index.cImports.external(*ref)) return Input::Always;
                    const auto declared = declarationType(*ref);
                    const auto* members = definition ? membersOf(result.table.valueType(declared)) : nullptr;
                    return present(result.table[declared].form == TypeForm::Mutable || (members && !members->destructors.empty()));
                }
            }
            if (definition) if (const auto runtime = definition->local(*name)) return *runtime;
            const auto kind = name->target.kind;
            if ((kind == "variable" || kind == "match-payload") && name->target.status == NameStatus::Local)
                return present(bindingValue(*name) == deferred);
            if (kind == "loop-variable" && name->target.binding && names.at(file).reflectionBindings.contains(name->target.binding->begin))
                return Input::None;
            return present(kind == "parameter" || kind == "receiver" || kind == "capture" || kind == "unwrap"
                || kind == "loop-variable" || kind == "match-payload" || kind == "destructuring");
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
            if (!generic) return invalidParameters(item.comptimeParameters) ? error : deferred;
            std::vector<ID> arguments(params.items.size(), deferred);
            std::vector<bool> supplied(arguments.size());
            std::vector<ID> patterns(current ? arguments.size() : 0, deferred);
            ComptimeDefaultSites defaults;
            const auto symbolicResult = [&] {
                if (!checkingDefinitions || !current) return;
                const auto declared = type(ref.file, vars.type);
                const auto written = writtenPattern(ref.file, vars.type, declared);
                for (std::size_t i = 0; i < patterns.size(); ++i) if (patterns[i] == deferred) patterns[i] = arguments[i];
                local.expressionPatterns[patternSite(file, id.index)] = result.table.valueType(substitute(*generic, written, patterns));
            };
            if (auto issue = checker().explicitArguments(file, *args, params, *generic, arguments, supplied, defaults, {}, {}, nullptr, &patterns)) {
                if (*issue == deferred) symbolicResult();
                return *issue;
            }
            for (std::size_t i = 0; i < arguments.size(); ++i) {
                if (arguments[i] != deferred) continue;
                if (params.items[i].defaults.empty() && !params.items[i].pack)
                    return fail(at, "type.constant-arguments", "Supply the missing compile-time argument.");
                arguments[i] = defaultArgument(params, *generic, arguments, i);
                if (arguments[i].index <= inferred.index) return arguments[i];
            }
            recordComptimeDefaults(defaults, arguments);
            const auto lexical = environment(definition.source, ref.declaration);
            const std::optional<std::size_t> parent = lexical.instance ? std::optional{lexical.id} : std::nullopt;
            if (!std::ranges::all_of(arguments, [&](ID argument) { return concreteType(argument); })) {
                symbolicResult();
                return deferred;
            }
            auto [cached, fresh] = constantInstances.try_emplace({site, parent, arguments});
            if (fresh) {
                if (invalidAtConstantDefinition(ref.file, vars.type, item.initializer)) {
                    cached->second.value = error;
                    return invalidConstantInitializer(ref.file, item.initializer);
                }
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
                cached->second.pattern = writtenPattern(ref.file, vars.type, want);
                const auto actual = constantExpression(ref.file, item.initializer, {want, cached->second.pattern});
                auto value = knownValue(ref.file, item.initializer, want);
                if (actual == error || want == error) value = error;
                else if (value != deferred && needsRelocation(value))
                    value = fail(at, "type.constant-initializer", "This parametric constant requires a compile-time known initializer.", {}, {
                        {ast(ref.file).exprs[item.initializer.index].source, "The initializer produces an address constant."}
                    });
                else if (value == deferred && !pendingConstant(ref.file, item.initializer))
                    value = invalidConstantInitializer(ref.file, item.initializer);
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
            // Callers sharing the constant value can still write different type arguments.
            if (current && cached->second.pattern.index > inferred.index) {
                for (std::size_t i = 0; i < patterns.size(); ++i) if (patterns[i] == deferred) patterns[i] = arguments[i];
                if (patterns != arguments)
                    local.expressionPatterns[patternSite(file, id.index)] = result.table.valueType(substitute(*generic, cached->second.pattern, patterns));
            }
            return result.table[value].parts.front();
        }

        inline bool initializeGlobal(DeclarationRef ref, const VariableDecl& vars, Expected expected) {
            // Reserve the initializer before reading its dependencies, including
            // inferred declarations and cycles.
            auto& state = scope(ast(ref.file).decls[ref.declaration.index].source);
            if (!state.initialized.insert({ref.file, ref.declaration.index, ref.declarator}).second) return true;
            const auto& item = vars.declarators[ref.declarator];
            if (!checker().checkObjectSize(expected.type, item.at.source)) return false;
            if (expected.type != deferred) constantExpression(ref.file, item.initializer, expected);
            else checker().expression(ref.file, item.initializer, unboundOperand());
            return true;
        }

        inline ID bindingValue(const NameUse& use) {
            const auto* ref = identity(&use);
            const auto* vars = ref ? std::get_if<VariableDecl>(&ast(ref->file).decls[ref->declaration.index].syntax) : nullptr;
            auto binding = use.target.binding;
            if (!binding && vars && vars->declarators[ref->declarator].name)
                binding = vars->declarators[ref->declarator].name->at.source;
            if (!binding) return deferred;
            const auto at = *binding;
            const Site site{at.file, at.begin};
            if (!ref && addressExposed(site, use.range)) return deferred;
            if (const auto param = valueBinding(&use); result.table[param].form == TypeForm::ValueArgument) return param;
            if (!ref) {
                checker().bindDefinitionLocal(site);
                return storedBindingConstant(at);
            }
            if (!vars || index.cImports.external(*ref)) return deferred;
            // An initializer has its own arithmetic context even if its first
            // read happens inside a wrapping or short-circuited expression.
            struct RestoreArithmetic {
                Derived& checker;
                bool wrapping, shortCircuited;
                ~RestoreArithmetic() {
                    checker.wrapping = wrapping;
                    checker.shortCircuited = shortCircuited;
                }
            } restore{checker(), std::exchange(wrapping, false), std::exchange(shortCircuited, false)};
            const auto declared = declarationType(*ref);
            if (declared.index <= inferred.index || result.table[declared].form == TypeForm::Mutable) return deferred;
            const auto init = vars->declarators[ref->declarator].initializer;
            if (!initializeGlobal(*ref, *vars, {declared, writtenPattern(ref->file, vars->type, declared)})) return deferred;
            const auto value = knownValue(ref->file, init, declared);
            return value != deferred && !needsRelocation(value) && !hasStoredResource(value) ? value : deferred;
        }

        inline ID initializer(FileID file, ExprID id, const InitializerExpr& init, Expected context) {
            const auto expected = context.type;
            const auto at = ast(file).exprs[id.index].source;
            record(file, id).shorthands.clear();
            if (init.hole || expected == error) return expected;
            if (valueTypeAt(expected, at) == error) return error;
            const auto& shape = result.table[expected];
            if (shape.form == TypeForm::Slice && !init.named && init.items.empty()) {
                SemanticType value{TypeForm::ValueArgument, {}, {expected}};
                value.emptySlice = true;
                setConstant(file, id, result.table.intern(std::move(value)));
                return expected;
            }
            const auto* members = membersOf(expected);
            if (hasCompoundHole(expected)) {
                bool invalid = false;
                for (const auto& item : init.items) {
                    if (item.value && !item.expansion) {
                        auto want = unboundOperand();
                        if (item.field && !item.spread) {
                            const auto found = members->names.find(item.field->symbol);
                            if (found != members->names.end() && found->second.kind == "field") {
                                const auto field = *identityOf(found->second);
                                want = fixedType(concreteField(expected, field, item.at.source));
                            }
                        }
                        invalid |= expression(file, *item.value, want) == error;
                    }
                    if (item.repeat)
                        invalid |= expression(file, *item.repeat, fixedType(result.table.primitive("usize"))) == error;
                }
                if (invalid) return error;
                explainFailure();
                return expected;
            }
            if (members && !members->complete && shape.parts.empty()) return expected;
            if (members && members->enumeration) {
                if (init.named && init.items.empty() && enumTag(*members) == result.table.primitive("void")) return expected;
                return fail(at, "type.enum-initializer", "Construct an enum with one of its variants.");
            }
            if (!members && shape.form != TypeForm::Array) {
                if ((expected == deferred && (context.allowUntyped || evaluatingDefault)) || shape.form == TypeForm::Parameter) return deferred;
                std::string hint;
                if (init.directDeclarator && init.items.size() == 1) {
                    const auto& item = init.items.front();
                    auto constants = literals(file);
                    if (item.value && !item.spread && !item.expansion && !item.repeat && constants.matches(*item.value))
                        if (const auto length = constants.integerValue(*item.value, 64, false)) {
                            const auto type = result.table.spelling(expected) + "[" + std::to_string(*length) + "] ";
                            hint = "Write " + diagnosticCode(type + std::string(interner.text(init.directDeclarator->symbol)))
                                + " to declare an array of " + std::to_string(*length) + " elements.";
                        }
                }
                return fail(at, "type.initializer", "An initializer list requires a known compound or array type.", std::move(hint));
            }
            if (init.named && !members) return fail(at, "type.array-initializer", "Use a positional initializer for an array.");
            if (!init.named && members && !members->positional)
                return fail(at, "type.positional-initializer", "This type requires named field initializers.");
            std::vector<std::pair<InitializerItem, ExpansionFrame>> initializers;
            for (const auto& item : init.items) {
                if (!item.expansion) initializers.emplace_back(item, expansionContext());
                else {
                    if (!item.value || (init.named && !item.fieldHandle))
                        return fail(item.at.source, "type.pack-expansion", "A named initializer expansion needs a field handle.");
                    const auto before = result.diagnostics.size();
                    const auto frames = expand(item.at.source);
                    if (!frames) return before == result.diagnostics.size() ? deferred : error;
                    for (const auto& frame : *frames) initializers.emplace_back(item, frame);
                }
            }
            auto& lowered = record(file, id).initializers;
            lowered.emplace();
            for (const auto& [item, frame] : initializers) lowered->push_back({item, frame.path});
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
                    if (!value) return failConstant(file, *item.repeat, {"type.repeat-count", "A repetition count must be compile-time known.", item.at.source});
                    if (!*value) return fail(item.at.source, "type.repeat-count", "A repetition count must be positive.");
                    count = *value;
                }
                if (count > UINT64_MAX - explicitCount) return fail(item.at.source, "type.repeat-count", "The element count does not fit in `usize`.");
                counts.push_back(count);
                explicitCount += count;
            }
            std::uint64_t position = 0;
            bool expanded = false, bad = false;
            bool known = !members || (members->completeBody && (members->destructors.empty() || storedGlobalValues.contains({file, id.index})));
            std::vector<ID> fields(members ? members->fields.size() : 0, deferred);
            ConstantElements elements;
            ID spreadValue = deferred;
            auto arrayElement = members ? deferred : shape.parts.front();
            const bool inferElement = result.table.inferredArray(arrayElement);
            const auto inferArrayElement = [&](SourceRange source, ID actual) {
                if (!inferElement || actual.index <= inferred.index) return;
                if (result.table.inferredArray(arrayElement)) arrayElement = actual;
                else if (arrayElement != actual) {
                    mismatch(source, arrayElement, actual);
                    bad = true;
                }
            };
            for (std::size_t i = 0; i < initializers.size(); ++i) {
                const auto& [item, frame] = initializers[i];
                if (item.spread && item.value) {
                    const auto first = position;
                    const auto source = finalExpression(file, *item.value, context);
                    bad |= source == error;
                    if (!members && result.table[source].form == TypeForm::Array)
                        inferArrayElement(operandRange(file, *item.value), result.table[source].parts.front());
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
                    (*lowered)[i].firstField = first;
                    (*lowered)[i].count = position - first;
                    expanded = true;
                    continue;
                }
                const auto count = counts[i];
                ID element = members ? deferred : shape.parts.front();
                ID pattern = members ? deferred : elementPattern(context.pattern);
                if (!members && item.useDefault)
                    return fail(item.at.source, "type.field-default", "An array element has no default value.");
                std::size_t firstField = static_cast<std::size_t>(position);
                std::vector<DeclarationRef> defaults;
                if (members) {
                    const SpelledName* field = item.field ? &*item.field : nullptr;
                    std::optional<DeclarationRef> designator;
                    if (item.fieldHandle) {
                        if (const auto* used = operandName(file, ungroup(file, *item.fieldHandle)); used && used->target.status == NameStatus::Error) {
                            explainFailure();
                            return error;
                        }
                        const auto selected = inExpansion(frame, [&] { return reflectedField(file, *item.fieldHandle); });
                        if (!selected || (selected->second != expected && selected->second.index > inferred.index))
                            return fail(item.at.source, "type.initializer-field", "The handle must denote a field of the constructed type.");
                        if (selected->second.index <= inferred.index) return selected->second;
                        designator = selected->first;
                    }
                    if (!field && !designator && init.named && item.value) {
                        const auto* name = std::get_if<NameExpr>(&ast(file).exprs[item.value->index].syntax);
                        if (name && name->name) field = &*name->name;
                    }
                    if (!init.named && (position >= members->fields.size() || count > members->fields.size() - position))
                        return fail(item.at.source, "type.initializer-count", "Too many positional field initializers.");
                    for (std::uint64_t n = 0; n < count; ++n) {
                        DeclarationRef ref{};
                        if (!init.named) ref = members->fields[static_cast<std::size_t>(position + n)];
                        else {
                            if (designator) ref = *designator;
                            else {
                                if (!field) return error;
                                const auto found = members->names.find(field->symbol);
                                if (found == members->names.end() || found->second.kind != "field")
                                    return fail(field->at.source, "type.initializer-field", "This type has no field with that name.");
                                ref = *identityOf(found->second);
                            }
                            firstField = std::ranges::find_if(members->fields, [&](const auto& f) { return f == ref; }) - members->fields.begin();
                            if (firstField == members->fields.size()) return error;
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
                        if (item.useDefault) defaults.push_back(ref);
                    }
                }
                if (!defaults.empty()) recordDefault(item.at, ProgramTypes::FieldsDefault{std::move(defaults), expected});
                (*lowered)[i].firstField = firstField;
                (*lowered)[i].count = count;
                if (item.repeat && item.value && concreteType(element) && duplication(element) == DupMode::Disabled)
                    return fail(item.at.source, "own.dup-disabled", "Repeated initialization requires a type that supports `dup`.");
                if (item.value) inExpansion(frame, [&] {
                    const auto actual = finalExpression(file, *item.value, {element, pattern});
                    if (actual == error) bad = true;
                    else if (inferElement) {
                        element = convertedType(file, *item.value, actual);
                        inferArrayElement(operandRange(file, *item.value), element);
                    }
                });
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
                if (result.table.inferredArray(arrayElement))
                    return fail(at, "type.array-length", "The element array length cannot be inferred without a concrete element.");
                const auto array = result.table.wrap(TypeForm::Array, arrayElement, position);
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