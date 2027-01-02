#pragma once

#include "DeclarationChecker.hpp"

namespace AOO::Frontend {
    template<typename Derived>
    struct OperandChecker : DeclarationChecker<TypeChecker> {
        using DeclarationChecker<TypeChecker>::DeclarationChecker;

    protected:
        inline Derived& checker() { return static_cast<Derived&>(*this); }

        enum struct ControlKind { Loop, Statement, Value, PayloadlessHandler };
        struct ControlFrame {
            ControlKind kind;
            std::optional<SpelledName> label;
            ControlTarget target;
            Expected expected = fixedType(deferred);
            ID value = deferred;
            bool exits = false;
            std::vector<ExprID> values{};
            bool continues = false;
        };
        std::vector<ControlFrame> controls;

        inline std::optional<StaticAddress> staticPlace(FileID file, ExprID id) {
            id = ungroup(file, id);
            const auto& syntax = ast(file).exprs[id.index].syntax;
            if (const auto* mark = std::get_if<PostfixExpr>(&syntax); mark && interner.text(mark->operation) == "!")
                return staticPlace(file, mark->operand);
            if (const auto* member = std::get_if<MemberExpr>(&syntax); member && !member->dereference) {
                const auto* fields = membersOf(readRecord(file, member->operand).type);
                const auto selected = readRecord(file, id).target;
                if (!fields || fields->enumeration || !selected) return {};
                const auto it = std::ranges::find_if(fields->fields, [&](const auto& f) { return f == *selected; });
                if (it == fields->fields.end()) return {};
                auto base = staticPlace(file, member->operand);
                if (base) {
                    const auto& field = fieldBinding(*it);
                    auto name = result.table.addressNames.at(*base) + "." + std::string(field.name ? interner.text(field.name->symbol) : std::string_view{"..."});
                    base->path.push_back(it - fields->fields.begin());
                    result.table.addressNames.try_emplace(*base, std::move(name));
                }
                return base;
            }
            if (const auto* item = std::get_if<IndexExpr>(&syntax); item && !item->slice) {
                const auto& container = result.table[readRecord(file, item->operand).type];
                const auto position = readRecord(file, item->index).constantBits;
                if (container.form != TypeForm::Array || !container.length || !position || *position >= *container.length) return {};
                auto base = staticPlace(file, item->operand);
                if (base) {
                    auto name = result.table.addressNames.at(*base) + "[" + std::to_string(*position) + "]";
                    base->path.push_back(*position);
                    result.table.addressNames.try_emplace(*base, std::move(name));
                }
                return base;
            }
            const auto* ref = identity(use(file, id));
            if (!ref || !std::holds_alternative<VariableDecl>(ast(ref->file).decls[ref->declaration.index].syntax)) return {};
            StaticAddress address{{ref->file, ref->declaration.index, ref->declarator}, result.table.valueType(declarationType(*ref))};
            const auto& declaration = std::get<VariableDecl>(syntaxOf(*ref));
            const auto& name = declaration.declarators[ref->declarator].name;
            result.table.addressNames.try_emplace(address, name ? interner.text(name->symbol) : std::string_view{"..."});
            return address;
        }

        inline ID expression(FileID file, ExprID id, Expected context = fixedType(deferred), bool exact = false, ExpressionUse use = ExpressionUse::Value) {
            const auto& node = ast(file).exprs[id.index];
            const auto at = node.source;
            const auto expected = result.table.valueType(context.type);
            const auto& program = *index.files.at(file);
            // Nested compile-time branches decide whether their syntax errors are active.
            const auto* call = std::get_if<CallExpr>(&node.syntax);
            const bool syntaxError = program.hasError(at, false)
                || (call && (!call->arguments.errors.empty() || std::ranges::any_of(call->arguments.items,
                    [](const Argument& argument) { return !argument.errors.empty() && !argument.value && !argument.useDefault; })))
                || (std::holds_alternative<TypeOperandExpr>(node.syntax) && program.errorStartsAt(at.end));
            const auto* name = this->use(file, id);
            bool reported = syntaxError || expected == error || (name && name->target.status == NameStatus::Error)
                || std::holds_alternative<ErrorExpr>(node.syntax);
            struct RestoreError {
                bool*& active;
                bool* outer;
                ~RestoreError() { active = outer; }
            } restoreError{expressionError, std::exchange(expressionError, &reported)};
            // An operator nested in a contextual operand gets its type from its
            // own operands. Reuse its records while checking the outer operand
            // against each parameter. A trial owns its copy of these records.
            std::optional<OperatorOperandKey> key;
            if (operatorOperandRange && !evaluatingDefault && expected != error && at.file == operatorOperandRange->file
                && at.begin >= operatorOperandRange->begin && at.end <= operatorOperandRange->end) {
                const auto* call = std::get_if<CallExpr>(&node.syntax);
                const auto* path = call ? std::get_if<PathExpr>(&ast(file).exprs[ungroup(file, call->callee).index].syntax) : nullptr;
                if ((std::holds_alternative<BinaryExpr>(node.syntax) && !literals(file).matches(id))
                    || std::holds_alternative<ComparisonExpr>(node.syntax)
                    || (path && path->segment.operation && path->segment.operation->spelling)) {
                    key.emplace(file, id.index, currentID, expansionContext().path, use, wrapping, needConstant, shortCircuited, reachable);
                    auto found = checkedOperandOperators.find(*key);
                    if (found != checkedOperandOperators.end() && readRecord(file, id).type == found->second) {
                        evaluatesConsumingMatch |= !shortCircuited && !unevaluated && readRecord(file, id).evaluatesConsumingMatch;
                        return finishExpression(file, id, found->second, expected, exact, use);
                    }
                }
            }
            const auto firstDiagnostic = result.diagnostics.size();
            const auto firstExit = operandExits.size();
            auto& checked = record(file, id);
            checked.selectedBranch.reset();
            checked.selectedMatch.reset();
            checked.instanceSelectedBranch = false;
            if (current) local.expressionPatterns.erase(patternSite(file, id.index));
            checked.constantValue.reset();
            checked.constantBits.reset();
            checked.unevaluatedConstant = false;
            const auto pattern = result.table.valueType(context.pattern);
            context.type = expected;
            context.pattern = pattern;
            struct EvaluationEffects {
                bool& active;
                const bool parent = std::exchange(active, false);
                ~EvaluationEffects() { active |= parent; }
            } effects{evaluatesConsumingMatch};
            const bool atCursor = cursorBody && cursorBody->placeholder && cursorBody->placeholder->file == file
                && at.begin <= cursorBody->placeholder->begin && cursorBody->placeholder->begin < at.end;
            auto actual = expected == error || (syntaxError && !atCursor) ? error : checker().infer(file, id, context, use);
            checked.evaluatesConsumingMatch = evaluatesConsumingMatch && !shortCircuited && !unevaluated;
            evaluatesConsumingMatch = checked.evaluatesConsumingMatch;
            if (actual != error && childDiverges(file, node.syntax)) actual = result.table.primitive("^");
            if (use == ExpressionUse::Discarded && actual.index > inferred.index && result.table[actual].name != "^"
                && category(file, id) == ValueCategory::Place)
                actual = fail(at, "type.discarded-place", "A place by itself has no effect here.", "Write `~` before the place to destroy its value.");
            const auto finished = finishExpression(file, id, actual, expected, exact, use);
            if (finished == error && name && name->target.binding) {
                const auto site = *name->target.binding;
                const auto& bindings = lexicalBindings(*name);
                const auto bound = bindings.find({site.file, site.begin});
                reported |= bound != bindings.end() && bound->second == error;
            }
            checked.explainedError = (finished == error || finished == deferred || finished == inferred) && reported;
            if (checked.explainedError && restoreError.outer) *restoreError.outer = true;
            if (key && finished.index > inferred.index && finished == actual
                && std::ranges::all_of(operandExits | std::views::drop(firstExit), [&](const auto& target) {
                    return target && target->file == at.file && target->begin >= at.begin && target->end <= at.end;
                })
                && std::ranges::none_of(result.diagnostics | std::views::drop(firstDiagnostic),
                    [](const Diagnostic& diagnostic) { return diagnostic.severity == DiagnosticSeverity::Error; }))
                checkedOperandOperators.insert_or_assign(std::move(*key), actual);
            markDefinitionOperation(firstDiagnostic, at);
            return finished;
        }

