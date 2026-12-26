#pragma once

#include "InitializerChecker.hpp"

namespace AOO::Frontend {
    template<typename Derived>
    struct ComparisonChecker : InitializerChecker<TypeChecker> {
        using InitializerChecker<TypeChecker>::InitializerChecker;

    protected:
        inline Derived& checker() { return static_cast<Derived&>(*this); }

        inline ID equalityType(ID value, std::set<ID>& visiting, bool builtinOnly = false) {
            const auto boolean = result.table.primitive("bool");
            value = result.table.valueType(value);
            const auto& shape = result.table[value];
            if (
                TypeTable::width(shape.name)
                || shape.name == "bool"
                || shape.form == TypeForm::Pointer
                || shape.form == TypeForm::Nullable
                || comparableCallable(shape)
            ) return boolean;
            if (shape.form == TypeForm::Array) {
                const auto& element = result.table[shape.parts.front()];
                return TypeTable::width(element.name) || element.name == "bool" ? boolean : error;
            }
            if (value == deferred || shape.form == TypeForm::Parameter) return deferred;
            if (!builtinOnly && (ownOperator(value, "==", 2, 0) || mayHaveTraitMembers(value))) return deferred;
            const auto* members = membersOf(value);
            if (!members || !members->enumeration || result.table[enumTag(*members)].name == "void") return error;
            for (auto parent : visiting)
                if (result.table[parent].declaration == shape.declaration && !hasTypeArgument(parent, value)) return deferred;
            visiting.insert(value);
            ID answer = boolean;
            for (const auto& [name, target] : members->names) {
                if (target.kind != "variant") continue;
                const auto ref = *identityOf(target);
                if (const auto payload = variantItem(ref).payload) {
                    const auto supports = equalityType(specializeType(value, type(ref.file, *payload)), visiting);
                    if (supports != boolean) answer = supports;
                    if (answer == error) break;
                }
            }
            visiting.erase(value);
            return answer;
        }

        inline std::optional<ID> builtinComparison(FileID file, ExprID id, const ExprID* left, ID a,
            const ExprID* right, ID b, std::string_view op) {
            if (a == deferred || b == deferred) return {};
            const auto boolean = result.table.primitive("bool");
            const bool equality = op == "==" || op == "!=";
            const auto& x = result.table[a];
            const auto& y = result.table[b];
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
            if (
                equality
                && x.form == TypeForm::Array
                && y.form == TypeForm::Array
                && x.parts == y.parts
                && result.table[x.parts.front()].form == TypeForm::Primitive
            ) {
                const auto l = record(file, *left).constantValue, r = record(file, *right).constantValue;
                if (l && r) {
                    const auto& one = result.table[*l].elements;
                    const auto& two = result.table[*r].elements;
                    bool same = one.size() == two.size();
                    const auto& element = result.table[x.parts.front()].name;
                    for (std::size_t i = 0, j = 0; same && i < one.runs.size(); ) {
                        const auto [endA, partA] = one.runs[i];
                        const auto [endB, partB] = two.runs[j];
                        const auto aBits = *result.table[partA].bits, bBits = *result.table[partB].bits;
                        if (element == "f32") same = std::bit_cast<float>(static_cast<std::uint32_t>(aBits)) == std::bit_cast<float>(static_cast<std::uint32_t>(bBits));
                        else if (element == "f64") same = std::bit_cast<double>(aBits) == std::bit_cast<double>(bBits);
                        else same = aBits == bBits;
                        if (endA <= endB) ++i;
                        if (endB <= endA) ++j;
                    }
                    record(file, id).constantBits = same == (op == "==");
                }
                return boolean;
            }
            if (equality && a == b) {
                if (x.name == "bool") {
                    foldComparison(file, id, *left, *right, a, op);
                    return boolean;
                }
                if (comparableCallable(x)) return boolean;
                if (const auto* members = membersOf(a); members && members->enumeration) {
                    if (enumTag(*members) != result.table.primitive("void")) {
                        std::set<ID> visiting;
                        if (equalityType(a, visiting, true) == boolean) {
                            if (left && right) {
                                const auto l = knownValue(file, *left, a);
                                const auto r = knownValue(file, *right, a);
                                if (result.table[l].variant && result.table[r].variant
                                    && result.table[l].elements.size() == 0 && result.table[r].elements.size() == 0)
                                    record(file, id).constantBits = (result.table[l].variant == result.table[r].variant) == (op == "==");
                            }
                            return boolean;
                        }
                    }
                }
            }
            if (equality && (x.form == TypeForm::Pointer || x.form == TypeForm::Nullable || y.form == TypeForm::Pointer || y.form == TypeForm::Nullable)) {
                if (result.table.accepts(a, b, false)) { finish(file, *right, b, a, false); return boolean; }
                if (result.table.accepts(b, a, false)) { finish(file, *left, a, b, false); return boolean; }
            }
            return {};
        }

