#pragma once

#include "ComparisonChecker.hpp"
#include "TargetLayouts.hpp"

namespace AOO::Frontend {
    template<typename Derived>
    struct ExpressionOperands : ComparisonChecker<TypeChecker> {
        using ComparisonChecker<TypeChecker>::ComparisonChecker;

    protected:
        inline Derived& checker() { return static_cast<Derived&>(*this); }

        inline ID inferName(FileID file, ExprID id, Expected targetType, ExpressionUse context) {
            const auto& node = ast(file).exprs[id.index];
            const auto& syntax = node.syntax;
            const auto expected = targetType.type;
            if (const auto* path = std::get_if<PathExpr>(&syntax); path && path->segment.operation) {
                if (path->segment.operation->conversion)
                    return fail(path->segment.operation->at.source, "type.conversion-path", "A conversion operator cannot be named in a path.", "Use `as` to call a conversion operator.");
                if (!path->segment.operation->spelling) return error;
                return functionValue(file, id, checker().operatorValue(file, id, *path, expected), context);
            }
            if (const auto* path = std::get_if<PathExpr>(&syntax); path && path->segment.name) {
                const auto item = interner.text(path->segment.name->symbol);
                const auto* name = use(file, id);
                if (name && name->target.status == NameStatus::Error) return error;
                if (name && name->target.kind == "reflection-namespace")
                    return fail(name->range, "type.reflection-item", "Write an item after the reflection namespace.");
                if (const auto reflection = resolveReflection(file, path->base, path->segment)) {
                    if (reflection->type == error) return error;
                    switch (reflection->kind) {
                        case ReflectionKind::Pack:
                            if (!name || !name->expansion)
                                return fail(path->segment.name->at.source, "type.bare-pack", "A reflection pack must be expanded, indexed, iterated or queried.");
                            break;
                        case ReflectionKind::Type: case ReflectionKind::Trait:
                            return fail(path->segment.name->at.source, "type.name-category", "This reflection item does not denote a value.");
                        case ReflectionKind::Value: case ReflectionKind::Function:
                            if (reflection->text) {
                                auto& checked = record(file, id);
                                checked.builtin = "comptime-value";
                                return LiteralTyper{result.table, result.diagnostics, node.source, checked, expressionError}
                                    .quoted("r\"" + *reflection->text + '"', false, expected == deferred ? targetType.stringLiteral : expected);
                            }
                            if (reflection->layoutType) {
                                auto& checked = record(file, id);
                                checked.layoutType = reflection->layoutType;
                                checked.builtin = item;
                            }
                            if (reflection->unevaluated) record(file, id).unevaluatedConstant = true;
                            if (reflection->value) {
                                setConstant(file, id, *reflection->value);
                                record(file, id).builtin = "comptime-value";
                            }
                            return reflection->type;
                    }
                }
                if (name && name->target.kind == "type-dependent" && (item == "inf" || item == "nan" || item == "fromBits" || item == "toBits")) {
                    const auto owner = pathOwner(file, id, *path);
                    if (floatingType(owner)) {
                        if (path->segment.arguments) return fail(node.source, "type.argument-count", "This member takes no compile-time arguments.");
                        auto& checked = record(file, id);
                        checked.builtin = item;
                        if (item == "inf" || item == "nan") {
                            const bool single = result.table[owner].name == "f32";
                            checked.constantBits = item == "inf" ? (single ? 0x7f800000ull : 0x7ff0000000000000ull)
                                : (single ? 0x7fc00000ull : 0x7ff8000000000000ull);
                            return owner;
                        }
                        const auto bits = floatBitsType(owner);
                        const bool fromBits = item == "fromBits";
                        const auto signature = callableType({TypeForm::Closure, {}, fromBits ? std::vector<ID>{owner, bits} : std::vector<ID>{bits, owner}, {false}});
                        if (context != ExpressionUse::Callee) {
                            using Builtin = ConstantFunction::Builtin;
                            const bool single = result.table[owner].name == "f32";
                            const auto builtin = fromBits ? (single ? Builtin::F32FromBits : Builtin::F64FromBits)
                                : (single ? Builtin::F32ToBits : Builtin::F64ToBits);
                            SemanticType value{TypeForm::ValueArgument, {}, {signature}};
                            value.function = ConstantFunction{{}, {}, false, {}, builtin};
                            checked.constantValue = result.table.intern(std::move(value));
                        }
                        return signature;
                    }
                }
                const auto* pack = operandName(file, path->base);
                if (pack && pack->target.kind == "field-pack")
                    return fail(pack->range, "type.field-pack-path", "A field pack has no path. Access its elements through a value.");
            }
            if (const auto* candidate = use(file, id); candidate && ((candidate->target.binding && !candidate->target.identity)
                    || candidate->target.kind == "reflection-pack"))
                if (const auto handle = reflectionHandle(file, id))
                    return handle->owner.index <= inferred.index ? handle->owner : reflectionValueError(node.source);
            if (auto query = dupQuery(file, id)) {
                const auto target = aliasOperand(file, query->first);
                if (genericDeclaration(target))
                    return fail(node.source, "own.dup-type", "Use a concrete instantiation for this `dup` query.");
                if (target == deferred) {
                    if (const auto* e = std::get_if<ExprID>(&query->first)) {
                        const auto* ref = identity(use(file, *e));
                        if (ref && typeParameters.contains({ref->file, ref->declaration.index}) && !typeArguments(file, *e))
                            return fail(node.source, "own.dup-type", "Use a concrete instantiation for this `dup` query.");
                    }
                    return deferred;
                }
                if (target == error) return error;
                const auto cycles = dupCycleFailures;
                const auto mode = reflectedDuplication(target);
                if (cycles != dupCycleFailures) return error;
                if (shortCircuited) record(file, id).unevaluatedConstant = true;
                else if (mode != DupMode::Dependent && (query->second || mode != DupMode::NonImplicit))
                    record(file, id).constantBits = mode == (query->second ? DupMode::Implicit : DupMode::Disabled);
                return result.table.primitive("bool");
            }
            if (const auto* path = std::get_if<PathExpr>(&syntax); path && path->segment.name) {
                const auto* entry = use(file, id);
                if (entry && entry->target.kind == "field-pack")
                    return fail(entry->range, "type.field-pack-path", "A field pack has no path. Access its elements through a value.");
                if (entry && entry->target.kind == "field") return fieldPathError(entry->range, path->segment);
                const auto* ref = identity(entry);
                const auto owner = ref ? owners.find({ref->file, ref->declaration.index}) : owners.end();
                if (
                    entry
                    && (
                        entry->target.kind == "type-dependent"
                        || (owner != owners.end() && typeParameters.contains(owner->second) && entry->target.kind == "method")
                    )
                ) {
                    if (auto constructed = variant(file, id, targetType)) return *constructed;
                    const auto member = dependentMember(file, id, *path);
                    if (member == deferred && context != ExpressionUse::Callee) {
                        const auto& checked = record(file, id);
                        const auto ref = checked.target;
                        if (checked.traitOwner && checked.trait && checked.traitDeclaration) {
                            const auto declaration = *checked.traitDeclaration;
                            const auto& fn = std::get<FunctionDecl>(syntaxOf(declaration));
                            auto pattern = methodPattern(declaration);
                            if (!pattern) return deferred;
                            pattern->signature = traitSignature(declaration, *checked.traitOwner, *checked.trait, pattern->parameters);
                            return functionValue(file, id, checker().genericValue(file, id, declaration, fn,
                                comptimeParameters(fn), *pattern, expected), context);
                        }
                        const auto owner = pathOwner(file, id, *path);
                        if (ref && result.table[owner].form == TypeForm::Nominal && result.table[owner].declaration)
                            if (const auto* fn = std::get_if<FunctionDecl>(&syntaxOf(*ref)); fn
                                && (fn->comptimeParameters || runtimePacks(fn->parameters) || genericDeclaration(owner) || openPathAlias(file, *path)))
                                return functionValue(file, id, checker().genericMember(file, id, nullptr, targetType, *ref, *fn,
                                    *result.table[owner].declaration, owner, DeductionMode::Final), context);
                    }
                    return functionValue(file, id, member, context);
                }
            }
            if (const auto ref = parametricConstant(use(file, id))) return constantInstance(file, id, *ref);
            if (context != ExpressionUse::Callee) if (const auto* ref = identity(use(file, id))) {
                const auto generic = generics.find({ref->file, ref->declaration.index});
                const auto* fn = std::get_if<FunctionDecl>(&syntaxOf(*ref));
                if (fn && generic != generics.end()) {
                    if (const auto site = owners.find(generic->first); site != owners.end()) {
                        if (const auto* path = std::get_if<PathExpr>(&syntax); path && path->segment.name) {
                            const auto owner = pathOwner(file, id, *path);
                            if (const auto* members = membersOf(owner); members && !memberVisible(*members, path->segment.name->symbol, node.source))
                                return fail(node.source, "type.private-field", "This member is private here.");
                            return functionValue(file, id, checker().genericMember(file, id, nullptr, targetType, *ref, *fn,
                                site->second, owner, DeductionMode::Final), context);
                        }
                    }
                    else return functionValue(file, id, checker().genericValue(file, id, *ref, *fn, comptimeParameters(*fn), generic->second, expected), context);
                }
            }
            if (const auto* args = typeArguments(file, id)) {
                const auto* name = use(file, id);
                if (name && name->target.status == NameStatus::None) return resolved(name, false, deferred);
                if (name && name->target.kind == "CKeywordType") return appliedType(file, name, *args);
                if (const auto* ref = identity(name))
                    if (const auto* fn = std::get_if<FunctionDecl>(&syntaxOf(*ref)); fn && !fn->comptimeParameters)
                        return fail(args->at.source, "type.argument-count", "This function takes no compile-time arguments.");
                return deferred;
            }
            if (const auto* name = std::get_if<NameExpr>(&syntax); name && name->name) {
                auto word = interner.text(name->name->symbol);
                if (name->compiler) return fail(node.source, "type.compiler-item", "The compiler does not provide " + diagnosticCode(word) + " in this form.");
                if (word == "true" || word == "false") record(file, id).constantBits = word == "true";
            }
            if (std::holds_alternative<NameExpr>(syntax)) {
                const auto* entry = use(file, id);
                if (entry && entry->target.status == NameStatus::None && dependentVariantContext(targetType.pattern)) {
                    // This spelling is an ordinary name in every instance. An
                    // expected type gained by substitution cannot make it a variant.
                    const auto before = result.diagnostics.size();
                    const auto value = resolved(entry, false, deferred);
                    dependentShortNames.insert(entry->range);
                    markDefinitionOperation(before, entry->range);
                    return value;
                }
            }
            if (auto constructed = variant(file, id, targetType)) return *constructed;
            if (const auto* path = std::get_if<PathExpr>(&syntax); path && path->segment.name) {
                if (const auto* base = std::get_if<ExprID>(&path->base)) {
                    const auto* name = std::get_if<NameExpr>(&ast(file).exprs[base->index].syntax);
                    if (name && name->compiler && name->name && !identity(use(file, id)))
                        return fail(node.source, "type.compiler-item", "The compiler does not provide "
                            + diagnosticCode(std::string(interner.text(name->name->symbol)) + ":" + std::string(interner.text(path->segment.name->symbol))) + " in this form.");
                }
            }
            if (const auto* entry = use(file, id)) {
                if (entry->target.binding) {
                    record(file, id).packElement = selectedPackElement(*entry);
                    if (const auto value = valueBinding(entry); value != deferred) {
                        if (result.table[value].form == TypeForm::ValueArgument) setConstant(file, id, value);
                        record(file, id).builtin = "comptime-value";
                        return result.table[value].parts.front();
                    }
                }
                const auto value = bindingValue(*entry, context == ExpressionUse::Projection);
                if (value != deferred) {
                    setConstant(file, id, value);
                    if (const auto* ref = identity(entry); ref && index.files.at(ref->file)->compilerProvided)
                        record(file, id).builtin = "comptime-value";
                }
            }
            if (const auto* ref = identity(use(file, id))) {
                record(file, id).target = *ref;
                if (const auto* c = index.cImports.external(*ref); c && c->variadic && context != ExpressionUse::Callee)
                    return fail(
                        node.source, "type.c-variadic-value", "A variadic C function can only be called directly.",
                        {}, {{index.cImports.origins.at({ref->file, ref->declaration.index}), "C declaration"}}
                    );
                if (const auto found = owners.find({ref->file, ref->declaration.index}); found != owners.end()) {
                    const auto& members = index.members.at(found->second);
                    const auto* entry = use(file, id);
                    if (entry && entry->name && !memberVisible(members, *entry->name, node.source))
                        return fail(node.source, "type.private-field", "This member is private here.");
                }
            }
            return functionValue(file, id, resolved(use(file, id), false, expected), context);
        }

