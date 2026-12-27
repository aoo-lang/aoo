#pragma once

#include "ExpressionOperands.hpp"
#include "IntegerCoverage.hpp"

namespace AOO::Frontend {
    template<typename Derived>
    struct ExpressionChecker : ExpressionOperands<TypeChecker> {
        using ExpressionOperands<TypeChecker>::ExpressionOperands;

    protected:
        inline Derived& checker() { return static_cast<Derived&>(*this); }

        struct BranchChoice {
            std::optional<bool> known;
            bool pending = false;
        };

        inline ID infer(FileID file, ExprID id, Expected targetType, ExpressionUse context) {
            const auto expected = targetType.type;
            const auto& node = ast(file).exprs[id.index];
            const auto& syntax = node.syntax;
            if (std::holds_alternative<ErrorExpr>(syntax)) return error;
            if (targetType.operandProbe) {
                const auto kind = argumentKind(file, id);
                if (kind == ArgumentKind::Contextual || kind == ArgumentKind::Quoted) {
                    operandNeedsContext = true;
                    return deferred;
                }
            }
            auto constants = literals(file);
            if (const auto* literal = std::get_if<LiteralExpr>(&syntax)) {
                const auto token = interner.text(literal->spelling);
                const auto kind = literal->tokenKind;
                if (kind == TokenKind::Integer || kind == TokenKind::Float)
                    return constants.number(id, expected, NumericLiteral(token, kind == TokenKind::Float).suffix);
                if (kind == TokenKind::String || kind == TokenKind::Character)
                    return LiteralTyper{result.table, result.diagnostics, node.source, record(file, id), expressionError}
                        .quoted(token, kind == TokenKind::Character,
                            kind == TokenKind::String && expected == deferred ? targetType.stringLiteral : expected);
                if (token == "void") {
                    if (result.table[expected].name == "void") {
                        setConstant(file, id, result.table.intern({TypeForm::ValueArgument, {}, {expected}}));
                        return expected;
                    }
                    if (result.table[expected].form == TypeForm::Nullable) {
                        record(file, id).constantBits = 0;
                        return expected;
                    }
                    if ((expected == deferred && (targetType.allowUntyped || evaluatingDefault))
                        || result.table[expected].form == TypeForm::Parameter) return deferred;
                    return fail(node.source, "type.null-context", "The `null` value requires a nullable pointer or closure type.");
                }
                if (token == "true" || token == "false") record(file, id).constantBits = token == "true";
                return resolved(use(file, id), false, expected);
            }
            if (const auto* query = std::get_if<TraitQueryExpr>(&syntax)) return traitQuery(file, id, *query, context);
            if (constants.matches(id)) return constants.number(id, expected);
            if (std::holds_alternative<FormatExpr>(syntax))
                return fail(node.source, "type.formatted-argument", "A formatted string can only be a positional argument of a call.");
            if (const auto* path = std::get_if<PathExpr>(&syntax)) {
                const auto* base = operandName(file, path->base);
                if (possibleFieldPack(base) && !base->expansion && path->segment.name && interner.text(path->segment.name->symbol) == "len") {
                    if (const auto* expr = std::get_if<ExprID>(&path->base)) {
                        const auto pack = memberPack(file, ungroup(file, *expr));
                        if (pack == error) return error;
                        if (result.table[pack].form == TypeForm::Pack) {
                            record(file, id).builtin = "pack-length";
                            record(file, id).constantBits = result.table[pack].parts.size();
                            return result.table.primitive("usize");
                        }
                    }
                }
                if (base && base->target.kind == "pack" && !base->expansion) return packLength(file, path->base, path->segment, &record(file, id));
            }
            if (std::holds_alternative<NameExpr>(syntax) || std::holds_alternative<PathExpr>(syntax))
                return inferName(file, id, targetType, context);
            if (const auto* group = std::get_if<GroupExpr>(&syntax)) {
                if (selectedVariantSyntax(file, id)) if (const auto selected = variant(file, id, targetType)) return *selected;
                const auto value = expression(file, group->expression, targetType, false, context);
                const auto& inner = record(file, group->expression);
                auto& outer = record(file, id);
                if (context == ExpressionUse::Callee) outer = inner;
                else {
                    outer.constantBits = inner.constantBits;
                    outer.constantValue = inner.constantValue;
                    outer.unevaluatedConstant = inner.unevaluatedConstant;
                }
                return value;
            }
            if (const auto* call = std::get_if<CallExpr>(&syntax)) {
                const auto actual = checker().callType(file, id, *call, targetType);
                if (actual.index > inferred.index && !targetType.operandProbe && !targetType.allowUntyped) {
                    const auto& selected = record(file, id);
                    const auto callee = ungroup(file, call->callee);
                    if (selected.builtin.empty() && !selected.dispatchSlot)
                        requireExpression(file, callee, record(file, callee).type, RequiredOperation::CallTarget);
                    if (selected.target && !selected.instance && !selected.dispatchSlot) {
                        const Site site{selected.target->file, selected.target->declaration.index};
                        const auto enclosing = owners.find(site);
                        if (generics.contains(site) || (enclosing != owners.end() && typeParameters.contains(enclosing->second)
                            && std::holds_alternative<FunctionDecl>(syntaxOf(*selected.target))))
                            requireExpression(file, id, deferred, RequiredOperation::CallTarget);
                    }
                }
                return actual;
            }
            if (const auto* lambda = std::get_if<LambdaExpr>(&syntax))
                return inferLambda(file, id, *lambda);
            if (const auto* iteration = std::get_if<IterationExpr>(&syntax)) {
                const auto& wanted = result.table[expected];
                const bool mutableItem = wanted.form == TypeForm::Iterator
                    && result.table[wanted.parts.front()].form == TypeForm::Pointer
                    && result.table[result.table[wanted.parts.front()].parts.front()].form == TypeForm::Mutable;
                return iteratorType(file, iteration->operand, expression(file, iteration->operand), mutableItem, expected);
            }
            if (const auto* folded = std::get_if<FoldExpr>(&syntax))
                return valueFold(file, id, *folded, targetType, context);
            if (const auto* binary = std::get_if<BinaryExpr>(&syntax))
                return binaryType(file, id, binary->left, binary->right, interner.text(binary->operation));
            if (const auto* range = std::get_if<RangeExpr>(&syntax)) {
                const auto& shape = result.table[expected];
                const bool contextual = shape.form == TypeForm::Range || shape.form == TypeForm::InclusiveRange;
                const auto bound = context == ExpressionUse::Index ? expected : contextual ? shape.parts.front() : deferred;
                const auto type = rangeType(file, *range, bound);
                const auto form = result.table[type].form;
                if (range->first && range->last && (form == TypeForm::Range || form == TypeForm::InclusiveRange)) {
                    const auto element = result.table[type].parts.front();
                    const auto first = knownValue(file, *range->first, element);
                    const auto last = knownValue(file, *range->last, element);
                    if (first != deferred && last != deferred) {
                        SemanticType value{TypeForm::ValueArgument, {}, {type}};
                        value.elements.append(first);
                        value.elements.append(last);
                        setConstant(file, id, result.table.intern(std::move(value)));
                    }
                }
                return type;
            }
            if (const auto* subscript = std::get_if<IndexExpr>(&syntax)) {
                if (const auto handle = reflectionHandle(file, id))
                    return handle->owner.index <= inferred.index ? handle->owner : reflectionValueError(node.source);
                return inferIndex(file, id, *subscript, targetType, context);
            }
            if (const auto* member = std::get_if<MemberExpr>(&syntax))
                return inferMember(file, id, *member, context);
            if (const auto* postfix = std::get_if<PostfixExpr>(&syntax))
                return inferPostfix(file, id, *postfix);
            if (const auto* prefix = std::get_if<PrefixExpr>(&syntax))
                return inferPrefix(file, id, *prefix, targetType, context, constants);
            if (const auto* cast = std::get_if<ConversionExpr>(&syntax)) return conversion(file, id, *cast, targetType);
            if (const auto* construct = std::get_if<ConstructionExpr>(&syntax)) {
                const auto firstDiagnostic = result.diagnostics.size();
                auto target = typeArgument(file, construct->constructor);
                if (target == error && result.diagnostics.size() == firstDiagnostic + 1
                    && result.diagnostics.back().code == "type.name-category") {
                    const auto base = operandRange(file, construct->constructor);
                    const auto list = ast(file).exprs[construct->initializer.index].source;
                    const auto source = index.files.at(file)->sourceBytes;
                    const auto* name = operandName(file, construct->constructor);
                    if ((!name || name->target.kind != "module") && base.end < list.begin && list.begin < source.size()
                        && source[list.begin] == '[' && source.substr(base.end, list.begin - base.end).find_first_of("\r\n") == source.npos) {
                        const SourceRange gap{file, base.end, list.begin};
                        result.diagnostics.pop_back();
                        if (std::ranges::none_of(result.diagnostics, [&](const Diagnostic& diagnostic) {
                            return diagnostic.code == "parse.postfix-adjacency" && diagnostic.range == gap;
                        })) result.diagnostics.push_back(postfixAdjacency(source, gap, "["));
                        const auto* operand = std::get_if<ExprID>(&construct->constructor);
                        const auto* init = std::get_if<InitializerExpr>(&ast(file).exprs[construct->initializer.index].syntax);
                        if (!operand || !init || init->items.size() != 1) return error;
                        const auto& item = init->items.front();
                        if (!item.value || item.repeat || item.useDefault || item.spread || item.expansion || !item.errors.empty())
                            return error;
                        record(file, id).recoveredIndex = IndexExpr{*operand, *item.value, false};
                        return inferIndex(file, id, *record(file, id).recoveredIndex, targetType, context);
                    }
                }
                const auto value = expression(file, construct->initializer, {target, writtenPattern(file, construct->constructor, target)});
                record(file, id).constantValue = record(file, construct->initializer).constantValue;
                return value;
            }
            if (const auto* init = std::get_if<InitializerExpr>(&syntax)) return initializer(file, id, *init, targetType);
            if (const auto* assign = std::get_if<AssignmentExpr>(&syntax)) {
                const auto op = interner.text(assign->operation);
                const auto left = expression(file, assign->left, fixedType(deferred), false, ExpressionUse::MutablePlace);
                if (left == error || result.table[left].name == "^") return left;
                if (left != deferred && category(file, assign->left) != ValueCategory::Place)
                    return fail(node.source, "type.assignment-place", "The left operand of an assignment must be a place.");
                if (left == deferred) return deferred;
                if (op == "=" || op == ":=") {
                    if (finalExpression(file, assign->right, {left, expressionPattern(file, assign->left)}) == error) return error;
                }
                else {
                    const auto value = binaryType(file, id, assign->left, assign->right, op.substr(0, op.size() - 1), left);
                    record(file, id).constantBits.reset();
                    if (value == error || value == deferred || result.table[value].name == "^") return value;
                    if (!result.table.accepts(left, value, false))
                        return fail(node.source, "type.mismatch", "The operator result cannot be assigned back to this place.");
                }
                return result.table.primitive("void");
            }
            if (const auto* test = std::get_if<ComparisonExpr>(&syntax)) return comparison(file, id, *test);
            if (const auto* match = std::get_if<MatchExpr>(&syntax)) {
                const auto source = expression(file, match->scrutinee, fixedType(deferred), false, ExpressionUse::Consuming);
                return matchType(file, id, match->body, {source, expressionPattern(file, match->scrutinee)}, targetType, context == ExpressionUse::Discarded, match->label);
            }
            if (const auto* unwrap = std::get_if<UnwrapExpr>(&syntax)) return unwrapType(file, id, *unwrap);
            if (const auto* branch = std::get_if<IfExpr>(&syntax)) {
                // At a generic declaration the condition has no concrete arguments yet.
                // Checking either arm here could diagnose code that all instances discard.
                if (evaluatingDefault && !current && dependsOnParameter(ast(file).exprs[branch->head.condition.index].source)) {
                    evaluatingDefault->pendingCondition = true;
                    return deferred;
                }
                const auto [known, pending] = checker().chooseBranch(file, node.source, branch->head, branch->thenBranch, branch->otherwise);
                if (pending) return deferred;
                if (checkingDefinitions && !known && expected.index <= inferred.index
                    && dependsOnParameter(ast(file).exprs[branch->head.condition.index].source) && !runtimeInput(file, branch->head.condition))
                    record(file, id).instanceSelectedBranch = true;
                controls.push_back({ControlKind::Value, branch->label, {id}, targetType});
                if (known) {
                    const auto chosen = *known ? branch->thenBranch : branch->otherwise;
                    const auto actual = branchType(file, chosen, targetType, false, context);
                    if (const auto* expr = std::get_if<ExprID>(&chosen)) {
                        setConstant(file, id, knownValue(file, *expr, actual));
                        record(file, id).unevaluatedConstant = record(file, *expr).unevaluatedConstant;
                        record(file, id).selectedBranch = *expr;
                    }
                    finishBranches(file, actual);
                    if (current && dependsOnParameter(ast(file).exprs[branch->head.condition.index].source)
                        && targetType.type.index <= inferred.index)
                        local.expressionPatterns[patternSite(file, id.index)] = deferred;
                    return actual;
                }
                const auto dependentDup = checkingDefinitions && evaluatingDupCondition
                    && !concreteType(evaluatingDupCondition->owner)
                    && dependsOnParameter(ast(file).exprs[branch->head.condition.index].source);
                const auto checkBranch = [&](const auto& arm) {
                    const auto previous = std::exchange(deferDependentDupQuery, deferDependentDupQuery || dependentDup);
                    const auto value = branchType(file, arm, targetType, false, context);
                    deferDependentDupQuery = previous;
                    return value;
                };
                const auto a = checkBranch(branch->thenBranch);
                const auto saved = std::exchange(runtimeElseIf, Site{file, bodyRange(file, branch->otherwise).begin});
                const auto b = checkBranch(branch->otherwise);
                runtimeElseIf = saved;
                const auto common = commonResult(node.source, a, b, expected);
                finishBranches(file, common);
                return common;
            }
            return deferred;
        }

