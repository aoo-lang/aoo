#pragma once

#include "InitializerChecker.hpp"

namespace AOO::Frontend {
    template<typename Derived>
    struct ComparisonChecker : InitializerChecker<TypeChecker> {
        using InitializerChecker<TypeChecker>::InitializerChecker;

    protected:
        inline Derived& checker() { return static_cast<Derived&>(*this); }

        inline ID elementOperator(FileID file, ExprID id, ID element, ElementEquality& operators) {
            const auto boolean = result.table.primitive("bool");
            if (operators.contains(element)) return boolean;
            const auto at = ast(file).exprs[id.index].source;
            auto match = lookupOperator(at, element, "==", 2, 0, {}, deferred, false);
            if (match.failed) return error;
            if (match.ambiguous) return fail(at, "type.ambiguous-operator", "More than one visible trait supplies equality for this element type.");
            if (!match.ref) return deferred;
            ArgumentFailure rejected;
            const auto signature = selectOperator(file, id, match, element, 0, id, element, &rejected,
                nullptr, deferred, nullptr, nullptr, true);
            if (signature.index <= inferred.index) return signature;
            const auto& parts = result.table[signature].parts;
            if (parts.size() != 3 || parts.front() != boolean || !result.table.accepts(parts[2], element, true)) return deferred;
            if (!match.instance) {
                const auto found = result.operatorInstances.find({match.ref->file, match.ref->declaration.index, element});
                if (found != result.operatorInstances.end()) match.instance = found->second;
            }
            operators.emplace(element, EqualityOperator{*match.ref, match.instance});
            return boolean;
        }

        struct EqualityResult {
            ID type;
            std::set<ID> assumptions{};
            std::set<ID> specializations{};
            bool blockedBySpecialization = false;
        };

        struct EqualityQuery {
            FileID file;
            ExprID expression;
            ElementEquality* operators;
            std::set<ID> visiting{};
            std::map<std::pair<ID, bool>, EqualityResult> results{};
        };

        inline ID equalityType(ID value, bool builtinOnly = false, FileID file = {}, ExprID id = {},
            ElementEquality* operators = nullptr) {
            EqualityQuery query{file, id, operators};
            return equalityType(query, value, builtinOnly).type;
        }

        inline EqualityResult equalityType(EqualityQuery& query, ID value, bool builtinOnly = false) {
            const auto boolean = result.table.primitive("bool");
            value = result.table.valueType(value);
            const auto& shape = result.table[value];
            if (
                TypeTable::width(shape.name)
                || shape.name == "bool" || shape.name == "void"
                || shape.form == TypeForm::Pointer
                || shape.form == TypeForm::Nullable
                || comparableCallable(shape)
            ) return {boolean};
            if (value == deferred || shape.form == TypeForm::Parameter) return {deferred};
            const auto overloaded = [&]() -> EqualityResult {
                if (!builtinOnly && query.operators) return {elementOperator(query.file, query.expression, value, *query.operators)};
                if (!builtinOnly && (ownOperator(value, "==", 2, 0) || mayHaveTraitMembers(value))) return {deferred};
                return {error};
            };
            if (query.visiting.contains(value)) return {boolean, {value}};
            const auto blocks = [&](ID parent, ID child) {
                return parent != child && result.table[parent].declaration == result.table[child].declaration
                    && !hasTypeArgument(parent, child);
            };
            const auto key = std::pair{value, builtinOnly};
            // Only an ancestor of the same generic declaration can change
            // the expansion limit for enums visited by this answer.
            if (const auto found = query.results.find(key); found != query.results.end()
                && std::ranges::none_of(found->second.specializations, [&](ID child) {
                    return std::ranges::any_of(query.visiting, [&](ID parent) { return blocks(parent, child); });
                })) return found->second;
            const auto check = [&]() -> EqualityResult {
                if (shape.form == TypeForm::Array || shape.form == TypeForm::Slice) {
                    auto element = equalityType(query, shape.parts.front());
                    if (element.type != boolean) {
                        element.type = overloaded().type;
                        element.assumptions.clear();
                    }
                    return element;
                }
                const auto* members = membersOf(value);
                if (!members || !members->enumeration || result.table[enumTag(*members)].name == "void") return overloaded();
                if (std::ranges::any_of(query.visiting, [&](ID parent) { return blocks(parent, value); }))
                    return {.type = deferred, .blockedBySpecialization = true};
                query.visiting.insert(value);
                EqualityResult answer{boolean};
                if (!shape.parts.empty()) answer.specializations.insert(value);
                for (const auto& [name, target] : members->names) {
                    if (target.kind != "variant") continue;
                    const auto ref = *identityOf(target);
                    if (const auto payload = variantItem(ref).payload) {
                        auto child = equalityType(query, specializeType(value, type(ref.file, *payload)));
                        if (child.type != boolean) answer.type = child.type;
                        answer.specializations.merge(child.specializations);
                        answer.blockedBySpecialization |= child.blockedBySpecialization;
                        if (answer.type == error) break;
                        answer.assumptions.merge(child.assumptions);
                    }
                }
                query.visiting.erase(value);
                answer.assumptions.erase(value);
                // A back edge assumes this enum can use structural equality.
                // Resolve that assumption transitively, or discard dependent
                // answers so an overload can be selected on a later visit.
                for (auto it = query.results.begin(); it != query.results.end();) {
                    auto& assumptions = it->second.assumptions;
                    if (!assumptions.erase(value)) ++it;
                    else if (answer.type == boolean && !answer.blockedBySpecialization) {
                        assumptions.insert(answer.assumptions.begin(), answer.assumptions.end());
                        it->second.specializations.insert(answer.specializations.begin(), answer.specializations.end());
                        ++it;
                    } else it = query.results.erase(it);
                }
                if (answer.type != boolean) {
                    answer.type = overloaded().type;
                    answer.assumptions.clear();
                }
                return answer;
            };
            auto answer = check();
            if (!answer.blockedBySpecialization) query.results.emplace(key, answer);
            return answer;
        }