        inline ID inferLambda(FileID file, ExprID id, const LambdaExpr& lambda) {
            const auto& node = ast(file).exprs[id.index];
            auto callable = signature(file, lambda.result, lambda.parameters, TypeForm::Closure, deferred, SignatureSource::Lambda);
            if (callable == error || callable == deferred) return callable;
            auto pattern = current ? callablePattern(file, lambda.result, lambda.parameters, callable) : callable;
            if (!lambda.captures.items.empty()) {
                auto shape = result.table[callable];
                auto symbolic = result.table[pattern];
                for (const auto& capture : lambda.captures.items) {
                    auto declared = capture.type ? type(file, *capture.type) : inferred;
                    if (capture.type) checker().checkVoidStorage(file, *capture.type, declared, "capture");
                    auto value = deferred;
                    const bool deduced = result.table.valueType(declared) == inferred;
                    auto original = capture.type ? writtenPattern(file, *capture.type, declared) : inferred;
                    if (capture.initializer) {
                        value = expression(file, *capture.initializer, {declared, original});
                        if (deduced) original = expressionPattern(file, *capture.initializer);
                    }
                    else if (capture.name) {
                        const auto& uses = names.at(file).uses;
                        auto it = std::ranges::find_if(uses, [&](const auto& u) { return u.node == ASTRef{id} && u.range.begin == capture.name->at.source.begin; });
                        if (it != uses.end()) {
                            value = resolved(&*it, false, deferred);
                            if (deduced) original = bindingPattern(&*it, value);
                        }
                    }
                    const bool mut = capture.type && writtenMutableType(file, *capture.type);
                    const auto binding = bindingType({deduced ? value : declared, original}, mut);
                    shape.captures.push_back(binding.type);
                    symbolic.captures.push_back(binding.pattern);
                    bind(capture.name, binding);
                    if (!deduced && capture.type) rememberStorageBinding(capture.name, *capture.type);
                    else if (capture.initializer) rememberStorageBinding(capture.name, *capture.initializer);
                }
                callable = result.table.intern(std::move(shape));
                pattern = result.table.intern(std::move(symbolic));
            }
            if (current) local.expressionPatterns[patternSite(file, id.index)] = pattern;
            const bool selected = !cursorBody || (cursorBody->extent && cursorBody->extent->file == file &&
                cursorBody->extent->begin <= node.source.begin && node.source.end <= cursorBody->extent->end);
            const auto& parts = result.table[callable].parts;
            const auto& patterns = result.table[pattern].parts;
            for (std::size_t i = 0; i < lambda.parameters.items.size(); ++i) {
                const auto& param = lambda.parameters.items[i];
                const Expected parameter{parts[i + 1], patterns[i + 1]};
                bind(param.name, bindingType(parameter, mutableParameter(file, param)));
                if (param.type) rememberStorageBinding(param.name, *param.type);
                for (auto value : param.defaults) checkDefault(file, value, parameter);
            }
            const auto saved = std::exchange(wrapping, false);
            const auto* block = std::get_if<StmtID>(&lambda.body);
            const auto output = block ? generatorType(file, *block, {parts.front(), patterns.front()}, lambda.parameters)
                : GeneratorType{{parts.front(), patterns.front()}, {}};
            const auto savedYield = std::exchange(yielding, output.yielded);
            const auto savedReturn = std::exchange(returnType, output.returned.type);
            auto savedControls = std::exchange(controls, {});
            const auto outerOperandExits = operandExits.size();
            const auto savedPattern = std::exchange(returnPattern, output.returned.pattern);
            auto* savedDefault = std::exchange(evaluatingDefault, nullptr);
            const auto outerReturn = std::exchange(mayReturn, false);
            const auto outerReachable = std::exchange(reachable, true);
            if (selected && block) {
                const auto at = ast(file).stmts[block->index].source;
                const auto fallsThrough = checker().statement(file, *block, returnType);
                if (fallsThrough && returnType.index > inferred.index && result.table[returnType].name != "void" && !index.files.at(file)->hasError(at))
                    fail(closing(at), "type.return-path", "The end of this function is reachable without a return value.");
            } else if (selected) expression(file, std::get<ExprID>(lambda.body), {returnType, returnPattern});
            yielding = savedYield;
            operandExits.resize(outerOperandExits);
            mayReturn = outerReturn;
            reachable = outerReachable;
            returnPattern = savedPattern;
            evaluatingDefault = savedDefault;
            wrapping = saved;
            controls = std::move(savedControls);
            returnType = savedReturn;
            if (lambda.captures.items.empty()) {
                SemanticType function{TypeForm::ValueArgument, {}, {callable}};
                ConstantFunction target{file, id.index, true};
                target.expansion = expansionContext().path;
                if (current && currentID < result.instances.size() && &result.instances[currentID] == current && current->contains(node.source))
                    target.instance = currentID;
                function.function = target;
                TypeTable::FunctionSpelling display{};
                for (const auto& parameter : lambda.parameters.items)
                    display.parameters.emplace_back(parameter.name ? interner.text(parameter.name->symbol) : std::string_view{});
                result.table.constantFunctions.try_emplace(target, std::move(display));
                record(file, id).constantValue = result.table.intern(std::move(function));
            }
            return callable;
        }