        inline void finishBranches(FileID file, ID common) {
            const auto& frame = controls.back();
            if (common != deferred && common != inferred && common != error && result.table[common].name != "^") {
                if (current) if (const auto* target = std::get_if<ExprID>(&frame.target.node)) {
                    auto pattern = frame.expected.pattern;
                    if (frame.expected.type.index <= inferred.index) {
                        std::optional<ID> first;
                        for (auto expr : frame.values) {
                            const auto actual = record(file, expr).type;
                            if (result.table[actual].name == "^") continue;
                            const auto candidate = expressionPattern(file, expr);
                            if (!first) first = candidate;
                            else if (*first != candidate) first = deferred;
                        }
                        pattern = first.value_or(deferred);
                    }
                    local.expressionPatterns[patternSite(file, target->index)] = pattern;
                }
                for (auto expr : frame.values) {
                    auto& checked = record(file, expr);
                    if (checked.type != error && checked.expected == deferred && checked.type != common)
                        finish(file, expr, checked.type, common, false);
                }
            }
            controls.pop_back();
        }

        inline ID branchType(FileID file, BodySyntax body, Expected expected, bool discarded, ExpressionUse context = ExpressionUse::Value) {
            if (const auto* expr = std::get_if<ExprID>(&body)) {
                if (!discarded) controls.back().values.push_back(*expr);
                const auto use = discarded ? ExpressionUse::Discarded : ExpressionUse::Value;
                const auto actual = expression(file, *expr, discarded || expected.type == inferred ? fixedType(deferred) : expected, false, context == ExpressionUse::Index ? context : use);
                return convertedType(file, *expr, actual);
            }
            const auto stmt = std::get<StmtID>(body);
            const auto saved = controls.back();
            controls.back().exits = false;
            controls.back().value = deferred;
            bool normal = checker().statement(file, stmt, returnType);
            const auto branch = controls.back();
            controls.back().value = saved.value;
            controls.back().exits |= saved.exits;
            if (!discarded && normal) return fail(closing(ast(file).stmts[stmt.index].source), "type.branch-value", "A path through this block ends without a value.");
            if (!normal && !branch.exits) return result.table.primitive("^");
            return discarded ? result.table.primitive("void") : branch.value;
        }