        inline bool constantEqualityType(ID id, std::map<ID, bool>& memo) {
            const auto& type = result.table[id];
            if (type.form == TypeForm::Primitive) return type.name != "^";
            if (type.form == TypeForm::Array || type.form == TypeForm::Slice)
                return constantEqualityType(result.table.valueType(type.parts.front()), memo);
            const auto* members = membersOf(id);
            if (!members || !members->enumeration || result.table[enumTag(*members)].name == "void") return false;
            auto [saved, fresh] = memo.try_emplace(id, true);
            if (!fresh) return saved->second;
            const bool known = std::ranges::all_of(members->names, [&](const auto& item) {
                const auto& target = item.second;
                if (target.kind != "variant") return true;
                const auto ref = *identityOf(target);
                const auto payload = variantItem(ref).payload;
                return !payload || constantEqualityType(specializeType(id, this->type(ref.file, *payload)), memo);
            });
            return saved->second = known;
        }

        inline bool equalConstants(ID left, ID right) const {
            const auto& a = result.table[left];
            const auto& b = result.table[right];
            if (a.variant != b.variant || a.elements.size() != b.elements.size()) return false;
            if (a.bits && b.bits) {
                const auto& name = result.table[a.parts.front()].name;
                if (name == "f32") return std::bit_cast<float>(static_cast<std::uint32_t>(*a.bits)) == std::bit_cast<float>(static_cast<std::uint32_t>(*b.bits));
                if (name == "f64") return std::bit_cast<double>(*a.bits) == std::bit_cast<double>(*b.bits);
                return a.bits == b.bits;
            }
            for (std::size_t i = 0, j = 0; i < a.elements.runs.size(); ) {
                const auto [endA, partA] = a.elements.runs[i];
                const auto [endB, partB] = b.elements.runs[j];
                if (!equalConstants(partA, partB)) return false;
                if (endA <= endB) ++i;
                if (endB <= endA) ++j;
            }
            return true;
        }

        inline std::optional<ID> builtinComparison(FileID file, ExprID id, const ExprID* left, ID a,
            const ExprID* right, ID b, std::string_view op) {
            if (a == deferred || b == deferred) return {};
            const auto boolean = result.table.primitive("bool");
            const bool equality = op == "==" || op == "!=";
            const auto& x = result.table[a];
            const auto& y = result.table[b];
            const auto foldEquality = [&] {
                const auto l = knownValue(file, *left, a), r = knownValue(file, *right, b);
                if (l != deferred && r != deferred && !hasAddressConstant(l) && !hasAddressConstant(r))
                    record(file, id).constantBits = equalConstants(l, r) == (op == "==");
            };
            if (x.name == "^" || y.name == "^") return result.table.primitive("^");
            if (TypeTable::width(x.name) && TypeTable::width(y.name)) {
                if (result.table.accepts(a, b, false)) {
                    finish(file, *right, b, a, false);
                    foldComparison(file, id, *left, *right, a, op);
                    return boolean;
                }
                if (result.table.accepts(b, a, false)) {
                    finish(file, *left, a, b, false);
                    foldComparison(file, id, *left, *right, b, op);
                    return boolean;
                }
            }
            const auto sequence = [](TypeForm form) { return form == TypeForm::Array || form == TypeForm::Slice; };
            if (equality && sequence(x.form) && sequence(y.form)
                && result.table.valueType(x.parts.front()) == result.table.valueType(y.parts.front())) {
                const auto element = result.table.valueType(x.parts.front());
                std::map<ID, bool> constants;
                ElementEquality operators;
                if (equalityType(element, false, file, id, &operators) != boolean) return {};
                if (operators.empty() && constantEqualityType(element, constants)) foldEquality();
                record(file, id).elementEquality = std::move(operators);
                return boolean;
            }
            if (equality && a == b) {
                if (x.name == "void") {
                    const auto nullLiteral = [&](ExprID operand) {
                        const auto* literal = std::get_if<LiteralExpr>(&ast(file).exprs[ungroup(file, operand).index].syntax);
                        return literal && interner.text(literal->spelling) == "void";
                    };
                    if (nullLiteral(*left) || nullLiteral(*right)) return {};
                    record(file, id).builtin = "void-comparison";
                    foldEquality();
                    return boolean;
                }
                if (x.name == "bool") {
                    foldComparison(file, id, *left, *right, a, op);
                    return boolean;
                }
                if (comparableCallable(x)) return boolean;
                if (const auto* members = membersOf(a); members && members->enumeration) {
                    if (enumTag(*members) != result.table.primitive("void")) {
                        std::map<ID, bool> constants;
                        ElementEquality operators;
                        if (equalityType(a, true, file, id, &operators) == boolean) {
                            if (operators.empty() && constantEqualityType(a, constants)) foldEquality();
                            record(file, id).elementEquality = std::move(operators);
                            return boolean;
                        }
                    }
                }
            }
            if (equality && (x.form == TypeForm::Pointer || x.form == TypeForm::Nullable || y.form == TypeForm::Pointer || y.form == TypeForm::Nullable)) {
                if ((evaluatingDefault || constantUse || storedGlobalValues.contains({file, id.index}))
                    && (needsRelocation(knownValue(file, *left, a)) || needsRelocation(knownValue(file, *right, b))))
                    return fail(ast(file).exprs[id.index].source, "type.address-constant", "An address constant cannot be compared at compile time.");
                if (result.table.accepts(a, b, false)) { finish(file, *right, b, a, false); return boolean; }
                if (result.table.accepts(b, a, false)) { finish(file, *left, a, b, false); return boolean; }
            }
            return {};
        }

