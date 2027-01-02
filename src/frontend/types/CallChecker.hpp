#pragma once

#include "syntax/CompilerIdentifiers.hpp"

#include "PackCalls.hpp"

namespace AOO::Frontend {
    template<typename Derived>
    struct CallChecker : PackCalls<TypeChecker> {
        using PackCalls<TypeChecker>::PackCalls;

    protected:
        inline Derived& checker() { return static_cast<Derived&>(*this); }

        struct QualifiedOperatorTrial {
            bool viable = false;
            bool receiverMatches = false;
            bool operandError = false;
            ID failure = deferred;
            std::optional<Diagnostic> diagnostic{};
        };

        inline ID cArgument(FileID file, ExprID id, ID expected, bool variadic) {
            const auto& node = ast(file).exprs[id.index];
            ID actual;
            if (index.files.at(file)->hasError(node.source)) actual = error;
            else if (auto* group = std::get_if<GroupExpr>(&node.syntax)) {
                actual = cArgument(file, group->expression, expected, variadic);
                record(file, id).constantBits = record(file, group->expression).constantBits;
            }
            else if (const auto* prefix = std::get_if<PrefixExpr>(&node.syntax); prefix && interner.text(prefix->operation) == "dup")
                actual = cArgument(file, prefix->operand, expected, variadic);
            else if (variadic && literals(file).matches(id)) actual = literals(file).variadicNumber(id);
            else actual = result.table.valueType(infer(file, id, fixedType(expected), ExpressionUse::Consuming));
            if (actual != error && childDiverges(file, node.syntax)) actual = result.table.primitive("^");
            finish(file, id, actual, deferred, true);
            record(file, id).expected = expected;
            return actual;
        }

        inline ID cCall(FileID file, ExprID id, const NormalizedCall& call, DeclarationRef ref, const SemanticType& signature, DeductionMode mode) {
            const auto& arguments = call.arguments.items;
            const auto count = signature.parts.size() - 1;
            const auto& at = index.cImports.origins.at({ref.file, ref.declaration.index});
            const auto problem = [&](SourceRange site, std::string code, std::string message) {
                return fail(site, std::move(code), std::move(message), {}, {{at, "C declaration"}});
            };
            if (arguments.size() < count || (!index.cImports.external(ref)->variadic && arguments.size() != count))
                return problem(call.arguments.at.source, "type.argument-count", "Wrong number of arguments for this C function.");
            auto& checked = record(file, id);
            checked.arguments.emplace();
            bool valid = true;
            for (std::size_t i = 0; i < arguments.size(); ++i) {
                const auto& arg = arguments[i];
                if (arg.name || arg.useDefault || !arg.value)
                    return problem(arg.at.source, "type.c-argument", "A C function requires explicit positional arguments.");
                const auto expr = *arg.value;
                const auto want = i < count ? signature.parts[i + 1] : deferred;
                const auto firstDiagnostic = result.diagnostics.size();
                checked.arguments->push_back({expr, arg.at.source, i, call.frames[i].path});
                const auto actual = inExpansion(call.frames[i], [&] {
                    const auto input = cArgument(file, expr, want, i >= count);
                    if (mode == DeductionMode::Final) requireExpression(file, expr, input);
                    return input;
                });
                if (actual == error) {
                    const auto site = ast(file).exprs[expr.index].source;
                    for (auto n = firstDiagnostic; n < result.diagnostics.size(); ++n) {
                        auto& diagnostic = result.diagnostics[n];
                        const auto range = diagnostic.range;
                        if (range.file != site.file || range.begin < site.begin || range.end > site.end) continue;
                        if (!std::ranges::any_of(diagnostic.related, [](const auto& related) { return std::holds_alternative<CLocation>(related.location); }))
                            diagnostic.related.push_back({at, "C declaration"});
                    }
                    valid = false;
                    continue;
                }
                if (actual == deferred && mode != DeductionMode::Final) return deferred;
                if (actual == deferred || result.table[actual].name == "^") continue;
                auto outer = [&](ID t) -> const SemanticType& {
                    return result.table[result.table[t].form == TypeForm::Nullable ? result.table[t].parts.front() : t];
                };
                if (i < count) {
                    if (!result.table.sameCType(actual, want)) {
                        problem(arg.at.source, "type.c-argument", typeMismatch(result.table.spelling(want), result.table.spelling(actual), "Argument type mismatch."));
                        valid = false;
                    }
                    else if (outer(want).form == TypeForm::Pointer && result.table[outer(want).parts.front()].form == TypeForm::Mutable && result.table[outer(actual).parts.front()].form != TypeForm::Mutable) {
                        problem(arg.at.source, "type.c-pointee", "This C parameter requires a pointer to a mutable object.");
                        valid = false;
                    }
                }
                else {
                    const auto& shape = result.table[actual];
                    if (!cCompatible(actual) || (shape.form == TypeForm::Primitive && shape.name != "f64" && (shape.name == "f32" || TypeTable::width(shape.name) < 32))) {
                        problem(arg.at.source, "type.c-variadic-argument", "A variadic C argument must already have its promoted C type.");
                        valid = false;
                    }
                }
            }
            return valid ? signature.parts.front() : error;
        }

        inline ID operatorValue(FileID file, ExprID id, const PathExpr& path, ID expected) {
            const auto& operation = *path.segment.operation;
            const auto name = interner.text(*operation.spelling);
            const auto at = operation.nameSource();
            auto owner = pathOwner(file, id, path);
            if (isTraitPath(file, path, owner)) {
                const auto trait = pathTrait(file, path, owner, at);
                if (trait.index <= inferred.index) return trait;
                const auto& operators = traits.at(*result.table[trait].declaration).operators;
                for (auto ref : operators) if (operatorDecl(ref).operation.spelling == operation.spelling) {
                    record(file, id).target = ref;
                    record(file, id).traitDeclaration = ref;
                    return uncalledTraitPath(at);
                }
                return fail(at, "type.qualified-operator", "This trait has no operator with the requested name.");
            }
            if (owner.index <= inferred.index) return owner;
            std::optional<ID> trait;
            if (const auto& query = result.table[owner]; query.form == TypeForm::TraitImplementation) {
                if (query.parts.empty()) return queryMemberError(at);
                owner = query.parts.front();
                trait = query.parts[1];
            }
            const bool open = genericDeclaration(owner) || openPathAlias(file, path).has_value();
            const auto want = expectedClosureType(expected);
            if ((!open && !concreteType(owner)) || (open && want == deferred)) return deferred;
            OperatorMatch selected{};
            ID selectedSignature = deferred;
            ID selectedOwner = owner;
            for (std::size_t arity = 1; arity <= 2; ++arity) {
                if (want != deferred && result.table[want].parts.size() != arity + 1) continue;
                for (std::size_t receiver = 0; receiver < arity; ++receiver) {
                    const auto receiverType = want == deferred ? owner : result.table.valueType(result.table[want].parts[receiver + 1]);
                    if (open ? !matchesPathOwner(file, path, owner, receiverType, at) : receiverType != owner) continue;
                    auto match = trait ? lookupOperator(at, receiverType, name, arity, receiver, trait)
                        : OperatorMatch{ownOperator(receiverType, name, arity, receiver)};
                    if (match.failed) return error;
                    if (!match.ref) continue;
                    const auto& op = operatorDecl(*match.ref);
                    if (!op.comptimeParameters && want != deferred) {
                        const auto signature = operatorSignature(*match.ref, receiverType);
                        if (signature.index > inferred.index && runtimeType(signature) != runtimeType(want)) continue;
                    }
                    const auto signature = selectOperator(file, id, match, receiverType, receiver, {}, deferred, nullptr,
                        path.segment.arguments ? &*path.segment.arguments : nullptr, want);
                    if (signature == error) return error;
                    if (signature == deferred) continue;
                    if (selected.ref && selected.ref != match.ref)
                        return fail(at, "type.qualified-operator", "This path can name more than one operator form.");
                    selected = match;
                    selectedSignature = signature;
                    selectedOwner = receiverType;
                }
            }
            if (!selected.ref)
                return fail(at, "type.qualified-operator", "This path has no operator with the requested signature.");
            auto& checked = record(file, id);
            checked.target = selected.ref;
            checked.instance = selected.instance;
            if (auto found = result.operatorInstances.find({selected.ref->file, selected.ref->declaration.index, selectedOwner});
                !checked.instance && found != result.operatorInstances.end()) checked.instance = found->second;
            return selectedSignature;
        }