        std::map<FileID, std::map<std::size_t, SourceRange>> patternInitializers;

        inline bool dependentPattern(SourceRange pattern) {
            if (dependsOnParameter(pattern)) return true;
            auto [entry, fresh] = patternInitializers.try_emplace(pattern.file);
            const auto& tree = ast(pattern.file);
            if (fresh) for (const auto& node : tree.decls) {
                if (const auto* vars = std::get_if<VariableDecl>(&node.syntax))
                    for (const auto& variable : vars->declarators) if (variable.name)
                        entry->second.emplace(variable.name->at.source.begin, tree.exprs[variable.initializer.index].source);
            }
            const auto& bindings = entry->second;
            const auto& uses = typedUses.at(pattern.file);
            std::set<std::size_t> visited;
            const auto depends = [&](this const auto& inspect, SourceRange expr) -> bool {
                if (dependsOnParameter(expr)) return true;
                auto it = std::ranges::lower_bound(uses, expr.begin, {}, [](const NameUse* use) { return use->range.begin; });
                for (; it != uses.end() && (*it)->range.begin < expr.end; ++it) {
                    const auto& target = (*it)->target;
                    if (target.status != NameStatus::Local || target.binding->file != expr.file) continue;
                    const auto binding = target.binding->begin;
                    if (const auto initializer = bindings.find(binding); initializer != bindings.end()
                        && visited.insert(binding).second && inspect(initializer->second)) return true;
                }
                return false;
            };
            return depends(pattern);
        }