        // Speculative expression checks can evaluate defaults, constraints and
        // declaration conditions. Keep diagnostics and instances local to the trial.
        template <typename Apply>
        inline auto checkingTrial(Apply apply) -> decltype(apply(std::declval<Derived&>())) {
            Derived trial = [&] {
                struct BorrowInputs {
                    ProgramTypes& parent;
                    explicit BorrowInputs(ProgramTypes& parent) : parent(parent) { parent.trialCopies(true); }
                    ~BorrowInputs() { parent.trialCopies(false); }
                } borrow{result};
                return checker();
            }();
            trial.result.diagnostics.clear();
            trial.expressionError = nullptr;
            trial.speculative = true;
            std::deque<FunctionInstance> frames;
            std::deque<Scope> scopes;
            std::map<FunctionInstance*, FunctionInstance*> remapped;
            const auto copyFrame = [&](FunctionInstance* original, std::size_t instance) -> FunctionInstance* {
                if (!original) return nullptr;
                auto [found, fresh] = remapped.try_emplace(original);
                if (fresh)
                    found->second = instance < result.instances.size() && original == &result.instances[instance]
                        ? &trial.result.instances[instance] : &frames.emplace_back(*original);
                return found->second;
            };
            trial.current = copyFrame(current, currentID);
            for (auto& caller : trial.constantCallers) {
                caller.instance = copyFrame(caller.instance, caller.id);
                caller.bindings = &scopes.emplace_back(*caller.bindings);
            }
            trial.expansionOwner = copyFrame(expansionOwner, result.instances.size());
            std::optional<DefaultEvaluation> evaluating;
            if (evaluatingDefault) trial.evaluatingDefault = &evaluating.emplace(*evaluatingDefault);
            return apply(trial);
        }

        inline std::optional<ID> comparisonOperator(FileID file, ExprID id, std::string_view op, ExprID left, std::optional<ID> a,
            ExprID right, std::optional<ID> b, bool equalityPart) {
            const auto at = ast(file).exprs[id.index].source;
            const auto reversed = op == "<" ? ">" : op == ">" ? "<" : "==";
            struct Choice {
                OperatorMatch match;
                ID owner;
                ID actual;
                ExprID self;
                ExprID operand;
                bool right;
            };
            const auto tryMatch = [&](Derived& checker, Choice& choice, ComparisonProbe* probe) {
                auto& [match, owner, actual, self, operand, onRight] = choice;
                if (owner == deferred) {
                    owner = checker.expression(file, self);
                    if (owner.index <= inferred.index) return owner;
                    match = checker.lookupOperator(at, owner, onRight ? reversed : op, 2, 0, {}, deferred, false);
                    if (match.failed) return error;
                    if (match.ambiguous)
                        return checker.fail(at, "type.ambiguous-operator", "More than one visible trait supplies this comparison on an operand.");
                    if (!match.ref) return deferred;
                }
                const auto operandPattern = actual == deferred ? checker.operatorOperandPattern(file, self, owner, match, 0) : deferred;
                if (checker.checkingDefinitions && checker.dependentVariantContext(operandPattern)) {
                    auto expected = unboundOperand();
                    expected.pattern = operandPattern;
                    if (checker.expression(file, operand, expected) == error) return error;
                }
                ArgumentFailure failure;
                const auto signature = checker.selectOperator(file, id, match, owner, 0, operand, actual, &failure, nullptr, deferred, probe);
                if (failure.parameter) return checker.argumentFailure(at, failure);
                // The declaration can supply a contextual type before the
                // receiver has a concrete operator instance.
                if (checker.checkingDefinitions && signature == deferred && operandPattern.index > inferred.index)
                    return checker.expression(file, operand, fixedType(operandPattern), true);
                if (signature.index <= inferred.index) return signature;
                const auto& parts = checker.result.table[signature].parts;
                if (parts.size() != 3 || !checker.result.table.accepts(parts[2], actual, true)) return deferred;
                if (!checker.operatorDecl(*match.ref).comptimeParameters)
                    return actual == deferred
                        ? checker.expression(file, operand, {parts[2], operandPattern == deferred ? parts[2] : operandPattern}, true)
                        : actual;
                return checker.readRecord(file, operand).type;
            };

            std::vector<Choice> candidates;
            for (const bool onRight : {false, true}) {
                const auto owner = onRight ? b : a;
                const auto self = onRight ? right : left;
                const auto other = onRight ? a : b;
                const auto actual = other.value_or(deferred);
                const auto operand = onRight ? left : right;
                OperatorMatch match{};
                if (owner) {
                    match = lookupOperator(at, *owner, onRight ? reversed : op, 2, 0, {}, deferred, false);
                    if (match.failed) return error;
                    if (match.ambiguous) return fail(at, "type.ambiguous-operator", "More than one visible trait supplies this comparison on an operand.");
                    if (!match.ref) continue;
                }
                else if (argumentKind(file, self) == ArgumentKind::Contextual) continue;
                // The same declaration, receiver and argument types deduce
                // the same compile-time arguments.
                if (match.ref && !candidates.empty() && candidates.front().match.ref == match.ref && candidates.front().owner == owner
                    && actual != deferred && candidates.front().actual == actual) continue;
                candidates.push_back({match, owner.value_or(deferred), actual, self, operand, onRight});
            }
            if (candidates.empty()) return {};

            const auto apply = [&](Choice& candidate) -> std::optional<ID> {
                const auto prior = readRecord(file, candidate.operand);
                const auto actual = tryMatch(checker(), candidate, nullptr);
                if (candidate.actual != deferred) record(file, candidate.operand) = prior;
                if (actual == error) return error;
                if (actual.index <= inferred.index) return {};
                auto& checked = record(file, id);
                if (equalityPart) {
                    checked.equalityOperator = candidate.match.ref;
                    checked.equalityInstance = candidate.match.instance;
                    checked.equalityTrait = candidate.match.trait;
                    checked.equalityReversed = candidate.right;
                }
                else {
                    checked.target = candidate.match.ref;
                    checked.instance = candidate.match.instance;
                    checked.comparisonTrait = candidate.match.trait;
                    checked.comparisonReversed = candidate.right;
                }
                return result.table.primitive("bool");
            };
            // With no competing candidate there is no other deduction to
            // protect. Preserve the ordinary call diagnostics on this path.
            if (candidates.size() == 1 && candidates.front().match.ref) return apply(candidates.front());

            Choice* selected = nullptr;
            std::optional<DeclarationRef> selectedSource;
            std::string selectedOwner;
            std::vector<Diagnostic> rejected;
            for (auto& candidate : candidates) {
                const auto& [match, owner, actual, self, operand, onRight] = candidate;
                auto source = match.ref;
                auto ownerName = result.table.spelling(owner);
                const auto sig = match.ref && !match.trait && !operatorDecl(*match.ref).comptimeParameters
                    && !operatorDecl(*match.ref).condition ? knownOperatorSignature(*match.ref, owner) : deferred;
                bool applies = false;
                if (sig.index > inferred.index && actual != deferred) {
                    applies = result.table.accepts(result.table[sig].parts[2], actual, true);
                }
                else {
                    ComparisonProbe probe;
                    auto [matched, target, targetOwner, ambiguous, issues] = checkingTrial([&](Derived& trial) {
                        auto attempt = candidate;
                        const auto result = tryMatch(trial, attempt, &probe);
                        return std::tuple{result.index > inferred.index, attempt.match.ref, trial.result.table.spelling(attempt.owner),
                            attempt.match.ambiguous, std::move(trial.result.diagnostics)};
                    });
                    if (probe.invalidCondition || ambiguous || std::ranges::any_of(issues, [](const Diagnostic& issue) {
                        return issue.code == "type.trait-condition-cycle" || issue.code == "type.duplicate-implementation";
                    })) {
                        for (auto& diagnostic : issues) fail(std::move(diagnostic));
                        return error;
                    }
                    applies = matched && std::ranges::none_of(issues, [](const auto& diagnostic) {
                        return diagnostic.severity == DiagnosticSeverity::Error;
                    });
                    source = target;
                    ownerName = std::move(targetOwner);
                    if (!applies && target && rejected.empty()) rejected = std::move(issues);
                }
                if (!applies) continue;
                if (selected)
                    return fail(at, "type.ambiguous-operator", "Both operands supply an applicable comparison operator.", {}, {
                        {operatorDecl(*selectedSource).operation.at.source, "Candidate on " + selectedOwner, true},
                        {operatorDecl(*source).operation.at.source, "Candidate on " + ownerName, true}
                    });
                selected = &candidate;
                selectedSource = source;
                selectedOwner = std::move(ownerName);
            }
            if (!selected) {
                if (rejected.empty()) return {};
                for (auto& diagnostic : rejected) fail(std::move(diagnostic));
                return error;
            }
            return apply(*selected);
        }