        inline ID traitPathReceiver(FileID file, NormalizedCall& call, std::size_t slot, ExpressionUse use, ID trait) {
            const auto& arg = call.arguments.items[slot];
            if (!arg.value) return fail(arg.at.source, "type.argument-count", "Supply an argument for the receiver.");
            const auto id = *arg.value;
            // Only a bare initializer or null value gets the receiver-specific diagnostic.
            const bool needsType = requiresOperandType(file, id);
            const auto cached = call.checked(slot);
            const auto actual = cached ? *cached : inExpansion(call.frames[slot], [&] {
                return expression(file, id, needsType ? unboundOperand() : fixedType(deferred), false, use);
            });
            call.remember(slot, actual);
            if (actual == deferred && needsType)
                return fail(arg.at.source, "type.argument-type", "The receiver has no expected type. Write its type explicitly.");
            const auto owner = result.table.valueType(actual);
            if (!concreteType(owner) || !concreteType(trait)) return actual == error ? error : deferred;
            return owner;
        }

        inline ID missingTraitReceiver(SourceRange at, ID owner, ID trait) {
            const auto& shape = result.table[owner];
            const auto pointeeImplements = shape.form == TypeForm::Pointer
                ? satisfies(runtimeType(shape.parts.front()), runtimeType(trait), at) : std::optional{false};
            if (!pointeeImplements) return error;
            return fail(at, "type.trait-missing",
                diagnosticCode(result.table.spelling(owner)) + " does not implement " + diagnosticCode(result.table.spelling(trait)) + ".",
                *pointeeImplements ? "Dereference the pointer explicitly, as in `*p`." : "");
        }

        inline ID namedTraitCall(FileID file, ExprID callee, const PathExpr& path, ID trait, const Arguments& args,
            std::optional<NormalizedCall>& normalized) {
            const auto& name = *path.segment.name;
            const auto at = name.at.source;
            trait = pathTrait(file, path, trait, at);
            if (trait.index <= inferred.index) return trait;
            auto& checked = record(file, callee);
            if (traitMember(checked, name, deferred, trait, false) == error) return error;
            if (!checked.traitDeclaration && hasTraitHole(trait)) {
                if (auto argsChecked = normalizeCall(file, args))
                    for (const auto& arg : argsChecked->arguments.items)
                        if (arg.value) expression(file, *arg.value, unboundOperand());
                return unknownHoleOperation();
            }
            const auto& fn = std::get<FunctionDecl>(syntaxOf(*checked.traitDeclaration));
            if (fn.parameters.items.empty() || !fn.parameters.items.front().receiver)
                return fail(at, "type.trait-path", "This method has no receiver. Call a static method as `(Trait in Type):method()`.");
            if (path.segment.arguments && !fn.comptimeParameters)
                return fail(path.segment.arguments->at.source, "type.argument-count", "This function has no compile-time parameters.");
            const auto before = result.diagnostics.size();
            if (checkingDefinitions && (runtimePacks(fn.parameters) || std::ranges::any_of(args.items, &Argument::expansion))
                && !checkNamedArguments(args.items, &fn.parameters)) return error;
            normalized = normalizeCall(file, args);
            if (!normalized) return before == result.diagnostics.size() ? deferred : error;
            const auto& items = normalized->arguments.items;
            const auto firstNamed = std::ranges::find_if(items, [](const auto& arg) { return arg.name.has_value(); });
            const auto misplaced = std::find_if(firstNamed, items.end(), [](const auto& arg) { return !arg.name && !arg.continuation; });
            if (misplaced != items.end())
                return fail(misplaced->at.source, "type.argument-style", "A positional argument cannot follow a named argument.");
            if (firstNamed == items.begin())
                return fail(args.at.source, "type.argument-count", "The call is missing an argument for the receiver.");
            const auto owner = traitPathReceiver(file, *normalized, 0, parameterUse(&fn, 0, fn.parameters.items.front().transfer), trait);
            if (owner.index <= inferred.index) {
                if (checkingDefinitions && owner == deferred) {
                    if (path.segment.arguments && fn.comptimeParameters) {
                        if (const auto pattern = methodPattern(*checked.traitDeclaration)) {
                            std::vector<ID> arguments(pattern->parameters.size(), deferred);
                            std::vector<bool> supplied(arguments.size());
                            ComptimeDefaultSites defaults;
                            const auto issue = explicitArguments(file, *path.segment.arguments, *fn.comptimeParameters,
                                *pattern, arguments, supplied, defaults, {}, trait);
                            if (issue == error) return error;
                        }
                    }
                    if (!runtimePacks(fn.parameters)) {
                        std::vector<std::size_t> slots;
                        if (!distribute(normalized->arguments, &fn.parameters, fn.parameters.items.size(), slots)) return error;
                        if (const auto symbolic = normalized->checked(0); symbolic && symbolic->index > inferred.index)
                            return finish(file, callee, traitMember(checked, name, *symbolic, trait, false), deferred, false);
                    }
                }
                return owner;
            }
            const auto receiver = normalized->arguments.items.front().at.source;
            const auto meets = satisfies(runtimeType(owner), runtimeType(trait), receiver);
            if (!meets) return error;
            if (!*meets) {
                if (hasCompoundHole(owner)) return unknownHoleOperation();
                return missingTraitReceiver(receiver, owner, trait);
            }
            return finish(file, callee, traitMember(checked, name, owner, trait, false), deferred, false);
        }