        inline ID unevaluatedType(FileID file, ExprID id) {
            struct Restore {
                Derived& checker;
                std::vector<ControlFrame> controls;
                std::size_t exits;
                bool reachable, mayReturn, needConstant, unevaluated;

                ~Restore() {
                    checker.controls = std::move(controls);
                    checker.operandExits.resize(exits);
                    checker.reachable = reachable;
                    checker.mayReturn = mayReturn;
                    checker.needConstant = needConstant;
                    checker.unevaluated = unevaluated;
                }
            } restore{checker(), std::exchange(controls, {}), operandExits.size(), std::exchange(reachable, true),
                std::exchange(mayReturn, false), std::exchange(needConstant, false), std::exchange(unevaluated, true)};
            return expression(file, id);
        }

        inline ID requireType(FileID file, TypeOrExpr syntax, ID actual, RequiredOperation operation, bool explained = false) {
            if (!checkingRuntime || speculative || checkingDefinitions || unevaluated || validatingDefault()) return actual;
            std::optional<std::size_t> instance;
            if (current) {
                if (currentID >= result.instances.size() || current != &result.instances[currentID]) return actual;
                instance = currentID;
            }
            const auto form = result.table[actual].form;
            if (operation != RequiredOperation::Signature)
                checker().requireIteratorImplementation(result.table.valueType(actual));
            const bool unresolved = !explained && (actual == deferred || actual == inferred || actual == error
                || form == TypeForm::Parameter || form == TypeForm::PackElement || hasDependentType(actual));
            if (!unresolved && pendingChecks.empty()) return actual;
            const auto at = operandRange(file, syntax);
            if ((current && !current->contains(at)) || index.files.at(file)->hasError(at)) return actual;
            const auto category = std::holds_alternative<ExprID>(syntax) ? ASTCategory::Expr : ASTCategory::Type;
            const auto index = std::visit([](auto node) { return node.index; }, syntax);
            RequiredCheck key{file, category, index, operation, instance, expansionContext().path};
            if (unresolved) {
                pendingChecks.try_emplace(std::move(key), at);
                explainFailure();
            }
            else pendingChecks.erase(key);
            return actual;
        }

        inline ID requireExpression(FileID file, ExprID id, ID value, RequiredOperation operation = RequiredOperation::Value) {
            const auto node = ungroup(file, id);
            if (operation == RequiredOperation::Value && std::holds_alternative<CallExpr>(ast(file).exprs[node.index].syntax))
                operation = RequiredOperation::Call;
            return requireType(file, id, value, operation, readRecord(file, id).explainedError);
        }

        inline ID finalExpression(FileID file, ExprID id, Expected expected = fixedType(deferred), bool exact = false,
            ExpressionUse use = ExpressionUse::Value) {
            return requireExpression(file, id, expression(file, id, expected, exact, use));
        }