        inline ID comparison(FileID file, ExprID id, const ComparisonExpr& test) {
            const auto boolean = result.table.primitive("bool");
            auto& checked = record(file, id);
            checked.target.reset();
            checked.instance.reset();
            checked.equalityOperator.reset();
            checked.elementEquality.clear();
            checked.equalityInstance.reset();
            checked.comparisonTrait.reset();
            checked.equalityTrait.reset();
            checked.equalityConversion.reset();
            checked.comparisonReversed = false;
            checked.equalityReversed = false;
            checked.builtin = {};
            const auto* left = std::get_if<ExprID>(&test.left);
            const auto* right = std::get_if<ExprID>(&test.right);
            const auto typeComparison = [&] {
                const auto comparisonType = [&](TypeOrExpr operand, TypeOrExpr other) {
                    const auto before = result.diagnostics.size();
                    const auto value = typeArgument(file, operand);
                    if (value != error || !openTypeDeclaration(file, operand)) return value;
                    const auto at = operandRange(file, operand);
                    const auto name = operandName(file, operand);
                    const auto otherName = operandName(file, other);
                    if (name && name->name && otherName && otherName->name && otherName->target.kind == "comptime-parameter") {
                        for (auto& issue : result.diagnostics | std::views::drop(before))
                            if (issue.code == "type.deduction-missing" && issue.range == at)
                                issue.help = "Write " + diagnosticCode(std::string(interner.text(*name->name)) + " in "
                                    + std::string(interner.text(*otherName->name))) + " to match any instantiation.";
                    }
                    markDefinitionOperation(before, at);
                    return value;
                };
                checked.builtin = "type-comparison";
                const auto a = comparisonType(test.left, test.right);
                if (a == error) return error;
                const auto b = comparisonType(test.right, test.left);
                if (b == error) return error;
                if (concreteType(a) && concreteType(b))
                    checked.constantBits = (a == b) == (interner.text(test.operation) == "==");
                else if (checkingCursorMethodCondition && (a == b || cursorBranchProves([&](FileID file, const ExprSyntax& syntax) {
                    const auto* comparison = std::get_if<ComparisonExpr>(&syntax);
                    if (!comparison || interner.text(comparison->operation) != "==") return false;
                    const auto isType = [&](TypeOrExpr operand) {
                        const auto* expr = std::get_if<ExprID>(&operand);
                        return !expr || namesType(file, *expr);
                    };
                    if (!isType(comparison->left) && !isType(comparison->right)) return false;
                    const auto left = typeArgument(file, comparison->left), right = typeArgument(file, comparison->right);
                    return (a == left && b == right) || (a == right && b == left);
                }))) checked.constantBits = interner.text(test.operation) == "==";
                return boolean;
            };
            if (!left || !right) return typeComparison();
            if (namesType(file, *left) || namesType(file, *right)) return typeComparison();
            const auto op = interner.text(test.operation);
            const auto qualifiedVoid = [&](ExprID operand) {
                return std::holds_alternative<PostfixExpr>(ast(file).exprs[ungroup(file, operand).index].syntax)
                    && voidOperand(file, operand);
            };
            if ((op == "==" || op == "!=") && (qualifiedVoid(*left) || qualifiedVoid(*right))) return typeComparison();
            auto constants = literals(file);
            if (constants.matches(*left) && constants.matches(*right)) return constants.compare(id, *left, *right, op);
            const auto at = ast(file).exprs[id.index].source;
            const OperatorOperandScope reuse{checker(), at};
            const auto leftKind = argumentKind(file, *left), rightKind = argumentKind(file, *right);
            const auto a = leftKind == ArgumentKind::Quoted ? std::nullopt : probeOperand(file, *left);
            const auto b = rightKind == ArgumentKind::Quoted ? std::nullopt : probeOperand(file, *right);
            if (a == error || b == error) return error;
            const auto diverges = [&](std::optional<ID> type) { return type && result.table[*type].name == "^"; };
            if (diverges(a) || diverges(b)) {
                const auto x = a ? *a : expression(file, *left);
                const auto y = b ? *b : expression(file, *right);
                return x == error || y == error ? error : result.table.primitive("^");
            }
            const auto traitObject = [&](std::optional<ID> type) {
                return type && result.table[*type].form == TypeForm::TraitImplementation;
            };
            if (traitObject(a) || traitObject(b))
                return fail(at, "type.operator-operand", "A trait implementation object cannot be an operator operand.");
            const bool simpleLeft = !a || leftKind == ArgumentKind::Contextual;
            const bool simpleRight = !b || rightKind == ArgumentKind::Contextual;
            const auto needsType = [&](ExprID operand) { return requiresOperandType(file, operand) || constants.matches(operand); };
            if (checkingDefinitions) {
                const auto checkContext = [&](ExprID operand, ExprID peer, std::optional<ID> actual, std::optional<ID> other) {
                    if (actual || !other) return true;
                    const auto pattern = expressionPattern(file, peer);
                    return !dependentReceiverType(pattern) || expression(file, operand, {*other, pattern}) != error;
                };
                const bool leftOK = checkContext(*left, *right, a, b);
                const bool rightOK = checkContext(*right, *left, b, a);
                if (!leftOK || !rightOK) return error;
            }
            const auto natural = [&](Derived& checker, bool fallback) {
                const auto independently = [&](ExprID operand, std::optional<ID> type, bool simple) {
                    return type ? *type : simple ? deferred : checker.expression(file, operand);
                };
                auto x = independently(*left, a, simpleLeft), y = independently(*right, b, simpleRight);
                const auto sequence = [&](ID type) {
                    const auto form = checker.result.table[type].form;
                    return form == TypeForm::Array || form == TypeForm::Slice;
                };
                const auto encoding = [&](ID type) {
                    const auto& name = checker.result.table[checker.result.table.valueType(type)].name;
                    return name == "u8" || name == "u16" || name == "u32";
                };
                const auto textType = [&](ID other) {
                    if (sequence(other)) {
                        const auto element = checker.result.table.valueType(checker.result.table[other].parts.front());
                        if (encoding(element)) return checker.result.table.wrap(TypeForm::Slice, element);
                    }
                    return deferred;
                };
                const auto branched = [&](ExprID operand) {
                    const auto& syntax = ast(file).exprs[ungroup(file, operand).index].syntax;
                    return std::holds_alternative<IfExpr>(syntax) || std::holds_alternative<MatchExpr>(syntax);
                };
                const auto builtinContext = [&](ID other, ExprID operand) {
                    if (other.index <= inferred.index) return false;
                    const auto& type = checker.result.table[other];
                    auto numbers = checker.literals(file);
                    if (numbers.matches(operand)) return TypeTable::width(type.name) && numbers.fits(operand, other);
                    const auto& syntax = ast(file).exprs[ungroup(file, operand).index].syntax;
                    if (branched(operand) && TypeTable::width(type.name)) return true;
                    if (op != "==" && op != "!=") return false;
                    if (const auto* literal = std::get_if<LiteralExpr>(&syntax); literal && interner.text(literal->spelling) == "void")
                        return type.form == TypeForm::Nullable;
                    if (const auto* members = checker.membersOf(other))
                        return members->enumeration && checker.enumTag(*members) != checker.result.table.primitive("void");
                    return false;
                };
                if (x == error || y == error) return std::pair{x, y};
                const auto quote = [&](ExprID operand, ID other) {
                    const auto* literal = std::get_if<LiteralExpr>(&ast(file).exprs[ungroup(file, operand).index].syntax);
                    const bool character = literal && literal->tokenKind == TokenKind::Character;
                    const auto expected = character ? (encoding(other) ? other : deferred) : textType(other);
                    return checker.expression(file, operand, fixedType(expected));
                };
                if (leftKind == ArgumentKind::Quoted && rightKind != ArgumentKind::Quoted) x = quote(*left, y);
                if (rightKind == ArgumentKind::Quoted) y = quote(*right, x);
                if (leftKind == ArgumentKind::Quoted && rightKind == ArgumentKind::Quoted) x = quote(*left, y);
                const auto contextual = [&](ExprID operand, ArgumentKind kind, ID other, ExprID peer) {
                    if (sequence(other)) {
                        const auto& syntax = ast(file).exprs[ungroup(file, operand).index].syntax;
                        if (const auto* list = std::get_if<InitializerExpr>(&syntax);
                            list && !list->named && !list->hole && list->items.empty() && checker.result.table[other].form == TypeForm::Slice
                            && argumentKind(file, peer) == ArgumentKind::Quoted)
                            return checker.expression(file, operand, fixedType(other));
                        auto context = fixedType(deferred);
                        if ((op == "==" || op == "!=") && branched(operand)) context.stringLiteral = textType(other);
                        return fallback || context.stringLiteral != deferred ? checker.expression(file, operand, context) : deferred;
                    }
                    if (builtinContext(other, operand) || (fallback && kind == ArgumentKind::Contextual))
                        return checker.expression(file, operand, {other, checker.expressionPattern(file, peer)});
                    return fallback ? checker.expression(file, operand) : deferred;
                };
                if (!a && leftKind != ArgumentKind::Quoted) x = contextual(*left, leftKind, y, *right);
                if (!b && rightKind != ArgumentKind::Quoted) y = contextual(*right, rightKind, x, *left);
                return std::pair{x, y};
            };
            const auto primary = op == "!=" ? std::string_view{"=="} : op == "<=" || op == ">=" ? op.substr(0, 1) : op;
            const auto numeric = [&](ID type) {
                const auto& operand = result.table[type];
                return operand.form == TypeForm::Primitive && TypeTable::width(operand.name) != 0;
            };
            const auto everyValue = [&](this const auto& visit, ExprID expr, const auto& accept) -> bool {
                const auto id = ungroup(file, expr);
                const auto& syntax = ast(file).exprs[id.index].syntax;
                const auto arm = [&](const BodySyntax& body) {
                    const auto* value = std::get_if<ExprID>(&body);
                    return value && visit(*value, accept);
                };
                if (const auto* branch = std::get_if<IfExpr>(&syntax)) return arm(branch->thenBranch) && arm(branch->otherwise);
                if (const auto* match = std::get_if<MatchExpr>(&syntax)) return !match->body.arms.empty()
                    && std::ranges::all_of(match->body.arms, [&](const auto& item) { return arm(item.body); });
                return accept(id);
            };
            const auto fixedTypeOf = [&](ExprID value) -> ID {
                const auto& syntax = ast(file).exprs[value.index].syntax;
                if (const auto* literal = std::get_if<LiteralExpr>(&syntax);
                    literal && (literal->tokenKind == TokenKind::Integer || literal->tokenKind == TokenKind::Float)) {
                    const auto token = interner.text(literal->spelling);
                    const auto suffix = NumericLiteral(token, literal->tokenKind == TokenKind::Float).suffix;
                    return suffix.empty() ? deferred : result.table.primitive(suffix);
                }
                if (!std::holds_alternative<NameExpr>(syntax)) return deferred;
                const auto* entry = use(file, value);
                if (!entry) return deferred;
                if (const auto& binding = entry->target.binding) {
                    const auto& scope = lexicalBindings(*entry);
                    if (const auto found = scope.find({binding->file, binding->begin}); found != scope.end())
                        return result.table.valueType(found->second);
                }
                if (const auto* ref = identity(entry))
                    if (const auto found = global.declared.find({ref->file, ref->declaration.index, ref->declarator}); found != global.declared.end())
                        return result.table.valueType(found->second);
                return deferred;
            };
            const auto fixedBuiltin = [&](ID known, ExprID contextual) {
                const auto& shape = result.table[known];
                if (shape.form == TypeForm::Primitive && (shape.name == "u8" || shape.name == "u16" || shape.name == "u32")) {
                    const auto* literal = std::get_if<LiteralExpr>(&ast(file).exprs[ungroup(file, contextual).index].syntax);
                    if (literal && literal->tokenKind == TokenKind::Character)
                        return compatibleQuote(interner.text(literal->spelling), true, known, false);
                }
                if (numeric(known) && everyValue(contextual, [&](ExprID value) {
                    if (constants.matches(value)) return constants.fits(value, known);
                    const auto type = fixedTypeOf(value);
                    return numeric(type) && result.table.accepts(known, type, false);
                })) return true;
                if (op != "==" && op != "!=") return false;
                if (shape.form == TypeForm::Nullable && nullableLiteral(file, contextual)) return true;
                if (const auto* members = membersOf(known); members && members->enumeration && everyValue(contextual, [&](ExprID value) {
                    return fixedTypeOf(value) == known || namedEmptyVariant(file, value, known);
                })) {
                    return enumTag(*members) != result.table.primitive("void") && equalityType(known, true) == boolean;
                }
                if (shape.form != TypeForm::Array && shape.form != TypeForm::Slice) return false;
                const auto element = result.table.valueType(shape.parts.front());
                const auto& encoding = result.table[element].name;
                if (encoding != "u8" && encoding != "u16" && encoding != "u32") return false;
                const auto expected = result.table.wrap(TypeForm::Slice, element);
                return everyValue(contextual, [&](ExprID value) {
                    const auto* literal = std::get_if<LiteralExpr>(&ast(file).exprs[value.index].syntax);
                    if (literal && literal->tokenKind == TokenKind::String)
                        return compatibleQuote(interner.text(literal->spelling), false, expected, false);
                    const auto& fixed = result.table[fixedTypeOf(value)];
                    return fixed.form == TypeForm::Slice && result.table.valueType(fixed.parts.front()) == element;
                });
            };
            if (a && b) {
                if (auto builtin = builtinComparison(file, id, left, *a, right, *b, op)) return *builtin;
            } else if ((a && !b && fixedBuiltin(*a, *right)) || (b && !a && fixedBuiltin(*b, *left))) {
                // The operand form and its context establish built-in
                // compatibility without speculatively checking the program.
                const auto [x, y] = natural(checker(), false);
                if (x == error || y == error) return error;
                if (auto builtin = builtinComparison(file, id, left, x, right, y, op)) return *builtin;
            }
            else if ((!a || builtinOperator(*a, primary, 2)) && (!b || builtinOperator(*b, primary, 2))
                && !(a && numeric(*a) && constants.matches(*right)) && !(b && numeric(*b) && constants.matches(*left))) {
                const bool builtinApplies = checkingTrial([&](Derived& trial) {
                    const auto [x, y] = natural(trial, false);
                    return x != error && y != error && trial.builtinComparison(file, id, left, x, right, y, op).has_value()
                        && std::ranges::none_of(trial.result.diagnostics,
                            [](const Diagnostic& diagnostic) { return diagnostic.severity == DiagnosticSeverity::Error; });
                });
                if (builtinApplies) {
                    const auto [x, y] = natural(checker(), false);
                    if (auto builtin = builtinComparison(file, id, left, x, right, y, op)) return *builtin;
                }
            }

            if ((a && hasCompoundHole(*a)) || (b && hasCompoundHole(*b))) {
                if (auto value = comparisonOperator(file, id, primary, *left, a, *right, b, false)) return *value;
                const auto x = a ? *a : expression(file, *left, unboundOperand());
                const auto y = b ? *b : expression(file, *right, unboundOperand());
                if (x == error || y == error) return error;
                return unknownHoleOperation();
            }
            if (auto value = comparisonOperator(file, id, primary, *left, a, *right, b, false)) {
                if (*value == error || primary == op || op == "!=") return *value;
                const auto x = readRecord(file, *left).type, y = readRecord(file, *right).type;
                if (x == y && equalityType(x, true) == boolean) {
                    record(file, id).builtin = "inclusive-comparison";
                    return boolean;
                }
                // Test built-in equality on the types selected by the strict
                // comparison. Any conversions belong only to the equality arm.
                if (auto conversion = x != y && builtinOperator(x, "==", 2) && builtinOperator(y, "==", 2)
                        ? checkingTrial([&](Derived& trial) -> std::optional<ComparisonConversion> {
                    auto& l = trial.record(file, *left).conversions;
                    auto& r = trial.record(file, *right).conversions;
                    l.clear();
                    r.clear();
                    if (!trial.builtinComparison(file, id, left, x, right, y, "==")) return {};
                    if (!l.empty()) return ComparisonConversion{false, std::move(l)};
                    return ComparisonConversion{true, std::move(r)};
                }) : std::nullopt) {
                    auto& typed = record(file, id);
                    typed.builtin = "inclusive-comparison";
                    if (!conversion->steps.empty()) typed.equalityConversion = std::move(conversion);
                    return boolean;
                }
                if (auto equal = comparisonOperator(file, id, "==", *left, x, *right, y, true)) return *equal;
                return fail(at, "type.comparison", "An inclusive comparison also requires equality for these operands.");
            }
            const auto pending = [&](std::optional<ID> value) {
                return value && (*value == deferred || result.table[*value].form == TypeForm::Parameter);
            };
            if (pending(a) || pending(b)) return deferred;
            const auto unsupported = [&] { return fail(at, "type.comparison", "These operands do not support this comparison."); };
            if (!a && !b && simpleLeft && simpleRight && needsType(*left) && needsType(*right))
                return unsupported();
            const auto [x, y] = natural(checker(), true);
            if (x == error || y == error) return error;
            if (auto builtin = builtinComparison(file, id, left, x, right, y, op)) return *builtin;
            if (x == deferred || y == deferred || result.table[x].form == TypeForm::Parameter || result.table[y].form == TypeForm::Parameter)
                return deferred;
            if ((op == "==" || op == "!=") && x == y) {
                if (const auto* members = membersOf(x); members && members->enumeration) {
                    if (enumTag(*members) == result.table.primitive("void"))
                        return fail(at, "type.untagged-equality", "An untagged enum has no equality operator.");
                    const auto supports = equalityType(x, true);
                    return supports == error ? fail(at, "type.comparison", "Each enum payload must support equality.") : supports;
                }
            }
            const auto sequenceElement = [&](ID id) -> std::optional<ID> {
                const auto& type = result.table[id];
                if (type.form == TypeForm::Slice || type.form == TypeForm::Array) return result.table.valueType(type.parts.front());
                return {};
            };
            if ((op == "==" || op == "!="))
                if (const auto p = sequenceElement(x), q = sequenceElement(y); p && q)
                    return fail(at, "type.comparison", "These sequences cannot compare elements of type "
                        + diagnosticCode(result.table.spelling(*p)) + " and " + diagnosticCode(result.table.spelling(*q)) + ".");
            return unsupported();
        }