        inline ID qualifiedOperatorForm(FileID file, ExprID callee, const PathExpr& path, NormalizedCall& call, std::size_t receiver,
            ID owner, std::optional<ID> trait, bool direct, OperatorMatch match, std::optional<DeclarationRef> requirement,
            QualifiedOperatorTrial* trial = nullptr) {
            const auto& args = call.arguments;
            const auto& self = args.items[receiver];
            const auto* explicitArgs = path.segment.arguments ? &*path.segment.arguments : nullptr;
            const auto name = interner.text(*path.segment.operation->spelling);
            const auto at = ast(file).exprs[callee.index].source;
            const auto& param = operatorDecl(direct ? *requirement : *match.ref).parameters.items[receiver];
            const auto use = parameterUse(nullptr, receiver, param.transfer);
            if (direct) {
                record(file, callee).target = requirement;
                record(file, callee).traitDeclaration = requirement;
                owner = traitPathReceiver(file, call, receiver, use, *trait);
                if (trial) trial->operandError = call.checked(receiver) == error;
                if (owner.index <= inferred.index) return owner;
                const auto meets = satisfies(runtimeType(owner), runtimeType(*trait), self.at.source);
                if (!meets) return error;
                if (!*meets) return missingTraitReceiver(self.at.source, owner, *trait);
                if (trial) trial->receiverMatches = true;
                match = lookupOperator(at, owner, name, args.items.size(), receiver, trait);
                if (match.failed) return error;
                if (!match.ref) return fail(at, "type.qualified-operator", "This trait implementation has no matching operator form.");
            }
            else if (self.value) {
                const auto actual = inExpansion(call.frames[receiver], [&] {
                    return checkOperatorOperand(file, *self.value, call.checked(receiver), owner, use);
                });
                if (actual == error) return error;
                call.remember(receiver, actual);
                if (trial) trial->receiverMatches = true;
            }
            if (!requirement && trait && explicitArgs) requirement = match.ref;

            const auto other = receiver ? 0u : 1u;
            const auto operand = args.items.size() == 2 ? args.items[other].value : std::nullopt;
            const bool generic = operatorDecl(*match.ref).comptimeParameters.has_value();
            const auto sig = selectOperator(file, callee, match, owner, receiver, operand, call.checked(other).value_or(deferred),
                nullptr, explicitArgs, deferred, nullptr, operand ? &call.frames[other] : nullptr);
            if (sig.index <= inferred.index) return sig;
            if (operand) {
                const auto actual = inExpansion(call.frames[other], [&] {
                    if (generic) return record(file, *operand).type;
                    const auto& signature = result.table[sig];
                    return checkOperatorOperand(file, *operand, call.checked(other), signature.parts[other + 1],
                        parameterUse(nullptr, other, signature));
                });
                if (actual == error) return error;
                call.remember(other, actual);
            }

            auto& checked = record(file, callee);
            checked.target = match.ref;
            checked.traitDeclaration = requirement;
            if (direct) checked.trait = trait;
            checked.instance = match.instance;
            if (const auto instance = result.operatorInstances.find({match.ref->file, match.ref->declaration.index, owner});
                !checked.instance && instance != result.operatorInstances.end()) checked.instance = instance->second;
            return finish(file, callee, sig, deferred, false);
        }