        inline void finishRequiredChecks() {
            for (const auto& [key, at] : pendingChecks) {
                const auto& [file, category, index, operation, instance, expansion] = key;
                if (instance && expansion.empty()) {
                    const auto& branches = result.instances[*instance].checkedBranches;
                    if (std::ranges::any_of(branches, [&](const auto& branch) {
                        return !branch.second && branch.first.first <= at.begin && at.end <= branch.first.second;
                    })) continue;
                }
                if (!instance && result.discarded(at)) continue;
                const auto message = [operation] {
                    switch (operation) {
                        case RequiredOperation::Call: return "The compiler could not determine the type of this call.";
                        case RequiredOperation::CallTarget: return "The compiler could not determine the target of this call.";
                        case RequiredOperation::Condition: return "The compiler could not check this condition.";
                        case RequiredOperation::Iteration: return "The compiler could not check this iteration.";
                        case RequiredOperation::Binding: return "The compiler could not determine the type of this binding.";
                        case RequiredOperation::Signature: return "The compiler could not determine this part of the signature.";
                        default: return "The compiler could not determine the type of this expression.";
                    }
                }();
                Diagnostic diagnostic{"type.unresolved-check", message, at};
                if (instance) {
                    auto& frame = result.instances[*instance];
                    frame.incompleteChecks = true;
                    diagnostic.instantiation = *instance;
                    diagnostic.context = frame.diagnosticContext(ast(file), result.table, interner);
                }
                else result.files.at(file).incompleteChecks.insert(at);
                for (const auto& [boundary, element] : expansion)
                    diagnostic.related.push_back({SourceRange{file, boundary, boundary + 1},
                        "Checking pack element " + std::to_string(element + 1)});
                result.diagnostics.push_back(std::move(diagnostic));
            }
            pendingChecks.clear();
        }

        inline std::optional<ID> probeOperand(FileID file, ExprID expr, ExpressionUse use = ExpressionUse::Value) {
            const bool previous = std::exchange(operandNeedsContext, false);
            const auto firstDiagnostic = result.diagnostics.size();
            const auto actual = expression(file, expr, {deferred, deferred, true}, false, use);
            const bool needsContext = std::exchange(operandNeedsContext, previous);
            if (needsContext && actual != error) {
                // A branch condition can fail even when its arms need the operand context.
                if (std::ranges::any_of(result.diagnostics | std::views::drop(firstDiagnostic),
                    [](const Diagnostic& diagnostic) { return diagnostic.severity == DiagnosticSeverity::Error; })) return error;
                if (result.table[actual].name == "^") {
                    // Check context-dependent leaves even though evaluation exits before reaching them.
                    return expression(file, expr, fixedType(deferred), false, use);
                }
                return {};
            }
            return actual;
        }

        inline ID checkOperatorOperand(FileID file, ExprID expr, std::optional<ID> actual, ID want, ExpressionUse use, ID pattern = deferred) {
            if (!actual) return expression(file, expr, {want, pattern == deferred ? want : pattern}, true, use);
            const auto& checked = record(file, expr);
            if (checked.type == *actual && checked.expected == result.table.valueType(want)) return *actual;
            return finish(file, expr, *actual, want, true);
        }

        inline ID knownOperatorSignature(DeclarationRef ref, ID owner) {
            if (auto it = result.operatorInstances.find({ref.file, ref.declaration.index, owner}); it != result.operatorInstances.end())
                return result.instances[it->second].signature;
            if (auto it = result.operatorSignatures.find({ref.file, ref.declaration.index}); it != result.operatorSignatures.end()
                && ownerType(ref.file, ref.declaration) == owner) return it->second;
            return deferred;
        }

        inline bool hasPointerArithmetic(ID pointer) {
            const auto element = result.table[pointer].parts.front();
            if (result.table.pointedTrait(pointer) != deferred || incompleteCType(element) || genericDeclaration(result.table.valueType(element)))
                return false;
            std::set<ID> visiting;
            return !zeroSize(element, visiting);
        }

        inline bool binaryBuiltinOperands(std::string_view op, ID left, ID right) {
            const auto& a = result.table[left];
            const auto& b = result.table[right];
            if (left == deferred || right == deferred || a.form == TypeForm::Parameter || b.form == TypeForm::Parameter) return true;
            if (op == "<<" || op == ">>") return integerType(left) && integerType(right) && b.name.starts_with('u');
            if (op == "+" || op == "-") {
                const auto offset = [&](ID id) {
                    return integerType(id) && TypeTable::width(result.table[id].name) <= TypeTable::width(result.table[result.table.primitive("usize")].name);
                };
                if (a.form == TypeForm::Pointer)
                    return (offset(right) || (op == "-" && left == right)) && hasPointerArithmetic(left);
                if (b.form == TypeForm::Pointer) return op == "+" && offset(left) && hasPointerArithmetic(right);
            }
            if (a.form != TypeForm::Primitive || b.form != TypeForm::Primitive) return false;
            if (op == "%" || op == "&" || op == "|" || op == "^") {
                if (!integerType(left) || !integerType(right)) return false;
            }
            else if (!TypeTable::width(a.name) || !TypeTable::width(b.name)) return false;
            return result.table.accepts(left, right, false) || result.table.accepts(right, left, false);
        }

        inline bool binaryBuiltinArgument(FileID file, ID owner, std::string_view op, std::size_t receiver, const BinaryOperand& other) {
            if (!builtinOperator(owner, op, 2)) return false;
            const auto accepts = [&](Derived& checker, ID actual) {
                return actual != error && checker.binaryBuiltinOperands(op, receiver ? actual : owner, receiver ? owner : actual);
            };
            if (other.type) return accepts(checker(), *other.type);
            if (other.numberLiteral) {
                return withOperand(other, [&] {
                    const auto& type = result.table[owner];
                    auto numbers = literals(file);
                    if (type.form == TypeForm::Pointer) {
                        return (op == "+" || !receiver) && (numbers.fits(other.expression, result.table.primitive("usize"))
                            || numbers.fits(other.expression, result.table.primitive("isize"))) && hasPointerArithmetic(owner);
                    }
                    if (op == "<<" || op == ">>") {
                        if (receiver && !type.name.starts_with('u')) return false;
                        if (!receiver) return numbers.fits(other.expression, result.table.primitive("u" + std::to_string(TypeTable::width(type.name))));
                    }
                    return numbers.fits(other.expression, owner);
                });
            }
            const auto kind = argumentKind(file, other.expression);
            if (kind == ArgumentKind::Contextual || kind == ArgumentKind::Quoted) return false;
            return checker().checkingTrial([&](Derived& trial) {
                return trial.withOperand(other, [&] { return accepts(trial, trial.expression(file, other.expression)); });
            });
        }