        inline ID iteratorStep(SourceRange at, ID yielded, ID returned) {
            const auto* module = &index.graph.modules.front();
            for (auto name : {"std", "iterator"}) {
                const auto symbol = interner.find(name);
                if (!symbol) { module = nullptr; break; }
                const auto child = module->children.find(*symbol);
                if (child == module->children.end()) { module = nullptr; break; }
                module = &index.graph.modules[child->second.index];
            }
            const auto name = interner.find("Step");
            if (!module || !name)
                return fail(at, "type.iterator-step-missing", "Resuming this iterator requires std:iterator:Step.");
            const auto binding = module->lookupPathStep(*name, false, true);
            const auto* item = std::get_if<ModuleBinding>(&binding);
            const auto* ref = item ? std::get_if<DeclarationRef>(item) : nullptr;
            if (!ref)
                return fail(at, "type.iterator-step-missing", "Resuming this iterator requires std:iterator:Step.");
            const auto malformed = [&] {
                return fail(at, "type.iterator-step-shape", "std:iterator:Step must declare type parameters and the variants Yielded(Y) and Returned(R), in that order, with Returned as a failure variant.");
            };
            const auto* decl = std::get_if<EnumDecl>(&syntaxOf(*ref));
            if (!decl || !decl->name || !decl->parameters || decl->parameters->items.size() != 2 || decl->condition) return malformed();
            const auto& params = *decl->parameters;
            for (const auto& param : params.items)
                if (!param.category || interner.text(*param.category) != "type" || param.pack || param.constraint) return malformed();
            const auto* members = membersOf(nominal(*ref, *decl->name));
            if (!members || !members->completeBody || enumTag(*members) == result.table.primitive("void")) return malformed();
            const Site key{ref->file, ref->declaration.index};
            collectParameters(key, params, typeParameters);
            const auto generic = typeParameters.find(key);
            if (generic == typeParameters.end() || generic->second.parameters.size() != 2) return malformed();
            const auto& variants = decl->body.variants;
            if (variants.size() != 3 || !std::holds_alternative<FailureSection>(variants[1])) return malformed();
            for (std::size_t i = 0; i < 2; ++i) {
                const auto* variant = std::get_if<Variant>(&variants[i * 2]);
                if (!variant || !variant->name || !variant->payload
                    || interner.text(variant->name->symbol) != (i == 0 ? "Yielded" : "Returned")
                    || type(ref->file, *variant->payload) != generic->second.parameters[i]) return malformed();
            }
            auto shape = result.table[nominal(*ref, *decl->name)];
            shape.parts = {yielded, returned};
            const auto id = internType(std::move(shape), at);
            instantiationSites.try_emplace(id, at);
            return permittedType(id, at) ? id : error;
        }