        inline ID qualifiedOperator(FileID file, ExprID callee, const PathExpr& path, NormalizedCall& call) {
            const auto& args = call.arguments;
            const auto& operation = *path.segment.operation;
            const auto name = interner.text(*operation.spelling);
            const auto at = ast(file).exprs[callee.index].source;
            auto owner = pathOwner(file, callee, path);
            const bool direct = isTraitPath(file, path, owner);
            std::optional<ID> trait;
            if (direct) {
                trait = pathTrait(file, path, owner, operation.nameSource());
                if (trait->index <= inferred.index) return *trait;
            }
            else {
                if (owner.index <= inferred.index) return owner;
                if (const auto& query = result.table[owner]; query.form == TypeForm::TraitImplementation) {
                    if (query.parts.empty()) {
                        if (name != "if") return queryMemberError(at);
                    } else {
                        owner = query.parts.front();
                        trait = query.parts[1];
                    }
                }
            }
            if (!trait && name == "if" && args.items.size() == 1 && (result.table[owner].name == "bool"
                || result.table[owner].form == TypeForm::Nullable || result.table[owner].form == TypeForm::TraitImplementation)) {
                if (path.segment.arguments) return fail(path.segment.arguments->at.source, "type.argument-count", "This operator has no compile-time parameters.");
                record(file, callee).builtin = "condition";
                return finish(file, callee, callableType({TypeForm::Closure, {}, {result.table.primitive("bool"), owner}, {false}}), deferred, false);
            }
            OperatorMatch matches[2]{};
            std::optional<DeclarationRef> requirements[2]{};
            ID receiverTypes[2]{owner, owner};
            const bool open = !direct && !trait && (genericDeclaration(owner) || openPathAlias(file, path).has_value());
            std::vector<std::size_t> forms;
            for (std::size_t receiver = 0; receiver < std::min<std::size_t>(args.items.size(), 2); ++receiver) {
                if (direct) {
                    const auto& operators = traits.at(*result.table[*trait].declaration).operators;
                    requirements[receiver] = findOperator(operators, name, args.items.size(), receiver);
                    if (requirements[receiver]) forms.push_back(receiver);
                } else {
                    auto& receiverType = receiverTypes[receiver];
                    if (open) {
                        const auto& input = args.items[receiver];
                        if (!input.value) continue;
                        auto actual = call.checked(receiver);
                        if (!actual) actual = inExpansion(call.frames[receiver], [&] { return probeOperand(file, *input.value); });
                        if (actual == error) return error;
                        if (!actual || !concreteType(*actual)) continue;
                        receiverType = result.table.valueType(*actual);
                        if (!matchesPathOwner(file, path, owner, receiverType, at)) continue;
                        call.remember(receiver, *actual);
                    }
                    matches[receiver] = trait ? lookupOperator(at, receiverType, name, args.items.size(), receiver, trait)
                        : OperatorMatch{ownOperator(receiverType, name, args.items.size(), receiver)};
                    if (matches[receiver].failed) return error;
                    if (matches[receiver].ref) forms.push_back(receiver);
                }
            }
            const auto apply = [&](Derived& checker, NormalizedCall& prepared, std::size_t slot, QualifiedOperatorTrial* trial = nullptr) {
                return checker.qualifiedOperatorForm(file, callee, path, prepared, slot, receiverTypes[slot], trait, direct,
                    matches[slot], requirements[slot], trial);
            };
            if (forms.size() == 1) return apply(checker(), call, forms.front());
            if (forms.size() == 2) {
                const OperatorOperandScope reuse{checker(), args.at.source};
                for (std::size_t i = 0; i < 2; ++i) {
                    if (const auto expr = args.items[i].value) {
                        const auto actual = inExpansion(call.frames[i], [&] { return probeOperand(file, *expr); });
                        if (actual == error) return error;
                        if (actual) call.remember(i, *actual);
                    }
                }
                if (!open && !direct && !trait && !path.segment.arguments && concreteType(owner)) {
                    const auto fits = [&](std::size_t receiver) -> std::optional<bool> {
                        const auto match = *matches[receiver].ref;
                        const auto& declaration = operatorDecl(match);
                        if (declaration.condition || declaration.comptimeParameters) return {};
                        const auto sig = knownOperatorSignature(match, owner);
                        if (!concreteType(sig) || result.table[sig].parts.size() != 3) return {};
                        for (std::size_t slot = 0; slot < 2; ++slot) {
                            const auto want = result.table.valueType(slot == receiver ? owner : result.table[sig].parts[slot + 1]);
                            if (const auto actual = call.checked(slot)) {
                                if (!result.table.accepts(want, *actual, true)) return false;
                            } else if (args.items[slot].value) {
                                const auto compatible = inExpansion(call.frames[slot], [&] {
                                    return compatibleLiteral(file, *args.items[slot].value, want, false);
                                });
                                if (compatible != true) return compatible;
                            } else return {};
                        }
                        return true;
                    };
                    const auto left = fits(0);
                    if (left == true) return apply(checker(), call, 0);
                    if (left == false && fits(1) == true) return apply(checker(), call, 1);
                }
                const auto attempt = [&](std::size_t slot) {
                    return checkingTrial([&](Derived& checker) {
                        auto prepared = call;
                        QualifiedOperatorTrial outcome;
                        const auto sig = apply(checker, prepared, slot, &outcome);
                        const auto& diagnostics = checker.result.diagnostics;
                        const auto issue = std::ranges::find(diagnostics, DiagnosticSeverity::Error, &Diagnostic::severity);
                        const auto unknown = std::ranges::find_if(diagnostics, [&](const Diagnostic& diagnostic) {
                            if (diagnostic.code != "type.unknown-name") return false;
                            return std::ranges::any_of(args.items, [&](const Argument& arg) {
                                const auto range = arg.at.source;
                                return range.file == diagnostic.range.file && range.begin <= diagnostic.range.begin && diagnostic.range.end <= range.end;
                            });
                        });
                        outcome.operandError |= unknown != diagnostics.end();
                        outcome.viable = sig.index > inferred.index && issue == diagnostics.end();
                        outcome.failure = sig == error ? error : deferred;
                        if (unknown != diagnostics.end()) outcome.diagnostic = *unknown;
                        else if (issue != diagnostics.end()) outcome.diagnostic = *issue;
                        return outcome;
                    });
                };
                auto left = attempt(0);
                if (left.viable) return apply(checker(), call, 0);
                auto right = attempt(1);
                if (right.viable) return apply(checker(), call, 1);
                const bool preferRight = !left.operandError && (right.operandError || (!left.receiverMatches && right.receiverMatches));
                auto& failure = preferRight ? right : left;
                return failure.diagnostic ? fail(std::move(*failure.diagnostic)) : failure.failure;
            }
            if (trait) return fail(at, "type.qualified-operator", "This trait implementation has no matching operator form.");
            if (const auto* members = membersOf(owner)) {
                if (std::ranges::any_of(members->operators, [&](auto ref) { return operatorDecl(ref).operation.spelling == operation.spelling; }))
                    return fail(at, "type.qualified-operator", "This type has no matching operator form.");
                if (!members->completeBody) return deferred;
            }
            if (!concreteType(owner)) return deferred;
            return fail(operation.nameSource(), "resolve.type-member", "The type has no operator named " + diagnosticCode(FunctionInstance::operatorSpelling(name)) + ".");
        }

        inline ID genericMember(
            FileID file,
            TypeOrExpr id,
            const CallExpr* call,
            Expected expected,
            DeclarationRef ref,
            const FunctionDecl& fn,
            Site site,
            ID explicitOwner,
            DeductionMode mode,
            std::string_view receiver = {}
        ) {
            const auto* expr = std::get_if<ExprID>(&id);
            const auto callee = expr ? std::optional{ungroup(file, call ? call->callee : *expr)} : std::nullopt;
            const auto* path = callee ? std::get_if<PathExpr>(&ast(file).exprs[callee->index].syntax) : nullptr;
            const auto alias = path ? openPathAlias(file, *path) : std::nullopt;
            if (explicitOwner == error) return error;
            if (genericDeclaration(explicitOwner)) explicitOwner = deferred;
            const auto& node = ast(site.first).decls[site.second].syntax;
            const auto* rec = std::get_if<TypeDecl>(&node);
            const auto& name = rec ? rec->name : std::get<EnumDecl>(node).name;
            if (!name) return deferred;
            const auto& ownerList = rec ? rec->parameters : std::get<EnumDecl>(node).parameters;
            auto owner = nominal({site.first, DeclID{site.second}}, *name);
            GenericFunction pattern;
            ComptimeParameterList params{};
            if (ownerList) {
                const auto found = typeParameters.find(site);
                if (found == typeParameters.end()) return deferred;
                params = *ownerList;
                pattern = found->second;
                auto shape = result.table[owner];
                shape.parts = pattern.parameters;
                owner = result.table.intern(std::move(shape));
            }
            if (invalidParameters(fn.comptimeParameters) || invalidParameters(ownerList)) return error;
            std::optional<GenericFunction> original;
            std::optional<std::size_t> aliasParameters;
            if (alias) {
                original.emplace(std::move(pattern));
                const auto& declaration = std::get<AliasDecl>(syntaxOf(*alias));
                pattern = openAliasPattern(*alias, declaration, operandRange(file, path->base));
                if (pattern.signature.index <= inferred.index) return pattern.signature;
                params = *declaration.parameters;
                aliasParameters = pattern.parameters.size();
                explicitOwner = deferred;
            }
            if (fn.comptimeParameters) {
                const auto own = generics.find({ref.file, ref.declaration.index});
                if (own == generics.end()) return deferred;
                params.items.insert(params.items.end(), fn.comptimeParameters->items.begin(), fn.comptimeParameters->items.end());
                pattern.parameters.insert(pattern.parameters.end(), own->second.parameters.begin(), own->second.parameters.end());
            }
            auto* caller = std::exchange(current, nullptr);
            pattern.signature = signature(ref.file, fn.result, fn.parameters, TypeForm::Closure, owner);
            current = caller;
            if (alias) {
                owner = pathOwner(file, *callee, *path);
                pattern.signature = substitute(*original, pattern.signature, result.table[owner].parts);
            }
            if (!call) return genericValue(file, id, ref, fn, params, pattern, expected.type, owner, explicitOwner, aliasParameters);
            return genericCall(file, *expr, *call, expected, ref, fn, params, pattern, mode, owner, explicitOwner, receiver, nullptr, aliasParameters);
        }