        inline std::vector<ID> definitionSliceTraits(FileID file, ID owner) {
            std::vector<ID> constraints;
            if (!checkingDefinitions || !current || current->source.file != file || result.table[owner].form != TypeForm::Parameter)
                return constraints;
            const auto& syntax = ast(file).decls[current->declaration.index].syntax;
            const auto* function = std::get_if<FunctionDecl>(&syntax);
            const auto* op = std::get_if<OperatorDecl>(&syntax);
            if (!function && !op) return constraints;
            const auto add = [&](this const auto& add, ID trait) -> void {
                const auto& shape = result.table[trait];
                if (shape.form == TypeForm::Trait && std::ranges::find(constraints, trait) == constraints.end()) constraints.push_back(trait);
                if (shape.form == TypeForm::TraitCombination && shape.name == "&")
                    for (auto part : shape.parts) add(part);
            };
            const auto& parameters = function ? function->comptimeParameters : op->comptimeParameters;
            if (parameters) for (const auto& param : parameters->items) {
                if (param.name && param.constraint && global.bindings.contains({file, param.name->at.source.begin})
                    && global.bindings.at({file, param.name->at.source.begin}) == owner) add(type(file, *param.constraint));
            }
            const auto& clause = function ? function->condition : op->condition;
            const auto condition = [&](this const auto& condition, ExprID id) -> void {
                const auto& syntax = ast(file).exprs[ungroup(file, id).index].syntax;
                if (const auto* binary = std::get_if<BinaryExpr>(&syntax); binary && interner.text(binary->operation) == "&&") {
                    condition(binary->left);
                    condition(binary->right);
                } else if (const auto* query = std::get_if<TraitQueryExpr>(&syntax)) {
                    if (const auto* expr = std::get_if<ExprID>(&query->subject); expr && !checker().namesType(file, *expr)) return;
                    if (typeArgument(file, query->subject) == owner) add(traitOperand(file, query->trait));
                }
            };
            if (clause) condition(clause->expression);
            return constraints;
        }