        inline OperatorMatch lookupBinaryOperator(FileID file, SourceRange at, ID owner, std::string_view op, std::size_t receiver,
            const BinaryOperand& other) {
            return lookupOperator(at, owner, op, 2, receiver, {}, deferred, binaryBuiltinArgument(file, owner, op, receiver, other));
        }

        inline ID binaryOperatorForm(FileID file, ExprID id, std::string_view op, const BinaryOperand& self, const BinaryOperand& other,
            std::size_t receiver, ArgumentFailure& rejected, bool& foundForm, std::optional<OperatorMatch> candidate) {
            const auto owner = self.type ? *self.type : withOperand(self, [&] { return expression(file, self.expression); });
            if (owner.index <= inferred.index) return owner;
            const auto at = ast(file).exprs[id.index].source;
            auto match = candidate ? *candidate : lookupBinaryOperator(file, at, owner, op, receiver, other);
            foundForm = match.ref.has_value() || match.ambiguous || match.failed;
            if (match.failed) return error;
            if (match.ambiguous) return fail(at, "type.ambiguous-operator", "More than one visible trait supplies this operator form.");
            if (!match.ref) return deferred;
            const bool generic = operatorDecl(*match.ref).comptimeParameters.has_value();
            const auto pattern = other.type ? deferred : withOperand(self, [&] {
                return operatorOperandPattern(file, self.expression, owner, match, receiver);
            });
            auto sig = selectOperator(file, id, match, owner, receiver, other.expression, other.type.value_or(deferred),
                &rejected, nullptr, deferred, nullptr, other.expansion);
            if (sig == deferred && checkingDefinitions && !generic && pattern.index > inferred.index
                && !match.trait && !operatorDecl(*match.ref).condition)
                sig = traitSignature(*match.ref, owner, match.trait);
            if (sig.index <= inferred.index) return sig;
            if (!generic) {
                const auto want = result.table[sig].parts[receiver ? 1 : 2];
                if (withOperand(other, [&] { return checkOperatorOperand(file, other.expression, other.type, want, ExpressionUse::Value, pattern); }) == error)
                    return error;
            }
            record(file, id).target = match.ref;
            record(file, id).trait = match.trait;
            record(file, id).instance = match.instance;
            return result.table[sig].parts.front();
        }

        inline std::optional<ID> binaryOverload(FileID file, ExprID id, std::string_view op, const BinaryOperand& left,
            const BinaryOperand& right, std::optional<Diagnostic>& rejected) {
            const auto at = ast(file).exprs[id.index].source;
            for (std::size_t receiver = 0; receiver < 2; ++receiver) {
                const auto& self = receiver ? right : left;
                const auto& other = receiver ? left : right;
                if (self.numberLiteral || self.type == deferred) continue;
                std::optional<OperatorMatch> candidate;
                if (self.type) {
                    const auto match = lookupBinaryOperator(file, at, *self.type, op, receiver, other);
                    if (match.failed) return error;
                    if (match.ambiguous) return fail(at, "type.ambiguous-operator", "More than one visible trait supplies this operator form.");
                    if (!match.ref) continue;
                    const auto sig = knownOperatorSignature(*match.ref, *self.type);
                    if (sig.index > inferred.index && !operatorDecl(*match.ref).comptimeParameters) {
                        const auto want = result.table[sig].parts[receiver ? 1 : 2];
                        const auto fits = other.type ? std::optional{result.table.accepts(want, *other.type, true)
                            || (checkingDefinitions && matchDependentArrays(result.table.valueType(want), *other.type))}
                            : withOperand(other, [&] { return compatibleLiteral(file, other.expression, want, false); });
                        if (other.type && fits == false) continue;
                        if (fits == true) {
                            ArgumentFailure unused;
                            bool foundForm = false;
                            return binaryOperatorForm(file, id, op, self, other, receiver, unused, foundForm, match);
                        }
                    }
                    candidate = match;
                }
                auto [viable, diagnostic] = checker().checkingTrial([&](Derived& trial) {
                    ArgumentFailure failure;
                    bool foundForm = false;
                    const auto type = trial.binaryOperatorForm(file, id, op, self, other, receiver, failure, foundForm, candidate);
                    if (failure.parameter) trial.argumentFailure(at, failure);
                    const auto& diagnostics = trial.result.diagnostics;
                    const auto issue = std::ranges::find(diagnostics, DiagnosticSeverity::Error, &Diagnostic::severity);
                    return std::pair{type.index > inferred.index && issue == diagnostics.end(),
                        !foundForm || issue == diagnostics.end() ? std::nullopt : std::optional{*issue}};
                });
                if (viable) {
                    ArgumentFailure unused;
                    bool foundForm = false;
                    return binaryOperatorForm(file, id, op, self, other, receiver, unused, foundForm, candidate);
                }
                if (diagnostic && (diagnostic->code == "type.declaration-condition" || diagnostic->code == "type.trait-condition-cycle"
                    || diagnostic->code == "type.duplicate-implementation")) return fail(std::move(*diagnostic));
                if (!rejected && diagnostic && (!other.type || diagnostic->code == "type.constraint" || diagnostic->code == "type.deduction-missing"
                    || diagnostic->code == "type.ambiguous-operator" || diagnostic->code == "type.deduction-conflict"))
                    rejected = std::move(diagnostic);
            }
            return {};
        }