        inline ID floatBitCall(FileID file, ExprID id, const NormalizedCall& call, const TypedExpression& callee,
            const MemberExpr* member, DeductionMode mode) {
            const auto& types = result.table[callee.type].parts;
            auto& checked = record(file, id);
            const auto& args = call.arguments;
            if (!call.pieces.empty() || args.items.size() != (member ? 0 : 1))
                return fail(args.at.source, "type.argument-count", member ? "`toBits` takes no arguments after its receiver." : "This bit conversion takes one argument.");
            if (member) {
                if (!member->dereference) {
                    const auto& receiver = record(file, member->operand);
                    checked.constantBits = receiver.constantBits;
                    checked.unevaluatedConstant = receiver.unevaluatedConstant;
                }
            }
            else {
                const auto& arg = args.items.front();
                const auto name = callee.builtin == "fromBits" ? "bits" : "self";
                if (arg.name && interner.text(arg.name->symbol) != name)
                    return fail(arg.name->at.source, "type.argument-name", "Unknown parameter " + diagnosticCode(interner.text(arg.name->symbol)) + ".");
                if (!arg.value) return fail(arg.at.source, "type.argument-count", "This parameter has no default argument.");
                const auto input = inExpansion(call.frames.front(), [&] {
                    const auto actual = expression(file, *arg.value, fixedType(types[1]), true);
                    if (mode == DeductionMode::Final) requireExpression(file, *arg.value, actual);
                    const auto& operand = record(file, *arg.value);
                    checked.constantBits = operand.constantBits;
                    checked.unevaluatedConstant = operand.unevaluatedConstant;
                    return actual;
                });
                if (input == error || (mode != DeductionMode::Final && !concreteType(input))) return input;
                checked.arguments = std::vector<TypedArgument>{{*arg.value, arg.at.source, 0, call.frames.front().path}};
            }
            checked.builtin = callee.builtin;
            return types.front();
        }

        inline bool compilerMessagePiece(FileID file, ExprID id, std::string& message) {
            id = ungroup(file, id);
            const auto& node = ast(file).exprs[id.index];
            if (const auto* format = std::get_if<FormatExpr>(&node.syntax)) {
                const auto opening = interner.text(format->opening);
                const bool raw = opening.contains('r') || opening.contains('#');
                for (const auto& piece : format->pieces) {
                    if (const auto* literal = std::get_if<FormatText>(&piece)) {
                        auto spelling = raw ? std::string("r\"") : std::string("\"");
                        appendFormatText(spelling, interner.text(literal->spelling), raw);
                        TypedExpression checked;
                        LiteralTyper{result.table, result.diagnostics, literal->at.source, checked, expressionError}
                            .quoted(spelling + '"', false, deferred);
                        if (!checked.stringUnits) return false;
                        for (auto unit : *checked.stringUnits) message += static_cast<char>(unit);
                    }
                    else if (!compilerMessagePiece(file, std::get<Interpolation>(piece).expression, message)) return false;
                }
                return true;
            }
            if (namesType(file, id) || writtenTraitCombination(file, id)) {
                const auto value = writtenTraitCombination(file, id) ? traitOperand(file, id) : aliasOperand(file, id);
                if (value.index <= inferred.index) return false;
                message += result.table.spelling(value);
                return true;
            }
            const auto actual = constantExpression(file, id, fixedType(deferred));
            if (actual == error) return false;
            const auto value = knownValue(file, id, actual);
            if (value.index > inferred.index && !hasAddressConstant(value)) {
                const auto& constant = result.table[value];
                const auto& shape = result.table[result.table.valueType(actual)];
                if ((shape.form == TypeForm::Array || shape.form == TypeForm::Slice)
                    && result.table[result.table.valueType(shape.parts.front())].name == "u8") {
                    std::uint64_t begin = 0;
                    for (const auto [end, item] : constant.elements.runs) {
                        message.append(end - begin, static_cast<char>(result.table[item].bits.value()));
                        begin = end;
                    }
                    return true;
                }
                if (shape.form == TypeForm::Primitive && constant.bits) {
                    message += result.table.spelling(value, true);
                    return true;
                }
                if (constant.variant) if (const auto* members = membersOf(actual); members && members->enumeration
                    && enumTag(*members) != result.table.primitive("void")) {
                    const auto [source, decl, slot] = *constant.variant;
                    const auto& item = variantItem({source, DeclID{decl}, slot});
                    if (item.name) {
                        message += interner.text(item.name->symbol);
                        return true;
                    }
                }
            }
            fail(node.source, "type.compiler-message", "Each diagnostic piece must denote a type, a trait or supported compile-time value.");
            return false;
        }

        std::set<std::tuple<FileID, std::size_t, std::optional<std::size_t>, ExpansionPath>> compilerDiagnostics;

        inline ID compilerError(FileID file, ExprID id, const Arguments& arguments, bool conditional) {
            const auto at = ast(file).exprs[id.index].source;
            const auto returns = result.table.primitive(conditional ? "void" : "^");
            record(file, id).builtin = conditional ? "compiler-error-if" : "compiler-error";
            if (checkingDefinitions) return returns;
            if (std::ranges::any_of(arguments.items, [](const auto& item) { return item.name.has_value(); }))
                return fail(arguments.at.source, "type.compiler-message", "A compiler diagnostic takes only positional arguments.");
            std::optional<ExprID> condition;
            if (conditional) {
                if (arguments.items.empty() || !arguments.items.front().value || arguments.items.front().expansion)
                    return fail(arguments.at.source, "type.compiler-condition", "Supply a compile-time known condition.");
                condition = arguments.items.front().value;
                const auto actual = constantExpression(file, *condition, fixedType(deferred));
                if (this->condition(file, *condition, actual) == error) return error;
                const auto selected = knownCondition(file, *condition);
                if (!selected) return failConstant(file, *condition, {"type.compiler-condition",
                    "The condition must be known at compile time.", operandRange(file, *condition)});
                for (const auto& item : arguments.items | std::views::drop(1)) if (item.value) markBranch(operandRange(file, *item.value), *selected);
                if (!*selected) return returns;
            }
            const auto instance = current && current->contains(at) ? std::optional{currentID} : std::nullopt;
            if (!compilerDiagnostics.emplace(file, id.index, instance, expansionContext().path).second) return returns;
            std::string message;
            const auto append = [&](const Argument& item) {
                const auto& deferred = names.at(file).compilerMessageDiagnostics;
                if (const auto pending = deferred.find(item.value->index); pending != deferred.end()) {
                    result.diagnostics.append_range(pending->second);
                    return false;
                }
                return compilerMessagePiece(file, *item.value, message);
            };
            for (const auto& item : arguments.items | std::views::drop(conditional ? 1 : 0)) {
                if (!item.value)
                    return fail(item.at.source, "type.compiler-message", "Supply a diagnostic message piece.");
                if (item.expansion) {
                    const auto frames = expand(item.at.source);
                    if (!frames) return error;
                    for (const auto& frame : *frames) if (!inExpansion(frame, [&] { return append(item); })) return error;
                }
                else if (!append(item)) return error;
            }
            if (message.empty()) {
                if (condition) {
                    const auto expression = operandRange(file, *condition);
                    const auto bytes = index.files.at(file)->sourceBytes;
                    const auto text = bytes.substr(std::min(bytes.size(), expression.begin), expression.end - expression.begin);
                    message = "The condition " + diagnosticCode(text) + " is true.";
                } else message = diagnosticCode("#error") + " was reached.";
            }
            result.diagnostics.push_back({"type.compiler-error", std::move(message), at});
            return returns;
        }