        inline ID inferIndex(FileID file, ExprID id, const IndexExpr& subscript, Expected targetType, ExpressionUse context) {
            const auto& node = ast(file).exprs[id.index];
            const auto expected = targetType.type;
            const auto* base = operandName(file, subscript.operand);
            const auto pack = packBinding(base);
            if (result.table.knownPackLength(pack)) {
                const auto index = packIndex(file, subscript, pack);
                if (!index) return error;
                record(file, id).packElement = *index;
                const auto pattern = bindingPattern(base, pack);
                if (result.table[pattern].form == TypeForm::Pack && *index < result.table[pattern].parts.size())
                    local.expressionPatterns[patternSite(file, id.index)] = result.table.valueType(result.table[pattern].parts[*index]);
                const auto element = result.table[pack].parts[*index];
                if (result.table[element].form == TypeForm::ValueArgument) {
                    setConstant(file, id, element);
                    record(file, id).builtin = "comptime-value";
                    return result.table[element].parts.front();
                }
                record(file, subscript.operand).packElement = *index;
                record(file, subscript.operand).type = result.table.valueType(element);
                return result.table.valueType(element);
            }
            const auto declared = declaredComptimePack(base);
            if (const auto& value = result.table[declared]; value.form == TypeForm::ValueParameter) {
                const auto usize = result.table.primitive("usize");
                const auto index = constantExpression(file, subscript.index, fixedType(usize));
                if (index == error) return error;
                if (subscript.slice || (concreteType(index) && (!integerType(index) || !result.table[index].name.starts_with('u'))))
                    return fail(ast(file).exprs[subscript.index.index].source, "type.pack-index", "A parameter pack index must be an unsigned compile-time value.");
                return specializeBinding(value.parts.front(), base->range);
            }
            const auto container = expression(file, subscript.operand, fixedType(deferred), false, ExpressionUse::Projection);
            const auto& shape = result.table[container];
            if (container == error) return error;
            if (shape.form == TypeForm::Pack) {
                const auto index = packIndex(file, subscript, container);
                if (!index) return error;
                auto& field = record(file, ungroup(file, subscript.operand));
                if (!field.target) return deferred;
                field.target->fieldElement = *index;
                const auto element = shape.parts[*index];
                field.type = result.table.valueType(element);
                record(file, subscript.operand).type = field.type;
                record(file, id).builtin = "field-element";
                if (context != ExpressionUse::Projection && !projectionAccess(file, subscript.operand, context == ExpressionUse::MutablePlace)) return error;
                return field.type;
            }
            if (shape.form == TypeForm::TraitImplementation)
                return fail(node.source, "type.operator-operand", "A trait implementation object cannot be indexed.");
            if (shape.form == TypeForm::Nullable) return fail(node.source, "type.nullable-pointer", "Unwrap the nullable pointer before indexing.");
            if (shape.form != TypeForm::Array && shape.form != TypeForm::Slice && shape.form != TypeForm::Pointer) {
                if (shape.name == "^") return container;
                const auto constraints = subscript.slice ? definitionSliceTraits(file, container) : std::vector<ID>{};
                if (container == deferred || (shape.form == TypeForm::Parameter && constraints.empty())) {
                    if (checkingDefinitions && shape.form == TypeForm::Parameter && !subscript.slice) {
                        auto argument = unboundOperand();
                        argument.pattern = container;
                        if (expression(file, subscript.index, argument) == error) return error;
                    }
                    return deferred;
                }
                const auto usize = result.table.primitive("usize");
                const auto key = !subscript.slice && argumentKind(file, subscript.index) == ArgumentKind::Typed
                    ? probeOperand(file, subscript.index, ExpressionUse::Index) : std::nullopt;
                if (key == error) return error;
                const auto form = result.table[key.value_or(deferred)].form;
                if (form == TypeForm::TraitImplementation) return fail(node.source, "type.operator-operand", "A trait implementation object cannot be an index.");
                if (checkingDefinitions && key && (*key == deferred || form == TypeForm::Parameter)) return deferred;
                const bool slice = subscript.slice || form == TypeForm::Range || form == TypeForm::InclusiveRange;
                const auto lookup = [&](std::string_view name, std::size_t count) -> OperatorMatch {
                    if (constraints.empty()) return lookupOperator(node.source, container, name, count, 0);
                    OperatorMatch match{};
                    for (auto trait : constraints) {
                        const auto& operators = traits.at(*result.table[trait].declaration).operators;
                        if (auto ref = findOperator(operators, name, count, 0, deferred, container, trait)) {
                            if (match.ref) return {{}, true};
                            match = {ref, false, trait};
                        }
                    }
                    return match;
                };
                if (slice && targetType.operandProbe) {
                    const auto mutableSlice = lookup("[..]!", 2);
                    if (mutableSlice.failed) return error;
                    if (mutableSlice.ref || mutableSlice.ambiguous) {
                        operandNeedsContext = true;
                        return deferred;
                    }
                }
                const auto& want = result.table[expected];
                if (checkingDefinitions && slice && want.form == TypeForm::Parameter) return deferred;
                const bool mut = slice ? want.form == TypeForm::Slice && result.table[want.parts.front()].form == TypeForm::Mutable : context == ExpressionUse::MutablePlace;
                if (context != ExpressionUse::Projection && !projectionAccess(file, subscript.operand, mut)) return error;
                const auto name = slice ? (mut ? "[..]!" : "[..]") : (mut ? "[]!" : "[]");
                auto match = lookup(name, 2);
                if (match.failed) return error;
                if (!match.ref && !slice && context == ExpressionUse::Projection)
                    match = lookupOperator(node.source, container, "[]!", 2, 0);
                if (match.failed) return error;
                if (match.ambiguous) return fail(node.source, "type.ambiguous-operator", "More than one visible trait supplies this indexing operator.");
                if (match.ref) {
                    auto argument = key;
                    if (slice) {
                        if (expression(file, subscript.index, fixedType(usize), false, ExpressionUse::Index) == error) return error;
                        argument = result.table.wrap(TypeForm::Range, usize);
                    }
                    const auto sig = constraints.empty() ? indexOperatorSignature(file, id, match, container, subscript.index, argument, slice)
                        : traitSignature(*match.ref, container, match.trait);
                    if (sig == error) return error;
                    const auto& signature = result.table[sig];
                    if (signature.parts.size() != 3) return deferred;
                    const auto& ret = result.table[signature.parts.front()];
                    if (ret.form != (slice ? TypeForm::Slice : TypeForm::Pointer))
                        return fail(node.source, "type.index-result", "An index operator must return a pointer and a slice operator must return a slice.");
                    if (slice) {
                        const auto* range = std::get_if<RangeExpr>(&ast(file).exprs[ungroup(file, subscript.index).index].syntax);
                        auto& checked = record(file, id);
                        checked.rangeType = result.table.wrap(TypeForm::Range, usize);
                        if (range && !range->last) {
                            auto end = lookup("..", 1);
                            if (end.failed) return error;
                            if (end.ambiguous) return fail(node.source, "type.ambiguous-operator", "More than one visible trait supplies this end operator.");
                            if (!end.ref) {
                                if (checkingDefinitions && !concreteType(container)) return deferred;
                                return fail(node.source, "type.slice-end", "Declare `usize op..(self)` in " + diagnosticCode(result.table.spelling(container))
                                    + " to leave out the right bound of a slice.");
                            }
                            const auto& op = operatorDecl(*end.ref);
                            if (invalidEndOperators.contains(op.operation.nameSource())) {
                                explainFailure();
                                return error;
                            }
                            if (checkingDefinitions && !concreteType(container) && op.condition) return deferred;
                            const auto sig = checkingDefinitions && !concreteType(container)
                                ? traitSignature(*end.ref, container, end.trait) : selectOperator(file, id, end, container, 0);
                            if (sig.index <= inferred.index) return sig;
                            if (!validateEndOperator(*end.ref, result.table[sig].parts.front())) {
                                explainFailure();
                                return error;
                            }
                            checked.sliceEndOperator = end.ref;
                            checked.sliceEndInstance = end.instance;
                            checked.sliceEndTrait = end.trait;
                        }
                    }
                    record(file, id).target = match.ref;
                    record(file, id).trait = match.trait;
                    record(file, id).instance = match.instance;
                    record(file, id).provisionalIndex = checkingDefinitions && !slice && context == ExpressionUse::Projection;
                    if (!targetType.operandProbe && context != ExpressionUse::Projection)
                        requireExpression(file, subscript.index, record(file, subscript.index).type);
                    return slice ? signature.parts.front() : result.table.valueType(ret.parts.front());
                }
                if (hasCompoundHole(container)) {
                    if (expression(file, subscript.index, unboundOperand(), false, ExpressionUse::Index) == error) return error;
                    explainFailure();
                    return deferred;
                }
                return fail(node.source, "type.index", "This value cannot be indexed or sliced.");
            }
            const bool pointer = shape.form == TypeForm::Pointer;
            const auto& want = result.table[expected];
            const bool mutableSlice = want.form == TypeForm::Slice && result.table[want.parts.front()].form == TypeForm::Mutable;
            if (pointer && pointerAccess(container, node.source) == error) return error;
            if (!pointer && !checkObjectSize(shape.form == TypeForm::Array ? container : shape.parts.front(), node.source)) return error;
            const auto offset = pointer ? deferred : result.table.primitive("usize");
            const auto key = expression(file, subscript.index, fixedType(offset), false, ExpressionUse::Index);
            if (key == error || result.table[key].name == "^") return key;
            const auto form = result.table[key].form;
            const bool slice = subscript.slice || form == TypeForm::Range || form == TypeForm::InclusiveRange;
            if (slice && shape.form == TypeForm::Array && targetType.operandProbe && mutableStorage(file, subscript.operand)) {
                operandNeedsContext = true;
                return deferred;
            }
            const bool writeArray = shape.form == TypeForm::Array && (slice ? mutableSlice : context == ExpressionUse::MutablePlace);
            if (context != ExpressionUse::Projection && !projectionAccess(file, subscript.operand, writeArray)) return error;
            auto element = shape.parts.front();
            const auto sequence = pointer ? std::nullopt : record(file, subscript.operand).constantValue;
            const auto length = shape.form == TypeForm::Slice && sequence
                ? std::optional{result.table[*sequence].elements.size()} : shape.length;
            if (slice) {
                if (const auto* range = std::get_if<RangeExpr>(&ast(file).exprs[ungroup(file, subscript.index).index].syntax)) {
                    if (!targetType.operandProbe && context != ExpressionUse::Projection)
                        for (auto endpoint : {range->first, range->last})
                            if (endpoint) requireExpression(file, *endpoint, record(file, *endpoint).type);
                    if (pointer && !range->last) return fail(node.source, "type.slice-end", "A pointer slice needs an explicit upper bound.");
                    if (pointer) {
                        for (const auto endpoint : {range->first, range->last}) {
                            if (!endpoint) continue;
                            const auto& checked = record(file, *endpoint);
                            const auto effective = checked.conversions.empty() ? checked.type : checked.conversions.back().target;
                            if (integerType(effective) && !pointerOffset(file, *endpoint, effective)) return error;
                        }
                    }
                    const auto start = range->first ? record(file, *range->first).constantBits : std::optional<std::uint64_t>{0};
                    const auto end = range->last ? record(file, *range->last).constantBits : length;
                    if (!pointer && !shortCircuited && range->inclusive && end == UINT64_MAX)
                        return fail(node.source, "type.slice-range", "The exclusive upper bound would overflow `usize`.");
                    const bool outside = length && ((start && *start > *length)
                        || (end && (*end > *length || (range->inclusive && *end == *length))));
                    const bool reversed = start && end && *start > *end && (!range->inclusive || *start - *end > 1);
                    if (!pointer && !shortCircuited && (outside || reversed))
                        return fail(node.source, "type.slice-range", "These constant slice bounds are out of range.");
                }
                if (shape.form == TypeForm::Array && mutableSlice && mutableStorage(file, subscript.operand))
                    element = result.table.wrap(TypeForm::Mutable, element);
                return result.table.wrap(TypeForm::Slice, element);
            }
            if (key == deferred) return deferred;
            if (!integerType(key)) return fail(node.source, "type.index", "An index must be an integer.");
            if (pointer && !pointerOffset(file, subscript.index, key)) return error;
            const auto value = record(file, subscript.index).constantBits;
            if (length && value && *value >= *length) {
                if (!shortCircuited) return fail(node.source, "type.index-bounds", shape.form == TypeForm::Slice
                    ? "The index exceeds the slice bounds." : "The index exceeds the array bounds.");
                record(file, id).unevaluatedConstant = sequence.has_value();
                return element;
            }
            if (sequence && value && *value < result.table[*sequence].elements.size())
                setConstant(file, id, result.table[*sequence].elements.at(*value));
            if (sequence && record(file, subscript.index).unevaluatedConstant)
                record(file, id).unevaluatedConstant = true;
            if ((shape.form == TypeForm::Slice || pointer) && result.table[element].name == "void") {
                const auto& written = result.table[expressionPattern(file, subscript.operand)];
                record(file, id).writableVoidPointee = written.form == shape.form
                    && result.table[written.parts.front()].form == TypeForm::Mutable;
            }
            return element;
        }