        inline ID condition(FileID file, ExprID expr, ID actual) {
            const auto checked = conditionType(file, expr, actual);
            return requireType(file, expr, checked, RequiredOperation::Condition, checked == error || readRecord(file, expr).explainedError);
        }

        inline ID conditionType(FileID file, ExprID expr, ID actual) {
            if (actual == error || actual == deferred) return actual;
            const auto& shape = result.table[actual];
            if (shape.name == "^" || shape.name == "bool" || shape.form == TypeForm::Nullable || shape.form == TypeForm::TraitImplementation) return result.table.primitive("bool");
            if (const auto* members = membersOf(actual)) {
                if (auto op = ownOperator(actual, "if")) {
                    OperatorMatch match{op};
                    const auto sig = selectOperator(file, expr, match, actual, 0);
                    if (sig == deferred || sig == error) return sig;
                    record(file, expr).condition = op;
                    record(file, expr).conditionInstance = match.instance;
                    return result.table.primitive("bool");
                }
                if (hasCompoundHole(actual)) return error;
                if (!members->completeBody || !concreteType(actual)) return deferred;
            }
            if (shape.form == TypeForm::Parameter) return deferred;
            return fail(ast(file).exprs[expr.index].source, "type.condition", "A condition requires a value with `op if`.");
        }

        inline std::optional<ID> closurePointerCast(ID source, ID target, SourceRange at) {
            const auto unwrap = [&](ID type) {
                const auto& shape = result.table[type];
                return shape.form == TypeForm::Nullable ? shape.parts.front() : type;
            };
            const auto from = unwrap(source), to = unwrap(target);
            const auto fromForm = result.table[from].form, toForm = result.table[to].form;
            const auto voidPointer = [&](ID type) {
                const auto& shape = result.table[type];
                return shape.form == TypeForm::Pointer && result.table[shape.parts.front()].name == "void";
            };
            const bool fromVoidPointer = voidPointer(from), toVoidPointer = voidPointer(to);
            const bool fromClosure = fromForm == TypeForm::Closure, toClosure = toForm == TypeForm::Closure;
            if ((fromClosure && toVoidPointer) || (fromVoidPointer && toClosure)) {
                const auto closure = fromClosure ? source : target;
                if (!cCompatible(closure))
                    return fail(at, "type.cast", diagnosticCode(result.table.spelling(closure)) + " is not a C-compatible closure type.",
                        "Use a closure without captures and transfer each parameter with `~`.");
                if ((source != from) != (target != to)) {
                    const auto intermediate = target == to ? from : result.table.wrap(TypeForm::Nullable, from);
                    return fail(at, "type.cast", "A closure and a `void` pointer must have the same nullability.",
                        "Change nullability first with " + diagnosticCode("as " + result.table.spelling(intermediate))
                            + ", then write " + diagnosticCode("as " + result.table.spelling(target)) + ".");
                }
                return target;
            }
            if (fromClosure && toClosure && from != to && cCompatible(source) && cCompatible(target)) {
                const auto pointer = source == from ? "void*" : "void*?";
                const auto intermediate = (source == from) == (target == to) ? std::string{}
                    : std::string{" as "} + (target == to ? "void*" : "void*?");
                return fail(at, "type.cast", "A C-compatible closure cannot be converted directly to another closure type.",
                    "Write " + diagnosticCode(std::string{"as "} + pointer + intermediate + " as " + result.table.spelling(target)) + ".");
            }
            if (fromVoidPointer && toForm == TypeForm::Function)
                return fail(at, "type.cast", "A function type is not a closure type.", "Convert to a C-compatible closure type.");
            if (fromClosure && toForm == TypeForm::Pointer)
                return fail(at, "type.cast", "A closure value can only be converted to a pointer to `void`.",
                    source == from ? "Use `void*`." : "Use `void*?`.");
            return {};
        }