        inline ID matchType(
            FileID file,
            ExprID id,
            const MatchBody& body,
            Expected scrutinee,
            Expected expected,
            bool discarded,
            std::optional<SpelledName> label,
            const std::vector<DeclarationRef>* failures = nullptr
        ) {
            const auto source = scrutinee.type;
            if (source == error || source == deferred || result.table[source].name == "^") return source;
            const auto* members = membersOf(source);
            if (members && !concreteType(source)) return deferred;
            const bool enumeration = members && members->enumeration;
            if ((!integerType(source) && !enumeration) || (enumeration && enumTag(*members) == result.table.primitive("void")))
                return fail(body.at.source, "type.match-source", "Match an integer or a tagged enum.");
            const bool unknownVariants = enumeration && !members->completeBody;
            std::set<std::size_t> remaining;
            if (enumeration) for (const auto& [name, target] : members->names) {
                if (target.kind != "variant") continue;
                if (!failures || std::ranges::any_of(*failures, [&](auto ref) { return ref == *identityOf(target); })) remaining.insert(name.index);
            }
            const auto variantCount = remaining.size();
            std::set<std::size_t> fixedVariants;
            const auto& name = result.table[source].name;
            const IntegerValue integer{enumeration ? 64 : TypeTable::width(name), !enumeration && name.starts_with('i')};
            IntegerCoverage coverage, fixedCoverage;
            bool exhaustive = unknownVariants, fixedExhaustive = false, valid = true, normal = false;
            ID answer = result.table.primitive("^");
            controls.push_back({discarded ? ControlKind::Statement : ControlKind::Value, label, {id}, expected});
            auto& patterns = record(file, id).patterns;
            patterns.clear();
            for (std::size_t i = 0; i < body.arms.size(); ++i) {
                const auto& arm = body.arms[i];
                if (arm.otherwise) {
                    if (fixedExhaustive || (!unknownVariants && enumeration && fixedVariants.size() == variantCount)) {
                        const auto count = result.diagnostics.size();
                        const auto start = arm.at.source.begin;
                        const SourceRange keyword{file, start, start + 4};
                        fail(keyword, "type.unreachable-pattern", "Earlier patterns already cover every value.");
                        markDefinitionOperation(count, keyword);
                    }
                    fixedExhaustive = exhaustive = true;
                }
                ID bound = deferred;
                if (!unknownVariants) for (auto pattern : arm.patterns) {
                    const auto& p = ast(file).patterns[pattern.index];
                    const bool dependent = dependentPattern(p.source);
                    const auto redundant = [&](const char* reason) {
                        const auto count = result.diagnostics.size();
                        fail(p.source, "type.unreachable-pattern", reason);
                        markDefinitionOperation(count, p.source);
                    };
                    const auto* item = std::get_if<OperandPattern>(&p.syntax);
                    if (!item) { valid = false; continue; }
                    auto expr = item->expression;
                    TypedPattern info{pattern, i};
                    if (enumeration) {
                        expr = ungroup(file, expr);
                        const auto* call = std::get_if<CallExpr>(&ast(file).exprs[expr.index].syntax);
                        const auto callee = call ? call->callee : item->expression;
                        const auto operand = ungroup(file, callee);
                        const auto* entry = use(file, operand);
                        std::optional<DeclarationRef> selection;
                        bool reflected = false, dependentVariant = dependent;
                        const auto direct = [&](Symbol name) -> std::optional<DeclarationRef> {
                            const auto found = members->names.find(name);
                            if (found == members->names.end() || found->second.kind != "variant") return {};
                            return *identityOf(found->second);
                        };
                        const auto* path = std::get_if<PathExpr>(&ast(file).exprs[operand.index].syntax);
                        if (path && entry && entry->name && (entry->target.kind == "variant" || entry->target.kind == "type-dependent")) {
                            const auto named = result.table.valueType(pathOwner(file, operand, *path));
                            if (named == error) { valid = false; continue; }
                            if (named == source || (genericDeclaration(named) && result.table[named].declaration == result.table[source].declaration))
                                selection = direct(*entry->name);
                        } else if (callee != operand) {
                            if (const auto handle = reflectionHandle(file, operand)) {
                                if (handle->owner == error) { valid = false; continue; }
                                if (handle->kind == HandleKind::Variant && handle->owner == source) {
                                    selection = handleMember(*handle);
                                    reflected = true;
                                    dependentVariant |= handle->binding.has_value() || (entry && entry->expansion);
                                }
                            }
                        } else if (entry && entry->name && std::holds_alternative<NameExpr>(ast(file).exprs[operand.index].syntax)) {
                            selection = direct(*entry->name);
                        }
                        if (!selection) {
                            fail(p.source, "type.variant-pattern", "Use a variant of the matched enum.");
                            valid = false;
                            continue;
                        }
                        const auto ref = *selection;
                        info.variant = ref;
                        if (failures && std::ranges::none_of(*failures, [&](auto item) { return item == ref; })) {
                            fail(p.source, "type.failure-pattern", "Only failure variants can be matched here.");
                            valid = false; continue;
                        }
                        const auto& v = variantItem(ref);
                        const auto symbol = v.name->symbol.index;
                        remaining.erase(symbol);
                        if (!dependentVariant && !fixedVariants.insert(symbol).second)
                            redundant("An earlier pattern already handles this variant.");
                        if (call) {
                            const auto payload = v.payload ? memberTypes(scrutinee, type(ref.file, *v.payload)) : fixedType(result.table.primitive("void"));
                            const auto* arg = call->arguments.items.size() == 1 ? &call->arguments.items.front() : nullptr;
                            const auto* binding = arg && arg->value && !arg->name && !arg->expansion
                                ? std::get_if<NameExpr>(&ast(file).exprs[arg->value->index].syntax) : nullptr;
                            if (!v.payload)
                                fail(p.source, "type.pattern-payload", "This variant has no payload to bind.");
                            else if (binding && binding->name && !binding->arguments) {
                                info.binding = binding->name->at.source;
                                info.payload = payload.type;
                                if (bound != deferred && bound != info.payload) fail(p.source, "type.pattern-binding", "The alternatives bind different payload types.");
                                bound = info.payload;
                                bind(binding->name, payload);
                            } else if (reflected) fail(p.source, "type.pattern-payload", "Write one payload binding name in parentheses.");
                        }
                        exhaustive |= remaining.empty();
                    }
                    else {
                        const auto* range = std::get_if<RangeExpr>(&ast(file).exprs[expr.index].syntax);
                        const auto number = [&](ExprID value) -> std::optional<std::uint64_t> {
                            auto actual = expression(file, value, fixedType(source));
                            if (actual == error) return {};
                            auto bits = record(file, value).constantBits;
                            if (!bits && actual != deferred && !(checkingDefinitions && dependent)) fail(p.source, "type.constant-pattern", "An integer pattern must be compile-time known.");
                            if (bits && integer.signedType) *bits ^= integer.sign();
                            return bits;
                        };
                        auto low = range ? (range->first ? number(*range->first) : std::optional<std::uint64_t>{0}) : number(expr);
                        auto high = range ? (range->last ? number(*range->last) : std::optional{integer.mask()}) : low;
                        if (!low || !high) { valid = false; continue; }
                        const bool exclusive = range && range->last && !range->inclusive;
                        const bool canMatch = !exclusive || *high != 0;
                        if (canMatch) coverage.insert(*low, *high - exclusive);
                        if (!dependent) {
                            if (!canMatch || !fixedCoverage.insert(*low, *high - exclusive))
                                redundant("This pattern matches no remaining values.");
                            fixedExhaustive |= fixedCoverage.covers(0, integer.mask());
                        }
                        exhaustive |= coverage.covers(0, integer.mask());
                    }
                    patterns.push_back(info);
                }
                auto value = branchType(file, arm.body, expected, discarded);
                if (!discarded) answer = commonResult(arm.at.source, answer, value, expected.type);
                normal |= result.table[value].name != "^";
            }
            finishBranches(file, discarded ? deferred : answer);
            if (!exhaustive && valid) return fail(closing(body.at.source), "type.match-exhaustive", "The match must cover every possible value.");
            return discarded ? result.table.primitive(normal || !exhaustive ? "void" : "^") : answer;
        }