        inline ID inferMember(FileID file, ExprID id, const MemberExpr& member, ExpressionUse context) {
            const auto& node = ast(file).exprs[id.index];
            if (!member.member.name && !member.handle) explainFailure();
            const auto owner = expression(file, member.operand, fixedType(deferred), false, member.dereference ? ExpressionUse::Value : ExpressionUse::Projection);
            const auto part = memberType(file, id, owner, member);
            if (result.table[part].form == TypeForm::Pack && context != ExpressionUse::Projection)
                return fail(node.source, "type.pack-use", "Expand, index, iterate or query this field pack.");
            if (record(file, id).builtin == "toBits") {
                if (member.member.arguments) return fail(node.source, "type.argument-count", "This method takes no compile-time arguments.");
                if (context != ExpressionUse::Callee) return fail(node.source, "type.float-bit-call", "Call this built-in method directly.");
            }
            if (part != error && memberValueError(file, id, member, context)) return error;
            if (!member.dereference && context != ExpressionUse::Projection && part != error) {
                const auto& checked = record(file, id);
                if (!checkingDefinitions || part != deferred || checked.target || context == ExpressionUse::MutablePlace) {
                    const bool mut = context == ExpressionUse::MutablePlace || checked.receiver == "self!";
                    if (!projectionAccess(file, member.operand, mut)) return error;
                }
            }
            const auto* fields = membersOf(owner);
            const auto value = record(file, member.operand).constantValue;
            const auto target = record(file, id).target;
            const auto form = result.table[owner].form;
            if (value && part != error && member.member.name && (form == TypeForm::Range || form == TypeForm::InclusiveRange)) {
                const auto word = interner.text(member.member.name->symbol);
                if (word == "start" || word == "end") setConstant(file, id, result.table[*value].elements.at(word == "end"));
            }
            if (value && target && fields && !fields->enumeration && !member.dereference && result.table[part].form != TypeForm::Pack) {
                const auto it = std::ranges::find_if(fields->fields, [&](const auto& f) { return f == *target; });
                if (it != fields->fields.end()) setConstant(file, id, result.table[*value].elements.at(it - fields->fields.begin()));
            }
            return part;
        }