        inline ID iterationSignature(FileID file, ExprID operand, OperatorMatch& match, ID owner) {
            const auto& op = operatorDecl(*match.ref);
            if (!checkingDefinitions || concreteType(owner) || result.table[owner].form == TypeForm::TraitSelf)
                return selectOperator(file, operand, match, owner, 0);
            if (match.trait || op.condition || op.comptimeParameters || !op.result) return deferred;
            return specializeType(owner, memberSignature(*match.ref, *op.result, op.parameters, owner));
        }

        inline ID iteratorType(FileID file, ExprID operand, ID source, bool mutableItem, ID expected = deferred) {
            const auto& shape = result.table[source];
            if (shape.form == TypeForm::Iterator || source == error || source == deferred || shape.name == "^") return source;
            const auto at = ast(file).exprs[operand.index].source;
            if (shape.form == TypeForm::TraitImplementation)
                return fail(at, "type.operator-operand", "A trait implementation object cannot be an iteration operand.");
            const auto* post = std::get_if<PostfixExpr>(&ast(file).exprs[ungroup(file, operand).index].syntax);
            const bool grant = post && interner.text(post->operation) == "!";
            const bool mutableTemporary = mutableItem && category(file, operand) == ValueCategory::Prvalue;
            if (shape.form == TypeForm::Slice && grant)
                return fail(at, "type.iterable", "A slice has no mutable iteration operator.");
            if (shape.form != TypeForm::Range && shape.form != TypeForm::InclusiveRange && shape.form != TypeForm::Array && shape.form != TypeForm::Slice) {
                auto match = lookupOperator(at, source, grant || mutableTemporary ? "in!" : "in", 1, 0);
                if (match.failed) return error;
                if (mutableTemporary && !grant && !match.ambiguous) {
                    const auto fits = match.ref && (expected.index <= inferred.index || checkingTrial([&](Derived& trial) {
                        auto candidate = match;
                        const auto signature = trial.iterationSignature(file, operand, candidate, source);
                        const auto& sig = trial.result.table[signature];
                        return !sig.parts.empty() && trial.result.table.accepts(expected, sig.parts.front(), false);
                    }));
                    if (!fits) match = lookupOperator(at, source, "in", 1, 0);
                }
                if (match.failed) return error;
                if (match.ambiguous) return fail(at, "type.ambiguous-operator", "More than one visible trait supplies this iteration operator.");
                if (match.ref && operatorDecl(*match.ref).result) {
                    const auto signature = iterationSignature(file, operand, match, source);
                    auto& checked = record(file, operand);
                    checked.iterationOperator = match.ref;
                    checked.iterationInstance = match.instance;
                    checked.iterationTrait = match.trait;
                    if (signature.index <= inferred.index) return signature;
                    return result.table[signature].parts.front();
                }
                if (shape.form == TypeForm::Parameter) return deferred;
                if (hasCompoundHole(source)) { explainFailure(); return error; }
                return fail(at, "type.iterable", grant ? "This value does not provide a mutable iteration operator." : "This value does not provide an iteration operator.");
            }
            if ((shape.form == TypeForm::Array || shape.form == TypeForm::Slice)
                && !checkObjectSize(shape.form == TypeForm::Array ? source : shape.parts.front(), at)) return error;
            auto element = shape.parts.front();
            if (shape.form != TypeForm::Slice && (grant || mutableTemporary))
                element = result.table.wrap(TypeForm::Mutable, element);
            const auto pointer = result.table.wrap(TypeForm::Pointer, element);
            return result.table.intern({TypeForm::Iterator, {}, {pointer, result.table.primitive("void")}});
        }