        inline ID conversion(FileID file, ExprID id, const ConversionExpr& cast, Expected expected) {
            auto target = type(file, cast.target);
            if (invalidAutoTypes.contains({file, cast.target.index})) return error;
            const bool inferTarget = target == inferred;
            const auto at = ast(file).exprs[id.index].source;
            if (target == inferred) {
                if (expected.type == inferred || expected.type == deferred) return fail(at, "type.cast-target", "The context must determine the target of `as auto`.");
                target = expected.type;
            }
            if (result.table.inferredArray(target)) return fail(at, "type.array-length", "A cast target needs fixed array lengths.");
            if (result.table[target].form == TypeForm::Mutable)
                return fail(at, "type.cast-mutability", "Choose binding mutability in the declaration.");
            const auto source = finalExpression(file, cast.operand, fixedType(literals(file).matches(cast.operand) ? target : deferred));
            if (source == error || target == error) return error;
            requireType(file, cast.target, target, RequiredOperation::Value);
            if (source == deferred || target == deferred) return deferred;
            if (result.table[source].name == "^") return source;
            // An instantiation can make unrelated type expressions equal.
            // Compare the types before substituting the enclosing arguments.
            const auto pattern = inferTarget ? expected.pattern : writtenPattern(file, cast.target, target);
            if (current) local.expressionPatterns[patternSite(file, id.index)] = pattern;
            if (source == target && !literals(file).matches(cast.operand)
                && knownTypePattern(pattern) && expressionPattern(file, cast.operand, PatternUse::RedundantCast) == pattern)
                result.diagnostics.push_back({"type.redundant-cast", "This value already has the target type.", at, {}, DiagnosticSeverity::Warning});
            const auto& from = result.table[source];
            const auto& to = result.table[target];
            if (from.form != TypeForm::Primitive && to.form != TypeForm::Primitive)
                if (auto closure = closurePointerCast(source, target, at)) return *closure;
            if ((evaluatingDefault || constantUse || storedGlobalValues.contains({file, id.index}))
                && needsRelocation(knownValue(file, cast.operand, source)))
                return fail(at, "type.address-constant", "An address constant has no value to convert at compile time.");
            if (result.table.sameShape(source, target)) {
                record(file, id).constantBits = readRecord(file, cast.operand).constantBits;
                record(file, id).unevaluatedConstant = readRecord(file, cast.operand).unevaluatedConstant;
                return target;
            }
            if (TypeTable::width(from.name) && TypeTable::width(to.name)) {
                if (const auto bits = readRecord(file, cast.operand).constantBits)
                    record(file, id).constantBits = result.table.convertBits(*bits, source, target);
                record(file, id).unevaluatedConstant = readRecord(file, cast.operand).unevaluatedConstant;
                return target;
            }
            const auto pointee = [&](ID value) -> std::optional<ID> {
                if (result.table[value].form == TypeForm::Nullable) value = result.table[value].parts.front();
                if (result.table[value].form == TypeForm::Pointer) return result.table[value].parts.front();
                return {};
            };
            const auto a = pointee(source), b = pointee(target);
            const auto unit = result.table.primitive("void");
            const auto fromTrait = result.table.pointedTrait(source), toTrait = result.table.pointedTrait(target);
            if (a && to.name == "usize") return target;
            if (b && *b == unit && to.form == TypeForm::Nullable && from.name == "usize") return target;
            if (fromTrait != deferred && toTrait != deferred) {
                const auto& intersection = result.table[fromTrait];
                if (intersection.form == TypeForm::TraitCombination && result.table[toTrait].form == TypeForm::Trait
                    && std::ranges::find(intersection.parts, toTrait) != intersection.parts.end()
                    && from.form == to.form && (result.table[*a].form == TypeForm::Mutable) == (result.table[*b].form == TypeForm::Mutable)) return target;
                return fail(at, "type.trait-cast", "Project a trait intersection to one of its single traits with matching mutability and nullability.");
            }
            if (toTrait != deferred) {
                if (hasTraitHole(toTrait)) return unknownHoleOperation();
                if (
                    !a
                    || from.form != to.form
                    || (result.table[*a].form == TypeForm::Mutable) != (result.table[*b].form == TypeForm::Mutable)
                    || *a == unit
                )
                    return fail(at, "type.trait-cast", "A trait pointer needs a pointer to an implementing type with the same mutability and nullability.");
                const auto table = dispatchTable(result.table.valueType(*a), toTrait, at);
                if (!table) return error;
                if (!*table) {
                    if (hasCompoundHole(*a)) return unknownHoleOperation();
                    return fail(at, "type.trait-cast", "A trait pointer needs a pointer to an implementing type with the same mutability and nullability.");
                }
                return target;
            }
            if (a && b && from.form == to.form && (*a == unit || *b == unit)) return target;
            if (fromTrait != deferred && b) {
                if (to.form == TypeForm::Nullable && *b != unit
                    && (result.table[*a].form == TypeForm::Mutable) == (result.table[*b].form == TypeForm::Mutable)) {
                    const auto table = dispatchTable(result.table.valueType(*b), fromTrait, at);
                    if (!table) return error;
                    if (*table) return target;
                }
                return fail(at, "type.trait-downcast", "Use a nullable pointer to a concrete implementing type with the same pointee mutability.");
            }
            if (from.form == TypeForm::Closure && to.form == TypeForm::Function && from.parts == to.parts && from.transfers == to.transfers) {
                setConstant(file, id, knownValue(file, cast.operand, target));
                return target;
            }
            if (from.form == TypeForm::TraitImplementation)
                return fail(at, "type.operator-operand", "A trait implementation object cannot be converted by an operator.");
            auto match = lookupOperator(at, source, {}, 1, 0, {}, target);
            if (match.failed) return error;
            if (match.ambiguous) return fail(at, "type.ambiguous-operator", "More than one visible trait supplies this conversion.");
            if (match.ref) {
                const auto sig = selectOperator(file, id, match, source, 0);
                if (sig == deferred || sig == error) return sig;
                record(file, id).target = match.ref;
                record(file, id).instance = match.instance;
                return target;
            }
            if (hasCompoundHole(source) || hasCompoundHole(target)) return unknownHoleOperation();
            if (needsTypeInformation(source) || !concreteType(target)) return deferred;
            return fail(at, "type.cast", "Cannot convert " + diagnosticCode(result.table.spelling(source)) + " to " + diagnosticCode(result.table.spelling(target)) + " with `as`.");
        }

        inline bool zeroSize(ID id, std::set<ID>& visiting) {
            id = result.table.valueType(id);
            const auto& shape = result.table[id];
            if (shape.name == "void") return true;
            if (shape.form == TypeForm::Array) return shape.length == 0 || zeroSize(shape.parts.front(), visiting);
            if (shape.form != TypeForm::Nominal || !concreteType(id)) return false;
            for (auto parent : visiting)
                if (result.table[parent].declaration == shape.declaration && !hasTypeArgument(parent, id)) return false;
            const auto layout = layoutMembers(id);
            if (!layout || (layout->tag && result.table[*layout->tag].name != "void")) return false;
            visiting.insert(id);
            const bool empty = std::ranges::all_of(layout->elements, [&](ID element) { return zeroSize(element, visiting); });
            visiting.erase(id);
            return empty;
        }