        // Speculative expression checks can evaluate defaults, constraints and
        // declaration conditions. Keep diagnostics and instances local to the trial.
        template <typename Apply>
        inline auto checkingTrial(Apply apply) -> decltype(apply(std::declval<Derived&>())) {
            Derived trial = checker();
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
                ArgumentFailure failure;
                const auto signature = checker.selectOperator(file, id, match, owner, 0, operand, actual, &failure, nullptr, deferred, probe);
                if (failure.parameter) return checker.argumentFailure(at, failure);
                if (signature.index <= inferred.index) return signature;
                const auto& parts = checker.result.table[signature].parts;
                if (parts.size() != 3 || !checker.result.table.accepts(parts[2], actual, true)) return deferred;
                if (!checker.operatorDecl(*match.ref).comptimeParameters)
                    return actual == deferred
                        ? checker.expression(file, operand, fixedType(parts[2]), true)
                        : actual;
                return checker.record(file, operand).type;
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
                const auto prior = record(file, candidate.operand);
                const auto actual = tryMatch(checker(), candidate, nullptr);
                if (candidate.actual != deferred) record(file, candidate.operand) = prior;
                if (actual == error) return error;
                if (actual.index <= inferred.index) return {};
                auto& checked = record(file, id);
                if (equalityPart) {
                    checked.equalityOperator = candidate.match.ref;
                    checked.equalityInstance = candidate.match.instance;
                    checked.equalityReversed = candidate.right;
                }
                else {
                    checked.target = candidate.match.ref;
                    checked.instance = candidate.match.instance;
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
            checked.equalityInstance.reset();
            checked.equalityConversion.reset();
            checked.comparisonReversed = false;
            checked.equalityReversed = false;
            checked.builtin = {};
            const auto* left = std::get_if<ExprID>(&test.left);
            const auto* right = std::get_if<ExprID>(&test.right);
            const auto typeComparison = [&] {
                const auto a = aliasOperand(file, test.left), b = aliasOperand(file, test.right);
                checked.builtin = "type-comparison";
                if (a == error || b == error) return error;
                if ((concreteType(a) || genericDeclaration(a)) && (concreteType(b) || genericDeclaration(b)))
                    checked.constantBits = (a == b) == (interner.text(test.operation) == "==");
                return boolean;
            };
            if (!left || !right) return typeComparison();
            if (namesType(file, *left) || namesType(file, *right)) return typeComparison();
            const auto op = interner.text(test.operation);
            auto constants = literals(file);
            if (constants.matches(*left) && constants.matches(*right)) return constants.compare(id, *left, *right, op);
            const auto at = ast(file).exprs[id.index].source;
            const OperatorOperandScope reuse{checker(), at};
            const auto a = probeOperand(file, *left);
            const auto b = probeOperand(file, *right);
            if (a == error || b == error) return error;
            const auto traitObject = [&](std::optional<ID> type) {
                return type && result.table[*type].form == TypeForm::TraitImplementation;
            };
            if (traitObject(a) || traitObject(b))
                return fail(at, "type.operator-operand", "A trait implementation object cannot be an operator operand.");
            const auto leftKind = argumentKind(file, *left), rightKind = argumentKind(file, *right);
            const bool simpleLeft = leftKind == ArgumentKind::Contextual, simpleRight = rightKind == ArgumentKind::Contextual;
            const auto needsType = [&](ExprID operand) { return requiresOperandType(file, operand) || constants.matches(operand); };
            const auto natural = [&](Derived& checker, bool fallback) {
                const auto independently = [&](ExprID operand, std::optional<ID> type, bool simple) {
                    return type ? *type : simple ? deferred : checker.expression(file, operand);
                };
                auto x = independently(*left, a, simpleLeft), y = independently(*right, b, simpleRight);
                // The built-in contexts apply to the operand itself. They don't
                // propagate a type into the branches of if or match.
                const auto builtinContext = [&](ID other, ExprID operand) {
                    if (other.index <= inferred.index) return false;
                    const auto& type = checker.result.table[other];
                    auto numbers = checker.literals(file);
                    if (numbers.matches(operand)) return TypeTable::width(type.name) && numbers.fits(operand, other);
                    if (op != "==" && op != "!=") return false;
                    const auto& syntax = ast(file).exprs[ungroup(file, operand).index].syntax;
                    if (const auto* literal = std::get_if<LiteralExpr>(&syntax); literal && interner.text(literal->spelling) == "void")
                        return type.form == TypeForm::Nullable;
                    if (const auto* members = checker.membersOf(other))
                        return members->enumeration && checker.enumTag(*members) != checker.result.table.primitive("void");
                    return false;
                };
                if (x == error || y == error) return std::pair{x, y};
                if (!a && simpleLeft && (fallback || builtinContext(y, *left))) x = checker.expression(file, *left, fixedType(y));
                if (!b && simpleRight && (fallback || builtinContext(x, *right))) y = checker.expression(file, *right, fixedType(x));
                return std::pair{x, y};
            };
            const auto primary = op == "!=" ? std::string_view{"=="} : op == "<=" || op == ">=" ? op.substr(0, 1) : op;
            if (a && b) {
                if (auto builtin = builtinComparison(file, id, left, *a, right, *b, op)) return *builtin;
            }
            else if ((!a || builtinOperator(*a, primary, 2)) && (!b || builtinOperator(*b, primary, 2))) {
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

            if (auto value = comparisonOperator(file, id, primary, *left, a, *right, b, false)) {
                if (*value == error || primary == op || op == "!=") return *value;
                const auto x = record(file, *left).type, y = record(file, *right).type;
                std::set<ID> visiting;
                if (x == y && equalityType(x, visiting, true) == boolean) {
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
                    std::set<ID> visiting;
                    const auto supports = equalityType(x, visiting, true);
                    return supports == error ? fail(at, "type.comparison", "Each enum payload must support equality.") : supports;
                }
            }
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
                    if (signature.index <= inferred.index) return signature;
                    return result.table[signature].parts.front();
                }
                if (shape.form == TypeForm::Parameter) return deferred;
                if (const auto* members = membersOf(source); members && !members->completeBody) return deferred;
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
            if (const auto op = record(file, head.iterable).iterationOperator) {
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
            pattern = result.table.valueType(pattern);
            const auto badBinding = [&](std::string_view code, std::string_view message) {
                fail(head.at.source, std::string(code), std::string(message));
                bind(head.name, fixedType(error));
            };
            if (element == error) {
                bind(head.name, fixedType(error));
                return;
            }
            if (head.type && result.table[want].name == "void"
                && !dependsOnParameter(ast(file).types[head.type->index].source)) {
                badBinding("type.iteration-type", "A loop binding cannot be declared with the type void.");
                return;
            }
            if (result.table[actual].name == "void" && result.table[pattern].name == "void") {
                badBinding("type.iteration-type", "This iterator produces no value to bind. Use for void in iterable.");
                return;
            }
            if (view && mut && result.table[element].form != TypeForm::Mutable) {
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
        }
    };
} // namespace AOO::Frontend