        inline ID callType(FileID file, ExprID id, const CallExpr& call, Expected expected, DeductionMode mode = DeductionMode::Final) {
            if (pathBase && pathBase->file == file) {
                const auto at = ast(file).exprs[id.index].source;
                if (pathBase->begin <= at.begin && at.end <= pathBase->end && pathWarnings.emplace(file, pathBase->begin).second)
                    result.diagnostics.push_back({"type.unevaluated-path", "A path uses only the static type. This call is never evaluated.", at, {}, DiagnosticSeverity::Warning});
            }
            const auto calleeID = ungroup(file, call.callee);
            const auto* name = std::get_if<NameExpr>(&ast(file).exprs[calleeID.index].syntax);
            if (name && name->compiler && name->name) {
                const auto* directive = compilerIdentifier(interner.text(name->name->symbol));
                if (directive && compilerDiagnostic(directive->arguments))
                    return compilerError(file, id, call.arguments, directive->arguments == CompilerArguments::ConditionAndMessage);
            }
            if (const auto* path = std::get_if<PathExpr>(&ast(file).exprs[calleeID.index].syntax); path && path->segment.name) {
                const auto* base = std::get_if<ExprID>(&path->base);
                const auto* name = base ? std::get_if<NameExpr>(&ast(file).exprs[base->index].syntax) : nullptr;
                const auto* compiler = name && name->compiler && name->name
                    ? compilerIdentifier(interner.text(name->name->symbol), interner.text(path->segment.name->symbol)) : nullptr;
                if (compiler && compiler->arguments == CompilerArguments::Expression) {
                    const auto& args = call.arguments.items;
                    if (args.size() != 1 || !args.front().value || args.front().name || args.front().expansion)
                        return fail(call.arguments.at.source, "type.argument-count", "`#arith:wrapping` takes one expression.");
                    const auto saved = std::exchange(wrapping, true);
                    const auto expr = *args.front().value;
                    auto value = expression(file, expr, expected);
                    wrapping = saved;
                    record(file, id).constantBits = record(file, expr).constantBits;
                    record(file, id).builtin = "wrapping";
                    return value;
                }
                if (compiler && compiler->arguments == CompilerArguments::OptionName) {
                    const bool flag = compiler->member == "flag";
                    const auto& args = call.arguments.items;
                    if (args.size() != 1 || args[0].name || args[0].expansion || !args[0].value)
                        return fail(call.arguments.at.source, "type.build-option", flag
                            ? "Expected one compile-time flag name." : "Expected one compile-time option name.");
                    const auto arg = *args[0].value;
                    const auto type = expression(file, arg);
                    if (type == error || type == deferred) return type;
                    const auto value = knownValue(file, arg, type);
                    const auto& shape = result.table[type];
                    if ((shape.form != TypeForm::Array && shape.form != TypeForm::Slice)
                        || result.table.valueType(shape.parts.front()) != result.table.primitive("u8") || value.index <= inferred.index)
                        return fail(args[0].at.source, "type.build-option", flag
                            ? "The flag name must be a compile-time known `u8` array or slice."
                            : "The option name must be a compile-time known `u8` array or slice.");
                    const auto& bytes = result.table[value].elements;
                    std::string spelling;
                    spelling.reserve(bytes.size());
                    for (std::size_t i = 0; i < bytes.size(); ++i)
                        spelling.push_back(static_cast<char>(result.table[bytes.at(i)].bits.value_or(0)));
                    const auto& input = *index.files.at(file);
                    record(file, id).builtin = "comptime-value";
                    if (flag) {
                        record(file, id).constantBits = input.buildFlags && input.buildFlags->contains(spelling);
                        return result.table.primitive("bool");
                    }
                    std::string_view text;
                    if (input.buildOptions) {
                        const auto found = input.buildOptions->find(spelling);
                        if (found != input.buildOptions->end()) text = found->second;
                    }
                    return LiteralTyper{result.table, result.diagnostics, ast(file).exprs[id.index].source, record(file, id), expressionError}
                        .quoted("r\"" + std::string(text) + '"', false, expected.type == deferred ? expected.stringLiteral : expected.type);
                }
            }
            const auto* entry = use(file, calleeID);
            if (expressionError) if (const auto* ref = identity(entry)) {
                const auto source = ast(ref->file).decls[ref->declaration.index].source;
                if (index.files.at(ref->file)->hasError(source)) explainFailure();
            }
            if (const auto constructed = variant(file, call.callee, expected, &call.arguments, mode != DeductionMode::Independent)) {
                const auto& selected = record(file, calleeID);
                if (!selected.target) {
                    const bool hole = selected.pathOwner && hasCompoundHole(*selected.pathOwner);
                    if (mode == DeductionMode::Final && (hole || constructed->index > inferred.index)) {
                        // The selected member and its parameter types are unknown.
                        for (const auto& arg : call.arguments.items)
                            if (arg.value) expression(file, *arg.value, unboundOperand());
                    }
                } else if (constructed->index > inferred.index && !call.arguments.items.empty())
                    if (const auto payload = call.arguments.items.front().value) {
                        const auto input = record(file, *payload).type;
                        if (mode == DeductionMode::Final) requireExpression(file, *payload, input);
                        else if (!concreteType(input)) return input;
                    }
                auto& callee = record(file, calleeID);
                callee.category = ValueCategory::Prvalue;
                callee.type = *constructed;
                callee.expected = expected.type;
                recordGroupedCallee(file, call.callee, calleeID);
                record(file, id).target = callee.target;
                record(file, id).constantValue = callee.constantValue;
                if (current) local.expressionPatterns[patternSite(file, id.index)] = expressionPattern(file, calleeID);
                return *constructed;
            }
            const FunctionDecl* function = nullptr;
            if (const auto* ref = identity(entry)) {
                const auto& decl = ast(ref->file).decls[ref->declaration.index].syntax;
                if (const auto* fn = std::get_if<FunctionDecl>(&decl)) {
                    if (!fn->parameters.errors.empty() || invalidParameters(fn->comptimeParameters)) return error;
                    const auto generic = generics.find({ref->file, ref->declaration.index});
                    if (generic != generics.end() && !owners.contains({ref->file, ref->declaration.index})) return genericCall(file, id, call, expected, *ref, *fn, comptimeParameters(*fn), generic->second, mode);
                    if (auto it = owners.find({ref->file, ref->declaration.index}); it != owners.end() && (fn->comptimeParameters || runtimePacks(fn->parameters) || typeParameters.contains(it->second))) {
                        const auto* path = std::get_if<PathExpr>(&ast(file).exprs[calleeID.index].syntax);
                        if (!path) return deferred;
                        if (entry->name && !memberVisible(index.members.at(it->second), *entry->name, entry->range))
                            return fail(entry->range, "type.private-field", "This member is private here.");
                        return genericMember(file, id, &call, expected, *ref, *fn, it->second, pathOwner(file, calleeID, *path), mode);
                    }
                    if (!fn->comptimeParameters && typeArguments(file, calleeID))
                        return fail(ast(file).exprs[calleeID.index].source, "type.argument-count", "This function has no compile-time parameters.");
                    function = fn;
                }
            }
            const auto& syntax = ast(file).exprs[calleeID.index].syntax;
            const auto* path = std::get_if<PathExpr>(&syntax);
            const auto* unqualified = std::get_if<MemberExpr>(&syntax);
            std::optional<NormalizedCall> normalized;
            ID callee;
            if (path && path->segment.operation && path->segment.operation->spelling) {
                const auto before = result.diagnostics.size();
                normalized = normalizeCall(file, call.arguments);
                if (!normalized) return before == result.diagnostics.size() ? deferred : error;
                callee = qualifiedOperator(file, calleeID, *path, *normalized);
                recordGroupedCallee(file, call.callee, calleeID);
            }
            else if (path && path->segment.name && entry && entry->target.kind == "type-dependent"
                && isTraitPath(file, *path, pathOwner(file, calleeID, *path))) {
                callee = namedTraitCall(file, calleeID, *path, pathOwner(file, calleeID, *path), call.arguments, normalized);
                recordGroupedCallee(file, call.callee, calleeID);
            }
            else callee = expression(file, call.callee, fixedType(deferred), false, ExpressionUse::Callee);
            auto dependentReceiver = deferred;
            if (current && unqualified && !record(file, calleeID).traitReceiver) {
                auto owner = expressionPattern(file, unqualified->operand);
                if (unqualified->dereference) owner = elementPattern(owner);
                if (dependentReceiverType(owner)) dependentReceiver = owner;
            }
            if (path && path->segment.name && !identity(entry) && record(file, calleeID).target && !record(file, calleeID).trait) {
                const auto ref = *record(file, calleeID).target;
                const auto* fn = std::get_if<FunctionDecl>(&ast(ref.file).decls[ref.declaration.index].syntax);
                if (fn) {
                    const auto owner = pathOwner(file, calleeID, *path);
                    if (fn->comptimeParameters || runtimePacks(fn->parameters) || genericDeclaration(owner) || openPathAlias(file, *path))
                        if (const auto site = result.table[owner].declaration)
                            return genericMember(file, id, &call, expected, ref, *fn, *site, owner, mode);
                }
            }
            if (callee == deferred) {
                const auto& selected = record(file, calleeID);
                const auto* member = std::get_if<MemberExpr>(&ast(file).exprs[calleeID.index].syntax);
                if (selected.traitOwner && selected.trait && selected.target) {
                    const auto ref = *selected.target;
                    const auto& fn = std::get<FunctionDecl>(syntaxOf(ref));
                    auto pattern = methodPattern(ref);
                    if (!pattern) return deferred;
                    pattern->signature = traitSignature(ref, *selected.traitOwner, *selected.trait, pattern->parameters);
                    const ComptimeParameterList empty{};
                    return genericCall(file, id, call, expected, ref, fn, fn.comptimeParameters ? *fn.comptimeParameters : empty,
                        *pattern, mode, {}, deferred, selected.receiver, normalized ? &*normalized : nullptr);
                }
                if (member && selected.target && !selected.receiver.empty()) {
                    const auto ref = *selected.target;
                    const auto& fn = std::get<FunctionDecl>(ast(ref.file).decls[ref.declaration.index].syntax);
                    if (fn.comptimeParameters || runtimePacks(fn.parameters)) {
                        auto owner = record(file, member->operand).type;
                        if (member->dereference) owner = result.table.valueType(result.table[owner].parts.front());
                        if (const auto site = result.table[owner].declaration)
                            return genericMember(file, id, &call, expected, ref, fn, *site, owner, mode, selected.receiver);
                    }
                }
            }
            if (callee == deferred && function && function->comptimeParameters) {
                // Record places even when the pack's parameter types are still unknown.
                for (const auto& arg : call.arguments.items) if (arg.value) {
                    const auto& syntax = ast(file).exprs[arg.value->index].syntax;
                    if (
                        std::holds_alternative<CallExpr>(syntax)
                        || std::holds_alternative<MemberExpr>(syntax)
                        || std::holds_alternative<IndexExpr>(syntax)
                        || std::holds_alternative<NameExpr>(syntax)
                    ) expression(file, *arg.value);
                }
                const auto returns = type(identity(entry)->file, function->result);
                if (result.table[returns].name == "void") return returns;
            }
            if (callee == deferred || callee == error) {
                const auto& typedCallee = record(file, calleeID);
                const bool hole = typedCallee.explainedError && callee == deferred
                    || (typedCallee.pathOwner && hasCompoundHole(*typedCallee.pathOwner));
                if (hole && mode == DeductionMode::Final && !normalized) {
                    for (const auto& arg : call.arguments.items)
                        if (arg.value) expression(file, *arg.value, unboundOperand());
                    return callee;
                }
                if (checkingDefinitions && dependentReceiver != deferred && callee == deferred) {
                    auto context = unboundOperand();
                    context.pattern = dependentReceiver;
                    bool valid = true;
                    for (const auto& arg : call.arguments.items)
                        if (arg.value && expression(file, *arg.value, context) == error) valid = false;
                    if (!valid) return error;
                }
                if (!normalized) for (const auto& arg : call.arguments.items)
                    if (arg.value && std::holds_alternative<CallExpr>(ast(file).exprs[arg.value->index].syntax)) expression(file, *arg.value);
                return callee;
            }
            const auto& shape = result.table[callee];
            if (shape.form == TypeForm::Iterator) {
                if (!call.arguments.items.empty()) return fail(call.arguments.at.source, "type.argument-count", "An iterator is resumed without arguments.");
                record(file, id).builtin = "iterator-resume";
                return iteratorStep(ast(file).exprs[id.index].source, shape.parts.front(), shape.parts.back());
            }
            if (shape.name == "^") return callee;
            if (shape.form != TypeForm::Function && shape.form != TypeForm::Closure)
                return fail(ast(file).exprs[call.callee.index].source, "type.not-callable", "A value of type " + diagnosticCode(result.table.spelling(callee)) + " cannot be called.");
            const auto& selected = record(file, calleeID);
            if (checkingDefinitions && std::ranges::any_of(call.arguments.items, &Argument::expansion)) {
                const auto declaration = selected.traitDeclaration ? selected.traitDeclaration : selected.target;
                const auto* known = declaration ? std::get_if<FunctionDecl>(&syntaxOf(*declaration)) : function;
                if (!checkNamedArguments(call.arguments.items, known ? &known->parameters : nullptr)) return error;
            }
            const auto diagnostics = result.diagnostics.size();
            if (!normalized) normalized = normalizeCall(file, call.arguments);
            if (!normalized) return result.diagnostics.size() == diagnostics ? deferred : error;
            if (selected.builtin == "fromBits" || selected.builtin == "toBits")
                return floatBitCall(file, id, *normalized, selected, std::get_if<MemberExpr>(&syntax), mode);
            if (!normalized->pieces.empty())
                return fail(normalized->pieces.front().source, "type.argument-count", "This callable takes no compile-time arguments for the formatted string.");
            std::vector<std::size_t> slots;
            auto& checked = record(file, id);
            if (path || std::holds_alternative<NameExpr>(syntax) || std::holds_alternative<MemberExpr>(syntax)) {
                const auto& selected = record(file, calleeID);
                if (selected.traitDeclaration) function = std::get_if<FunctionDecl>(&syntaxOf(*selected.traitDeclaration));
                else if (selected.target) function = std::get_if<FunctionDecl>(&syntaxOf(*selected.target));
                if (function || (path && path->segment.operation) || !selected.receiver.empty()) {
                    checked.target = selected.target;
                    checked.instance = selected.instance;
                    checked.receiver = selected.receiver;
                    checked.builtin = selected.builtin;
                    checked.dispatchSlot = selected.dispatchSlot;
                    checked.dispatchComponent = selected.dispatchComponent;
                    checked.traitReceiver = selected.traitReceiver;
                    if (checked.target && index.cImports.external(*checked.target) && index.cImports.external(*checked.target)->function)
                        return cCall(file, id, *normalized, *checked.target, shape, mode);
                }
            }
            const bool bound = function && !checked.receiver.empty();
            if (function && !bound && !function->parameters.items.empty() && function->parameters.items.front().receiver) {
                const auto& self = function->parameters.items.front();
                checked.receiver = self.transfer ? "~self" : self.mutableReceiver ? "self!" : "self";
            }
            std::optional<TypeOrExpr> tagSubject;
            if (path && entry && entry->target.reflection && entry->target.reflection->space == ReflectionSpace::Enum
                && entry->target.reflection->kind == ReflectionKind::Function)
                tagSubject = reflectionBase(file, path->base, "enum");
            Parameters tagParameters{};
            if (tagSubject) {
                Parameter value{};
                if (const auto name = interner.find("value")) value.name = SpelledName{{}, *name};
                tagParameters.items.push_back(std::move(value));
                checked.builtin = "enum-tag";
            }
            const auto* parameters = function ? &function->parameters : tagSubject ? &tagParameters : nullptr;
            if (!distribute(normalized->arguments, parameters, shape.parts.size() - 1, slots, bound)) return error;
            checked.argumentSlots = slots;
            checked.arguments.emplace();
            checked.mutableVoidParameters.clear();
            const auto signature = current ? expressionPattern(file, calleeID) : callee;
            const auto& patterns = result.table[signature].parts;
            const bool knownSignature = result.table[signature].form == shape.form && patterns.size() == shape.parts.size();
            if (signature != callee) local.expressionPatterns[patternSite(file, id.index)] = knownSignature ? patterns.front() : inferred;
            bool argumentsOK = true;
            for (std::size_t i = 0; i < slots.size(); ++i) {
                const auto& arg = normalized->arguments.items[i];
                if (arg.useDefault && function)
                    recordDefault(arg.at, ProgramTypes::RuntimeDefault{&function->parameters.items[slots[i]], calleeID, slots[i], expansionContext().path});
                if (const auto value = arg.value) {
                    checked.arguments->push_back({*value, arg.at.source, slots[i], normalized->frames[i].path});
                    const auto slot = slots[i] + 1;
                    const auto pattern = tagSubject ? writtenPattern(file, *tagSubject, shape.parts[slot])
                        : dependentReceiver != deferred ? dependentReceiver : knownSignature ? patterns[slot] : inferred;
                    const auto declaration = selected.traitDeclaration ? selected.traitDeclaration : selected.target;
                    if (result.table[shape.parts[slot]].name == "void"
                        && ((knownSignature && result.table[patterns[slot]].form == TypeForm::Mutable)
                            || (function && declaration && mutableParameter(declaration->file, function->parameters.items[slots[i]]))))
                        checked.markMutableVoidParameter(slots[i]);
                    if (inExpansion(normalized->frames[i], [&] {
                        if (checkingDefinitions && mode == DeductionMode::Final && !speculative && selected.traitDeclaration
                            && !concreteType(result.table.valueType(shape.parts[slot]))) {
                            const auto kind = argumentKind(file, *value);
                            const auto form = result.table[result.table.valueType(shape.parts[slot])].form;
                            const auto* bare = use(file, ungroup(file, *value));
                            if ((form == TypeForm::Parameter || form == TypeForm::DependentType)
                                && bare && bare->target.status == NameStatus::None)
                                return expression(file, *value, fixedType(shape.parts[slot]), false, parameterUse(function, slots[i], shape));
                            if (kind == ArgumentKind::Contextual || kind == ArgumentKind::Quoted) return deferred;
                            return expression(file, *value, unboundOperand(), false, parameterUse(function, slots[i], shape));
                        }
                        if (const auto actual = normalized->checked(i)) {
                            const auto& valueInfo = record(file, *value);
                            const auto want = result.table.valueType(shape.parts[slot]);
                            if (valueInfo.type == *actual && valueInfo.expected == want) return *actual;
                            return finish(file, *value, *actual, want, true);
                        }
                        return finalExpression(file, *value, {shape.parts[slot], pattern}, true, parameterUse(function, slots[i], shape));
                    }) == error) argumentsOK = false;
                }
            }
            if (!argumentsOK) return error;
            if (checked.builtin == "len") {
                const auto& member = std::get<MemberExpr>(syntax);
                if (!member.dereference)
                    if (const auto value = readRecord(file, member.operand).constantValue)
                        checked.constantBits = result.table[*value].elements.size();
            }
            if (tagSubject) inExpansion(normalized->frames.front(), [&] {
                const auto owner = shape.parts.back();
                const auto& value = result.table[knownValue(file, checked.arguments->front().value, owner)];
                if (value.variant) checked.constantBits = reflectedDiscriminant(owner, *value.variant);
            });
            return shape.parts.front();
        }
    };
} // namespace AOO::Frontend