        inline ID inferPostfix(FileID file, ExprID id, const PostfixExpr& postfix) {
            const auto& node = ast(file).exprs[id.index];
            const auto op = interner.text(postfix.operation);
            const auto value = expression(
                file,
                postfix.operand,
                fixedType(deferred),
                false,
                mutablePostfix(op) ? ExpressionUse::MutablePlace : ExpressionUse::Value
            );
            if (value == error || value == deferred || result.table[value].name == "^") return value;
            if (op == "!") {
                if (category(file, postfix.operand) == ValueCategory::Prvalue)
                    return fail(node.source, "type.prvalue-marker", "A prvalue already grants mutable access.");
                return value;
            }
            const auto& shape = result.table[value];
            if (op == "??") return shape.form == TypeForm::Nullable ? shape.parts.front() : fail(node.source, "type.null-unwrap", "Only nullable values can be unwrapped with `??`.");
            if (op == "++" || op == "--") {
                if (auto selected = operatorExpression(file, id, op, value)) return *selected;
                if (needsTypeInformation(value)) return deferred;
                if (!TypeTable::width(shape.name) || category(file, postfix.operand) != ValueCategory::Place)
                    return fail(node.source, "type.increment", "Increment and decrement require a numeric place.");
                return result.table.primitive("void");
            }
            return deferred;
        }