        inline ID pointerAccess(ID pointer, SourceRange at) {
            if (result.table[pointer].form == TypeForm::Nullable)
                return fail(at, "type.nullable-pointer", "Unwrap the nullable pointer before accessing its elements.");
            const auto element = result.table[pointer].parts.front();
            if (result.table.pointedTrait(pointer) != deferred) return fail(at, "type.pointer-size", "A trait pointer has no fixed element size.");
            if (valueTypeAt(element, at) == error) return error;
            if (!checkObjectSize(element, at)) return error;
            std::set<ID> visiting;
            return zeroSize(element, visiting) ? fail(at, "type.pointer-size", "Pointer arithmetic needs a nonzero element size.") : element;
        }

        inline ID binaryType(FileID file, ExprID id, ExprID lhs, ExprID rhs, std::string_view op, std::optional<ID> placeType = {},
            const ExpansionFrame* leftFrame = nullptr) {
            const auto inLeft = [&](auto action) -> decltype(auto) { return leftFrame ? inExpansion(*leftFrame, action) : action(); };
            if (op == "&&" || op == "||") {
                const auto left = placeType ? *placeType : inLeft([&] { return condition(file, lhs, expression(file, lhs)); });
                const auto a = inLeft([&] { return knownCondition(file, lhs); });
                const bool decisive = a && *a != (op == "&&");
                const bool dependentDup = !a && checkingDefinitions && evaluatingDupCondition
                    && !concreteType(evaluatingDupCondition->owner);
                const auto right = [&] {
                    struct Restore {
                        bool& field;
                        bool previous;
                        ~Restore() { field = previous; }
                    };
                    Restore circuit{shortCircuited, std::exchange(shortCircuited, shortCircuited || decisive)};
                    Restore policy{deferDependentDupQuery, std::exchange(deferDependentDupQuery, deferDependentDupQuery || dependentDup)};
                    return condition(file, rhs, expression(file, rhs));
                }();
                if (left == error || right == error) return error;
                if (leftFrame && (left == deferred || right == deferred)) return deferred;
                const auto b = knownCondition(file, rhs);
                const auto unevaluated = [&](ExprID expr) {
                    const auto& checked = record(file, expr);
                    return !checked.condition && checked.unevaluatedConstant;
                };
                if (a && b) record(file, id).constantBits = op == "&&" ? *a && *b : *a || *b;
                else if (decisive && unevaluated(rhs)) record(file, id).constantBits = a;
                else if (checkingDefinitions && evaluatingDupCondition) {
                    if (decisive) record(file, id).constantBits = a;
                    else if (b && *b != (op == "&&")) record(file, id).constantBits = b;
                }
                else if ((a || inLeft([&] { return unevaluated(lhs); })) && (b || unevaluated(rhs)))
                    record(file, id).unevaluatedConstant = true;
                return result.table.primitive("bool");
            }
            const OperatorOperandScope reuse{checker(), ast(file).exprs[id.index].source};
            const bool leftLiteral = !placeType && inLeft([&] { return literals(file).matches(lhs); });
            const bool rightLiteral = literals(file).matches(rhs);
            const auto lhsType = placeType ? placeType : leftLiteral ? std::nullopt : inLeft([&] { return probeOperand(file, lhs); });
            const auto rhsType = rightLiteral ? std::nullopt : probeOperand(file, rhs);
            if (lhsType == error || rhsType == error) return error;
            const auto diverges = [&](std::optional<ID> type) { return type && result.table[*type].name == "^"; };
            const auto traitObject = [&](std::optional<ID> type) { return type && result.table[*type].form == TypeForm::TraitImplementation; };
            const auto divergingOperands = [&](bool checkLeft, bool checkRight) {
                // The operator will not run, but its operands still need their own types.
                const auto left = checkLeft ? inLeft([&] { return expression(file, lhs); }) : deferred;
                const auto right = checkRight ? expression(file, rhs) : deferred;
                return left == error || right == error ? error : result.table.primitive("^");
            };
            if (diverges(lhsType) || diverges(rhsType)) return divergingOperands(!lhsType, !rhsType);
            if (traitObject(lhsType) || traitObject(rhsType))
                return fail(ast(file).exprs[id.index].source, "type.operator-operand", "A trait implementation object cannot be an operator operand.");
            std::optional<Diagnostic> rejected;
            if (auto value = binaryOverload(file, id, op, {lhs, lhsType, leftFrame, leftLiteral}, {rhs, rhsType, nullptr, rightLiteral}, rejected))
                return *value;
            if ((lhsType && hasCompoundHole(*lhsType)) || (rhsType && hasCompoundHole(*rhsType))) {
                const auto left = lhsType ? *lhsType : inLeft([&] { return expression(file, lhs, unboundOperand()); });
                const auto right = rhsType ? *rhsType : expression(file, rhs, unboundOperand());
                if (left == error || right == error) return error;
                return unknownHoleOperation();
            }
            if (rejected) return fail(std::move(*rejected));
            if (checkingDefinitions) {
                // A nominal specialization can gain a trait operator. Wait for
                // selection before checking a bare name against its parameter.
                const auto pending = [&](std::optional<ID> owner, ExprID other, std::size_t receiver) {
                    if (!owner || result.table[*owner].form != TypeForm::Nominal || concreteType(*owner)) return false;
                    const auto* name = operandName(file, other);
                    return name && name->target.status == NameStatus::None && std::ranges::any_of(traits, [&](const auto& trait) {
                        return findOperator(trait.second.operators, op, 2, receiver).has_value();
                    });
                };
                if ((!rhsType && pending(lhsType, rhs, 0)) || (!lhsType && pending(rhsType, lhs, 1))) return deferred;
            }
            auto left = lhsType ? *lhsType : leftLiteral ? deferred : inLeft([&] { return expression(file, lhs, unboundOperand()); });
            auto right = rhsType ? *rhsType : rightLiteral ? deferred : expression(file, rhs, unboundOperand());
            if (left == error || right == error) return error;
            if (diverges(left) || diverges(right)) return divergingOperands(leftLiteral, rightLiteral);
            if (traitObject(left) || traitObject(right))
                return fail(ast(file).exprs[id.index].source, "type.operator-operand", "A trait implementation object cannot be an operator operand.");
            const auto noOperator = [&](SourceRange at) {
                auto message = "Operator " + diagnosticCode(op) + " is not defined for these operands";
                if (left.index > inferred.index && right.index > inferred.index) {
                    message = "Operator " + diagnosticCode(op) + " is not defined for " + diagnosticCode(result.table.spelling(left))
                        + " and " + diagnosticCode(result.table.spelling(right));
                }
                return fail(at, "type.binary-operator", message + ".");
            };
            const auto at = ast(file).exprs[id.index].source;
            if ((left == deferred && !leftLiteral) || (right == deferred && !rightLiteral)) {
                if (lhsType == deferred || rhsType == deferred || (left != deferred && !concreteType(left))
                    || (right != deferred && !concreteType(right))) return deferred;
                return noOperator(at);
            }
            const auto known = leftLiteral ? right : left;
            const auto pointerLike = [&](ID value) {
                const auto& shape = result.table[value];
                return shape.form == TypeForm::Pointer || (shape.form == TypeForm::Nullable && result.table[shape.parts.front()].form == TypeForm::Pointer);
            };
            if ((pointerLike(left) || pointerLike(right)) && (op == "+" || op == "-")) {
                if ((evaluatingDefault || constantUse || storedGlobalValues.contains({file, id.index}))
                    && (inLeft([&] { return needsRelocation(knownValue(file, lhs, left)); })
                    || needsRelocation(knownValue(file, rhs, right))))
                    return fail(at, "type.address-constant", "An address constant cannot be used in compile-time pointer arithmetic.");
                if (leftLiteral) left = inLeft([&] { return expression(file, lhs); });
                if (rightLiteral) right = expression(file, rhs);
                const auto ptr = pointerLike(left) ? left : right;
                if (pointerAccess(ptr, at) == error) return error;
                if (left == right && op == "-") return result.table.primitive("isize");
                auto offset = pointerLike(left) ? right : left;
                if (integerType(offset) && (pointerLike(left) || op == "+")) {
                    const auto offsetID = pointerLike(left) ? rhs : lhs;
                    if (!(pointerLike(left) ? pointerOffset(file, offsetID, offset) : inLeft([&] { return pointerOffset(file, offsetID, offset); }))) return error;
                    return ptr;
                }
                if (offset == deferred || offset == error) return offset;
                return fail(ast(file).exprs[rhs.index].source, "type.pointer-offset", "Use an integer offset or subtract pointers of the same type.");
            }
            if (known == deferred) return noOperator(at);
            if (result.table[known].form != TypeForm::Primitive || !TypeTable::width(result.table[known].name)) {
                if (!concreteType(known) || (membersOf(known) && !membersOf(known)->completeBody)) return deferred;
                return noOperator(at);
            }
            if (op == "<<" || op == ">>") {
                if (leftLiteral) left = inLeft([&] { return expression(file, lhs, fixedType(known)); });
                if (result.table[left].name.starts_with('f')) return fail(ast(file).exprs[lhs.index].source, "type.literal-integer", "The shifted operand must be an integer.");
                if (rightLiteral) right = expression(file, rhs, fixedType(result.table.primitive("u" + std::to_string(TypeTable::width(result.table[left].name)))));
                if (left == error || right == error) return error;
                if (right == deferred) return deferred;
                if (!result.table[right].name.starts_with('u')) return fail(ast(file).exprs[rhs.index].source, "type.literal-shift", "A typed shift count must be unsigned.");
                const auto count = readRecord(file, rhs).constantBits;
                if (!wrapping && count && *count >= TypeTable::width(result.table[left].name)) {
                    if (shortCircuited && constantNumber(inLeft([&]() -> const TypedExpression& { return record(file, lhs); }))) {
                        record(file, id).unevaluatedConstant = true;
                        return left;
                    }
                    return fail(ast(file).exprs[rhs.index].source, "type.literal-shift", "The shift count must be smaller than the operand width.");
                }
                return foldedBinary(file, id, inLeft([&]() -> const TypedExpression& { return record(file, lhs); }), rhs, op, left);
            }
            if (op != "+" && op != "-" && op != "*" && op != "/" && op != "%" && op != "&" && op != "|" && op != "^") return deferred;
            if (leftLiteral) left = inLeft([&] { return expression(file, lhs, fixedType(known)); });
            if (rightLiteral) right = expression(file, rhs, fixedType(known));
            if (left == error || right == error) return error;
            if (left == deferred || right == deferred) return deferred;
            if (result.table[right].form != TypeForm::Primitive || !TypeTable::width(result.table[right].name)) {
                if (!concreteType(right) || (membersOf(right) && !membersOf(right)->completeBody)) return deferred;
                return noOperator(ast(file).exprs[rhs.index].source);
            }
            if ((op == "%" || op == "&" || op == "|" || op == "^") && (result.table[left].name.starts_with('f') || result.table[right].name.starts_with('f')))
                return fail(ast(file).exprs[rhs.index].source, "type.literal-integer", "This operator requires integer operands.");
            if (result.table.accepts(left, right, false)) {
                finish(file, rhs, right, left, false);
                return foldedBinary(file, id, inLeft([&]() -> const TypedExpression& { return record(file, lhs); }), rhs, op, left);
            }
            if (result.table.accepts(right, left, false)) {
                inLeft([&] { return finish(file, lhs, left, right, false); });
                return foldedBinary(file, id, inLeft([&]() -> const TypedExpression& { return record(file, lhs); }), rhs, op, right);
            }
            return fail(ast(file).exprs[rhs.index].source, "type.mismatch", "These numeric operands have no common type.");
        }
    };
} // namespace AOO::Frontend