        inline ID forwardFailures(FileID file, ExprID id, ID source, SourceRange at) {
            const auto& from = result.table[source];
            const auto& to = result.table[returnType];
            const auto unit = result.table.primitive("void");
            if (returnType == error) return error;
            if (from.form == TypeForm::Nullable) {
                if (returnType == deferred || to.form == TypeForm::Parameter || to.form == TypeForm::Nullable) return unit;
                return fail(at, "type.unwrap-return", "The return type must be nullable to forward `null`.");
            }
            if (!concreteType(returnType) || !concreteType(source)) return unit;
            if (from.declaration != to.declaration)
                return fail(at, "type.unwrap-return", "Forward a failure to a type of the same enum declaration.");

            std::vector<DeclarationRef> targets;
            if (checker().successType(at, {returnType, returnPattern}, targets).type == error) return error;
            auto& checked = record(file, id);
            for (auto failure : checked.failures) {
                if (std::ranges::find(targets, failure) == targets.end())
                    return fail(at, "type.unwrap-return", "The return type does not contain this failure variant.");
                const auto payload = variantItem(failure).payload;
                const auto written = payload ? type(failure.file, *payload) : unit;
                const auto provided = specializeType(source, written);
                const auto expected = specializeType(returnType, written);
                if (!result.table.accepts(expected, provided, false))
                    return fail(at, "type.unwrap-return", "The failure payload cannot convert to the return variant's payload type.");
                checked.forwardedFailures.push_back({failure, provided, implicitConversions(provided, expected)});
            }
            return unit;
        }