        inline ID inferPrefix(FileID file, ExprID id, const PrefixExpr& prefix, Expected targetType, ExpressionUse context, LiteralEvaluator& constants) {
            const auto& node = ast(file).exprs[id.index];
            const auto expected = targetType.type;
            const auto op = interner.text(prefix.operation);
            if (op == "dup") return expression(file, prefix.operand, targetType);
            if (op == "&") {
                auto value = expression(file, prefix.operand);
                if (result.table[value].name == "^") return value;
                if (value != error && value != deferred && category(file, prefix.operand) != ValueCategory::Place)
                    return fail(node.source, "type.address-place", "Taking an address requires a place.");
                const auto* post = std::get_if<PostfixExpr>(&ast(file).exprs[ungroup(file, prefix.operand).index].syntax);
                if (post && interner.text(post->operation) == "!") value = result.table.wrap(TypeForm::Mutable, value);
                const auto pointer = result.table.wrap(TypeForm::Pointer, value);
                if (pointer.index > inferred.index) if (auto place = staticPlace(file, prefix.operand)) {
                    SemanticType address{TypeForm::ValueArgument, {}, {pointer}};
                    address.address = std::move(place);
                    record(file, id).constantValue = result.table.intern(std::move(address));
                }
                return pointer;
            }
            if (op == "*") {
                record(file, id).writableVoidPointee = false;
                const auto pointer = expression(file, prefix.operand);
                if (pointer == error || result.table[pointer].name == "^") return pointer;
                const auto& shape = result.table[pointer];
                if (shape.form == TypeForm::Nullable) return fail(node.source, "type.nullable-pointer", "Unwrap the pointer before dereferencing it.");
                if (result.table.pointedTrait(pointer) != deferred)
                    return fail(node.source, "type.trait-dereference", "A trait pointer only supports member access with `->`.");
                if (shape.form == TypeForm::Pointer) {
                    const auto pointee = shape.parts.front();
                    if (result.table[result.table.valueType(pointee)].name == "void") {
                        const auto pattern = expressionPattern(file, prefix.operand);
                        if (pattern == pointer)
                            return fail(node.source, "type.void-dereference", "Convert a `void*` to a pointer to a concrete type before dereferencing it.");
                        const auto& symbolic = result.table[result.table.valueType(pattern)];
                        record(file, id).writableVoidPointee = symbolic.form == TypeForm::Pointer
                            && result.table[symbolic.parts.front()].form == TypeForm::Mutable;
                    }
                    return valueTypeAt(pointee, node.source);
                }
                return needsTypeInformation(pointer) ? deferred : fail(node.source, "type.dereference", "Dereferencing requires a pointer.");
            }
            if (op == "~") {
                const bool marker = context == ExpressionUse::Consuming;
                const auto value = expression(file, prefix.operand);
                if (value == error || result.table[value].name == "^") return value;
                if (category(file, prefix.operand, marker) == ValueCategory::Prvalue)
                    return fail(node.source, "type.void-place", marker ? "The `~` marker requires a named place." : "Voiding requires a place.");
                return marker ? value : result.table.primitive("void");
            }
            if (op == "!") {
                const auto type = expression(file, prefix.operand);
                if (integerType(type) || result.table[type].name == "bool")
                    record(file, id).unevaluatedConstant = record(file, prefix.operand).unevaluatedConstant;
                if (integerType(type)) {
                    const auto bits = record(file, prefix.operand).constantBits;
                    if (bits) record(file, id).constantBits = ~*bits & IntegerValue{TypeTable::width(result.table[type].name), false}.mask();
                }
                const auto& name = result.table[type].name;
                if (name == "bool") {
                    if (const auto bits = record(file, prefix.operand).constantBits) record(file, id).constantBits = !*bits;
                    return type;
                }
                if (type == error) return error;
                if (result.table[type].form == TypeForm::TraitImplementation || result.table[type].form == TypeForm::Nullable) {
                    if (auto bits = knownCondition(file, prefix.operand)) record(file, id).constantBits = !*bits;
                    return result.table.primitive("bool");
                }
                if (TypeTable::width(name) && !name.starts_with('f')) return type;
                if (auto value = operatorExpression(file, id, op, type)) return *value;
                return condition(file, prefix.operand, type);
            }
            if (op == "+" || op == "-") {
                if (op == "-") if (auto suffix = constants.signedSuffix(prefix.operand); !suffix.empty())
                    return constants.number(id, expected, suffix);
                auto value = expression(file, prefix.operand);
                const auto& shape = result.table[value];
                if (value == error) return error;
                if (auto selected = operatorExpression(file, id, op, value)) return *selected;
                if (!TypeTable::width(shape.name)) {
                    if (value == deferred || shape.form == TypeForm::Parameter) return deferred;
                    if (shape.name == "^") return value;
                    return fail(node.source, "type.unary-operator", "This unary operator requires a numeric operand.");
                }
                if (op == "-" && shape.name.front() == 'u')
                    return fail(node.source, "type.unsigned-negation", "Unary minus requires a signed integer or floating-point operand.");
                if (auto bits = record(file, prefix.operand).constantBits; bits && integerType(value)) {
                    IntegerValue integer{TypeTable::width(shape.name), shape.name.starts_with('i')};
                    if (op == "-" && *bits == integer.sign() && !wrapping)
                        return constantOperationFailure(file, id, value, "type.integer-operation", "This constant negation exceeds its integer range.");
                    record(file, id).constantBits = op == "-" ? (std::uint64_t{0} - *bits) & integer.mask() : *bits;
                }
                else if (bits && shape.name.starts_with('f')) {
                    const auto sign = std::uint64_t{1} << (TypeTable::width(shape.name) - 1);
                    record(file, id).constantBits = op == "-" ? *bits ^ sign : *bits;
                }
                record(file, id).unevaluatedConstant = record(file, prefix.operand).unevaluatedConstant;
                return value;
            }
            return deferred;
        }
    };
} // namespace AOO::Frontend