        inline void loopBinding(FileID file, StmtID id, const IteratorFor& head, ID source, ID iter, ID binding, bool mut) {
            auto& checked = statementRecord(file, id);
            checked.iterator = iter;
            const bool view = result.table[source].form != TypeForm::Iterator;
            checked.iterationView = view;
            if (!head.name) return;
            if (iter == error || iter == deferred || result.table[iter].name == "^") {
                bind(head.name, fixedType(iter == error ? error : deferred));
                return;
            }
            const auto element = iterationElement(iter, view);
            const auto actual = result.table.valueType(element);
            const auto want = result.table.valueType(binding);
            auto pattern = expressionPattern(file, head.iterable);
            if (const auto op = readRecord(file, head.iterable).iterationOperator) {
                if (const auto& returns = operatorDecl(*op).result) pattern = specializeType(pattern, type(op->file, *returns));
            }
            if (view && result.table[pattern].form != TypeForm::Iterator) {
                if (result.table[pattern].form == TypeForm::Range || result.table[pattern].form == TypeForm::InclusiveRange
                    || result.table[pattern].form == TypeForm::Array || result.table[pattern].form == TypeForm::Slice)
                    pattern = result.table[pattern].parts.front();
                else pattern = actual;
            } else if (result.table[pattern].form == TypeForm::Iterator) {
                pattern = iterationElement(pattern, view);
            } else pattern = actual;
            const bool writtenMutable = result.table[pattern].form == TypeForm::Mutable;
            pattern = result.table.valueType(pattern);
            const auto badBinding = [&](std::string_view code, std::string_view message) {
                fail(head.at.source, std::string(code), std::string(message));
                bind(head.name, fixedType(error));
            };
            if (element == error) {
                bind(head.name, fixedType(error));
                return;
            }
            if (head.type && checker().checkVoidStorage(file, *head.type, binding, "loop binding", true)) {
                bind(head.name, fixedType(error));
                return;
            }
            if (result.table[actual].name == "void" && result.table[pattern].name == "void") {
                if (!checker().storageDependsOn(file, head.iterable)) {
                    badBinding("type.iteration-type", "This iterator produces no value to bind. Use for void in iterable.");
                    return;
                }
                pattern = deferred;
            }
            if (view && mut && result.table[element].form != TypeForm::Mutable
                && !(result.table[actual].name == "void" && writtenMutable)) {
                badBinding("own.loop-grant", "The iterable must grant access to mutable elements.");
                return;
            }
            if (!result.table.accepts(want, actual, view)) {
                badBinding("type.iteration-type", view ? "The loop binding must match the element type."
                    : "The yielded value does not convert to the declared loop binding type.");
                return;
            }
            const bool inferredBinding = want == inferred || want == deferred;
            if (!inferredBinding) {
                checked.itemConversions = implicitConversions(actual, want);
                pattern = writtenPattern(file, *head.type, binding);
            }
            bind(head.name, bindingType({inferredBinding ? actual : want, pattern}, mut));
            checker().rememberStorageBinding(head.name, inferredBinding ? TypeOrExpr{head.iterable} : TypeOrExpr{*head.type});
        }
    };
} // namespace AOO::Frontend