        inline ID unwrapType(FileID file, ExprID id, const UnwrapExpr& unwrap) {
            const auto at = ast(file).exprs[id.index].source;
            const auto source = expression(file, unwrap.operand);
            if (result.table[source].name == "^") return source;
            auto& failures = record(file, id).failures;
            failures.clear();
            record(file, id).forwardedFailures.clear();
            const Expected input{source, expressionPattern(file, unwrap.operand)};
            const auto success = checker().successType(at, input, failures);
            const auto payload = success.type;
            if (payload == error || payload == deferred) return payload;
            if (current) local.expressionPatterns[patternSite(file, id.index)] = success.pattern;
            const auto& handler = unwrap.handler;
            if (handler.match) {
                if (result.table[source].form == TypeForm::Nullable)
                    return fail(handler.match->arms.empty() ? handler.at.source : handler.match->arms.front().at.source, "type.unwrap-match", "A nullable value has no failure variants to match.", "Write a block handler after `else`.");
                if (matchType(file, id, *handler.match, input, success, result.table[payload].name == "void", {}, &failures) == error) return error;
            }
            else if (handler.block) {
                const bool hasPayload = result.table[payload].name != "void";
                controls.push_back({hasPayload ? ControlKind::Value : ControlKind::PayloadlessHandler, {}, {id}, success});
                const bool fallsThrough = checker().statement(file, *handler.block, returnType);
                const auto value = controls.back().value;
                finishBranches(file, payload);
                if (hasPayload && fallsThrough) {
                    const auto name = result.table.spelling(payload);
                    auto help = std::string("Supply the value with `break value;`.");
                    const auto& block = std::get<BlockStmt>(ast(file).stmts[handler.block->index].syntax);
                    if (block.statements.empty() && result.table[payload].form == TypeForm::Nominal)
                        help += " Write " + diagnosticCode(name + " {}") + " for an empty initializer.";
                    return fail(
                        closing(handler.at.source), "type.unwrap-block-value",
                        "Every path through this block handler must leave or supply a value of type " + diagnosticCode(name) + ".",
                        std::move(help)
                    );
                }
                if (value == error) return error;
            }
            else if (handler.action) {
                const auto op = interner.text(*handler.action);
                if (operatorOperandRange && op == "return") operandExits.emplace_back();
                if (reachable && op == "return" && !handler.value) mayReturn = true;
                if (op == "return" && handler.value) {
                    const auto type = result.table[returnType].name == "^"
                        ? expression(file, *handler.value) : finalExpression(file, *handler.value, {returnType, returnPattern});
                    if (result.table[returnType].name == "^" && result.table[type].name != "^")
                        return fail(handler.at.source, "type.noreturn", "A function returning `^` cannot return.");
                    if (type == error) return error;
                    if (reachable && result.table[type].name != "^") mayReturn = true;
                }
                else if (op == "return") {
                    if (handler.forwardFailure) {
                        if (forwardFailures(file, id, source, handler.at.source) == error) return error;
                    } else if (result.table[returnType].name == "^") {
                        return fail(handler.at.source, "type.noreturn", "A function returning `^` cannot return.");
                    } else if (concreteType(returnType) && result.table[returnType].name != "void") {
                        return fail(handler.at.source, "type.return-value",
                            "A return value of type " + diagnosticCode(result.table.spelling(returnType)) + " is required.");
                    }
                }
                else if (op == "break" || op == "continue") record(file, id).exit = checker().checkExit(file, handler.at.source, handler.label, handler.value, op == "continue");
            }
            else if (handler.value && expression(file, *handler.value, success) == error) return error;
            return payload;
        }
    };
} // namespace AOO::Frontend