#pragma once

#include "TypeSpecialization.hpp"

namespace AOO::Frontend {
    template<typename Derived>
    struct DeclarationResolution : TypeSpecialization<TypeChecker> {
        using TypeSpecialization<TypeChecker>::TypeSpecialization;

    protected:
        inline Derived& checker() { return static_cast<Derived&>(*this); }

        inline EvaluatedCondition evaluateCondition(
            DeclarationRef ref,
            ExprID expr,
            std::optional<ID> owner,
            const std::optional<ComptimeParameterList>& params,
            const std::vector<ID>& args,
            std::optional<ID> trait = {}
        ) {
            const ConditionKey key{ref.file, ref.declaration.index, owner, trait, args};
            const auto [entry, fresh] = evaluatedConditions.try_emplace(key);
            if (!fresh) {
                const auto active = activeConditions.find(key);
                if (evaluatingDupCondition && active != activeConditions.end() && active->second < evaluatingDupCondition->conditionDepth) {
                    reportDupCycle();
                    return {.invalid = true};
                }
                if (entry->second.failedTraitQuery) {
                    ++traitQueryFailures;
                    explainFailure();
                }
                return entry->second;
            }
            checkEvaluation(ast(ref.file).exprs[expr.index].source);
            activeConditions.emplace(key, activeConditions.size());
            struct ConditionScope {
                std::map<ConditionKey, std::size_t>& active;
                const ConditionKey& key;
                ~ConditionScope() { active.erase(key); }
            } scope{activeConditions, key};
            const auto& node = ast(ref.file).decls[ref.declaration.index];
            FunctionInstance evaluation{node.source, ref.declaration, args, {}, {}};
            evaluation.owner = owner;
            evaluation.trait = trait;
            auto* caller = std::exchange(current, &evaluation);
            auto callerScope = std::exchange(local, {});
            constantCallers.push_back({caller, currentID, &callerScope});
            if (params && args.size() >= params->items.size()) {
                const auto offset = args.size() - params->items.size();
                for (std::size_t i = 0; i < params->items.size(); ++i) bind(params->items[i].name, fixedType(args[offset + i]));
            }
            const auto before = traitQueryFailures;
            const auto dupCycles = dupCycleFailures;
            const auto firstDiagnostic = result.diagnostics.size();
            const auto actual = constantExpression(ref.file, expr, fixedType(deferred));
            const bool duplication = std::holds_alternative<DupDecl>(node.syntax);
            const auto checked = duplication ? actual : checker().condition(ref.file, expr, actual);
            entry->second.failedTraitQuery = before != traitQueryFailures;
            entry->second.invalid = checked == error || entry->second.failedTraitQuery || dupCycles != dupCycleFailures
                || (duplication && std::ranges::any_of(result.diagnostics | std::views::drop(firstDiagnostic),
                    [](const Diagnostic& issue) { return issue.severity == DiagnosticSeverity::Error; }));
            if (!entry->second.invalid) {
                entry->second.value = knownCondition(ref.file, expr);
                if (!entry->second.value) entry->second.constantBranchFailure = nonconstantBranch(ref.file, expr).has_value();
            }
            constantCallers.pop_back();
            local = std::move(callerScope);
            current = caller;
            return entry->second;
        }

        inline bool permits(
            DeclarationRef ref,
            const std::optional<DeclarationCondition>& clause,
            const std::optional<SpelledName>& name,
            const std::optional<ComptimeParameterList>& params,
            const std::vector<ID>& args,
            std::optional<ID> owner,
            SourceRange site
        ) {
            if (params && !checker().requirements(*params, args, site, owner)) return false;
            if (!clause) return true;
            const auto evaluated = evaluateCondition(ref, clause->expression, owner, params, args);
            const auto answer = evaluated.value;
            const auto& node = ast(ref.file).decls[ref.declaration.index].syntax;
            if (const auto* fn = std::get_if<FunctionDecl>(&node); fn && fn->body) markBranch(ast(ref.file).stmts[fn->body->index].source, answer.value_or(false));
            if (const auto* op = std::get_if<OperatorDecl>(&node); op && op->body) markBranch(ast(ref.file).stmts[op->body->index].source, answer.value_or(false));
            if (answer.value_or(false)) return true;
            explainFailure();
            if (evaluated.invalid) return false;
            const auto at = ast(ref.file).exprs[clause->expression.index].source;
            if ((!params && (!owner || result.table[*owner].parts.empty())) || (!answer && checker().runtimeInput(ref.file, clause->expression)))
                site = clause->at.source;
            if (conditionErrors.emplace(site.file, site.begin, at.file, at.begin).second) {
                const auto subject = name ? "The condition of " + diagnosticCode(interner.text(name->symbol)) : "The declaration condition";
                result.diagnostics.push_back({
                    "type.declaration-condition",
                    subject + (answer ? " is false for these arguments." : " must be known at compile time."),
                    site,
                    {{at, "Declaration condition", true}},
                    DiagnosticSeverity::Error, {}, evaluated.constantBranchFailure ? constantBranchHelp : ""
                });
            }
            return false;
        }

        inline void checkIndependentRuntimeCondition(DeclarationRef ref, const std::optional<DeclarationCondition>& clause,
                                                     const std::optional<SpelledName>& name) {
            if (!clause || !checker().runtimeInput(ref.file, clause->expression)) return;
            // Leave other condition errors to normal checking. This pass only
            // reports valid tests that require a runtime value.
            const bool runtime = checker().checkingTrial([&](Derived& trial) {
                const auto evaluated = trial.evaluateCondition(ref, clause->expression, {}, {}, {});
                return !evaluated.invalid && !evaluated.value && trial.result.diagnostics.empty();
            });
            if (runtime) permits(ref, clause, name, {}, {}, {}, clause->at.source);
        }

        inline bool permittedType(ID owner, SourceRange site) {
            if (!concreteType(owner)) return true;
            const auto* members = membersOf(owner);
            if (!members) return true;
            bool allowed = true;
            bool conditional = false;
            for (auto ref : members->blocks) {
                const auto& node = ast(ref.file).decls[ref.declaration.index].syntax;
                const auto& args = result.table[owner].parts;
                if (const auto* rec = std::get_if<TypeDecl>(&node)) {
                    conditional |= rec->condition.has_value();
                    allowed &= permits(ref, rec->condition, rec->name, rec->parameters, args, owner, site);
                }
                else if (const auto* en = std::get_if<EnumDecl>(&node)) {
                    conditional |= en->condition.has_value();
                    allowed &= permits(ref, en->condition, en->name, en->parameters, args, owner, site);
                }
            }
            if (conditional) for (auto ref : members->blocks) {
                const auto& node = ast(ref.file).decls[ref.declaration.index].syntax;
                const auto* rec = std::get_if<TypeDecl>(&node);
                markBranch(rec ? rec->body.at.source : std::get<EnumDecl>(node).body.at.source, allowed);
            }
            return allowed;
        }

        inline bool permittedComponents(ID id, SourceRange site) {
            if (!result.table.containsApplication(id) && !rejectedTypes.contains(id)) return true;
            std::set<ID> visited;
            return permittedComponents(id, site, visited);
        }

        inline bool permittedComponents(ID id, SourceRange site, std::set<ID>& visited) {
            if (!visited.insert(id).second) return true;
            const auto& type = result.table[id];
            if (rejectedTypes.contains(id)) {
                explainFailure();
                return false;
            }
            if (!result.table.containsApplication(id)) return true;
            if (type.form == TypeForm::Nominal && !permittedType(id, site)) return false;
            if (type.form == TypeForm::Nullable && concreteType(id)) {
                const auto& base = result.table[type.parts.front()];
                if (base.form != TypeForm::Pointer && (base.form != TypeForm::Closure || !base.captures.empty())) {
                    fail(site, "type.nullable-type", "Only a pointer or a closure without captures can be nullable.");
                    return false;
                }
            }
            return std::ranges::all_of(type.parts, [&](ID part) { return permittedComponents(part, site, visited); });
        }

        inline ID appliedType(FileID file, const NameUse* name, const ComptimeArgumentList& args) {
            if (name && name->target.kind == "CKeywordType")
                return fail(args.at.source, "type.argument-count", "A C keyword type takes no compile-time arguments.");
            const auto* ref = identity(name);
            if (!ref) {
                if (!name || name->target.status == NameStatus::Deferred || name->target.status == NameStatus::Local) return deferred;
                if (name->target.status == NameStatus::Builtin)
                    return fail(args.at.source, "type.argument-count", "This built-in type takes no compile-time arguments.");
                return resolved(name, true, deferred);
            }
            const auto value = appliedType(file, *ref, args);
            if (value == deferred && std::ranges::any_of(args.items, [&](const auto& item) {
                const auto* argument = std::get_if<ComptimeArgument>(&item);
                return argument && argument->expansion && !checker().symbolicListSources(argument->at.source).empty();
            })) {
                const auto syntax = [&](auto id) -> ID {
                    if (auto expression = checker().dependentSyntax(file, id)) {
                        expression->elementSite = args.at.source;
                        const auto at = operandRange(file, id);
                        const auto& source = index.files.at(file)->sourceBytes;
                        return checker().deferredType(std::move(*expression), std::string(source.substr(at.begin, at.end - at.begin)));
                    }
                    return deferred;
                };
                if (const auto* type = std::get_if<TypeID>(&name->node)) return syntax(*type);
                if (const auto* expr = std::get_if<ExprID>(&name->node)) return syntax(*expr);
            }
            const auto* alias = std::get_if<AliasDecl>(&syntaxOf(*ref));
            if (alias && !alias->trait) {
                rememberAlias(*name, value);
                if (const auto role = checker().aliasedVoidStorage(value); !role.empty() && !index.cImports.translatedFiles.contains(file)) {
                    std::optional<TypeOrExpr> operand;
                    if (const auto* type = std::get_if<TypeID>(&name->node)) operand = *type;
                    else if (const auto* expr = std::get_if<ExprID>(&name->node)) operand = *expr;
                    if (operand && !checker().storageDependsOn(file, *operand))
                        checker().reportVoidStorage(operandRange(file, *operand), role);
                }
            }
            return value;
        }

        inline ID appliedType(FileID file, DeclarationRef ref, const ComptimeArgumentList& args) {
            const auto& node = syntaxOf(ref);
            if (const auto* alias = std::get_if<AliasDecl>(&node)) {
                if (alias->trait) return checker().traitApplication(file, ref, args);
                if (alias->parameters) return applyTypeAlias(file, ref, *alias, args);
                const auto target = declarationType(ref);
                if (target.index <= inferred.index) return target;
                if (genericDeclaration(target)) return appliedType(file, declarationOf(target), args);
                return fail(args.at.source, "type.argument-count", "This type alias takes no compile-time arguments.");
            }
            if (std::holds_alternative<TraitDecl>(node)) return checker().traitApplication(file, ref, args);
            const auto* rec = std::get_if<TypeDecl>(&node);
            const auto* enumeration = std::get_if<EnumDecl>(&node);
            if (!rec && !enumeration)
                return fail(args.at.source, "type.name-category", "This declaration does not denote a type.");
            const Site key{ref.file, ref.declaration.index};
            const auto& n = rec ? rec->name : enumeration->name;
            const auto& declared = rec ? rec->parameters : enumeration->parameters;
            if (!n) return deferred;
            if (!declared) return fail(args.at.source, "type.argument-count", "This type takes no compile-time arguments.");
            const auto& params = *declared;
            collectParameters(key, params, typeParameters);
            if (!typeParameters.contains(key)) return invalidParameters(declared) ? error : deferred;
            auto shape = result.table[nominal(ref, *n)];
            const auto& generic = typeParameters.at(key);
            shape.parts.resize(params.items.size(), deferred);
            std::vector<bool> supplied(shape.parts.size());
            std::vector<ID> patterns(current ? shape.parts.size() : 0, deferred);
            ComptimeDefaultSites defaults;
            if (auto issue = checker().explicitArguments(file, args, params, generic, shape.parts, supplied, defaults, {}, {}, nullptr, &patterns, {}, nullptr, true)) return *issue;
            for (std::size_t i = 0; i < shape.parts.size(); ++i) {
                if (shape.parts[i] != deferred) continue;
                if (params.items[i].defaults.empty() && !params.items[i].pack) {
                    if (const auto owner = typeApplicationParent(args.at.source))
                        missingTypeApplications.try_emplace(args.at.source, MissingTypeApplication{key, {}}).first->second.owners.insert(*owner);
                    return fail(args.at.source, "type.deduction-missing", "Supply the missing compile-time argument.");
                }
                shape.parts[i] = defaultArgument(params, generic, shape.parts, i);
                if (shape.parts[i].index <= inferred.index) return shape.parts[i];
            }
            recordComptimeDefaults(defaults, shape.parts);
            const auto id = internType(std::move(shape), args.at.source);
            if (current) {
                auto pattern = result.table[id];
                for (std::size_t i = 0; i < patterns.size(); ++i)
                    if (patterns[i] != deferred) pattern.parts[i] = patterns[i];
                local.applicationPatterns[patternSite(file, args.at.source.begin)] = result.table.intern(std::move(pattern));
            }
            instantiationSites.try_emplace(id, args.at.source);
            if (concreteType(id)) {
                if (const auto owner = typeApplicationParent(args.at.source)) recordTypeApplicationParent(id, *owner);
                else {
                    auto [use, inserted] = writtenTypeApplications.try_emplace(id, args.at.source);
                    if (!inserted && args.at.source < use->second) use->second = args.at.source;
                }
            }
            if (collectingImplementations) {
                pendingTypes.emplace_back(id, args.at.source);
                return id;
            }
            return permittedType(id, args.at.source) ? id : error;
        }

        inline TypeAlias& typeAlias(DeclarationRef ref, const ComptimeParameterList& params) {
            const auto at = ast(ref.file).decls[ref.declaration.index].source;
            auto* scope = environment(at, ref.declaration).bindings;
            const Site site{ref.file, ref.declaration.index};
            auto [entry, fresh] = scope->aliases.try_emplace(site);
            if (fresh) {
                if (!InstantiationLimits::stackAvailable()) fail(depthDiagnostic(at));
                else {
                    activeTypeAliases.push_back(site);
                    entry->second.parameters = parameterPattern(site, params, &scope->bindings);
                    activeTypeAliases.pop_back();
                }
            }
            return entry->second;
        }

        inline ID aliasTarget(DeclarationRef ref, const AliasDecl& alias, TypeAlias& definition, const std::vector<ID>& arguments, SourceRange at) {
            const Site site{ref.file, ref.declaration.index};
            if (cyclicTypeAliases.contains(site)) return error;
            if (activeAlias(site)) return aliasCycle(site, at);
            if (const auto found = definition.targets.find(arguments); found != definition.targets.end()) return found->second;
            if (!aliasDepth(at)) return error;
            if (std::ranges::all_of(arguments, [&](ID argument) { return concreteType(argument); })) countInstance(at);
            activeTypeAliases.push_back(site);
            const auto source = ast(ref.file).decls[ref.declaration.index].source;
            const auto outer = environment(source);
            FunctionInstance evaluation{source, ref.declaration, {}, {}, {}};
            evaluation.callSite = at;
            if (outer.instance) {
                evaluation.owner = outer.instance->owner;
                evaluation.trait = outer.instance->trait;
                evaluation.defaultMethod = outer.instance->defaultMethod;
            }
            auto* caller = std::exchange(current, &evaluation);
            auto callerScope = std::exchange(local, {});
            constantCallers.push_back({caller, currentID, &callerScope});
            for (std::size_t i = 0; i < arguments.size(); ++i) {
                const auto name = alias.parameters->items[i].name->at.source;
                local.bindings.emplace(Site{name.file, name.begin}, arguments[i]);
            }
            const auto target = checker().aliasOperand(ref.file, alias.target);
            constantCallers.pop_back();
            local = std::move(callerScope);
            current = caller;
            activeTypeAliases.pop_back();
            definition.targets.emplace(arguments, target);
            return target;
        }

        inline ID applyTypeAlias(FileID file, DeclarationRef ref, const AliasDecl& alias, const ComptimeArgumentList& args) {
            const auto& params = *alias.parameters;
            const Site site{ref.file, ref.declaration.index};
            // An active declaration is already expanding its target. Ordinary
            // nested arguments like ID<ID<u8>> run before that expansion starts.
            if (cyclicTypeAliases.contains(site)) return error;
            if (activeAlias(site)) return aliasCycle(site, args.at.source);
            auto& definition = typeAlias(ref, params);
            if (!definition.parameters) return error;
            const auto& generic = *definition.parameters;
            std::vector<ID> values(params.items.size(), deferred);
            std::vector<bool> supplied(values.size());
            std::vector<ID> patterns(current ? values.size() : 0, deferred);
            const auto source = ast(ref.file).decls[ref.declaration.index].source;
            const auto* enclosing = environment(source, ref.declaration).instance;
            const auto owner = enclosing ? enclosing->owner : std::nullopt;
            const auto trait = enclosing ? enclosing->trait : std::nullopt;
            ComptimeDefaultSites defaults;
            if (auto issue = checker().explicitArguments(file, args, params, generic, values, supplied, defaults, owner, trait, nullptr, &patterns, {}, nullptr, true)) return *issue;
            for (std::size_t i = 0; i < values.size(); ++i) {
                if (values[i] != deferred) continue;
                if (params.items[i].defaults.empty() && !params.items[i].pack) return fail(args.at.source, "type.deduction-missing", "Supply the missing compile-time argument.");
                values[i] = defaultArgument(params, generic, values, i, owner, trait);
                if (values[i].index <= inferred.index) return values[i];
            }
            if (collectingImplementations) pendingRequirements.push_back({&params, values, args.at.source, deferred});
            else if (!checker().requirements(params, values, args.at.source, owner, trait)) return error;
            recordComptimeDefaults(defaults, values);
            const auto target = aliasTarget(ref, alias, definition, values, args.at.source);
            // A nested alias that introduces void storage also needs its written
            // argument pattern to tell specialization from an explicit void.
            if (current && target.index > inferred.index && (activeTypeAliases.empty() || checker().voidType(target)
                || !checker().aliasedVoidStorage(target, false).empty())) {
                for (std::size_t i = 0; i < patterns.size(); ++i)
                    if (patterns[i] == deferred) patterns[i] = values[i];
                if (patterns != values) {
                    const auto pattern = aliasTarget(ref, alias, definition, generic.parameters, args.at.source);
                    local.applicationPatterns[patternSite(file, args.at.source.begin)] = substitute(generic, pattern, patterns);
                }
            }
            return target;
        }

        inline EvaluatedCondition dupCondition(DeclarationRef ref, ExprID expr, ID owner) {
            const auto at = ast(ref.file).exprs[expr.index].source;
            const auto previous = std::exchange(evaluatingDupCondition,
                DupConditionScope{owner, at, activeDuplications.size(), activeTraitQueries.size(), activeConditions.size()});
            const auto evaluated = evaluateCondition(ref, expr, owner, {}, {});
            evaluatingDupCondition = previous;
            return evaluated;
        }

        inline DupMode reflectedDuplication(ID target) {
            if (shortCircuited) return DupMode::Dependent;
            if (deferDependentDupQuery && !concreteType(target)) {
                const auto form = result.table[result.table.valueType(target)].form;
                if (form != TypeForm::Pointer && form != TypeForm::Slice && form != TypeForm::Iterator)
                    return DupMode::Dependent;
            }
            return duplication(target);
        }

        inline bool duplicationCycle(ID id) {
            if (!evaluatingDupCondition) return false;
            const auto& condition = *evaluatingDupCondition;
            const auto enclosing = [&](ID parent) {
                const auto active = activeDuplications.find(parent);
                return active != activeDuplications.end() && active->second < condition.depth;
            };
            if (!enclosing(id) && !std::ranges::any_of(evaluatingDup, [&](ID parent) {
                    return enclosing(parent) && growingLayout(parent, id);
                })) return false;
            reportDupCycle();
            return true;
        }

        inline void reportDupCycle() {
            ++dupCycleFailures;
            const auto& condition = *evaluatingDupCondition;
            const auto definition = membersOf(condition.owner)->duplications.front();
            const auto source = ast(definition.file).decls[definition.declaration.index].source;
            if (circularDup.emplace(source.file, source.begin).second)
                fail(condition.source, "own.dup-cycle", "This condition depends on the `dup` mode it defines.");
            else explainFailure();
        }

        inline DupMode symbolicDuplication(ID id, const NameIndex::TypeMembers& members) {
            const auto ref = members.duplications.empty() ? std::nullopt : std::optional{members.duplications.front()};
            const auto* decl = ref ? std::get_if<DupDecl>(&ast(ref->file).decls[ref->declaration.index].syntax) : nullptr;
            if (std::ranges::any_of(evaluatingDup, [&](ID parent) { return growingLayout(parent, id); })) return DupMode::Dependent;
            evaluatingDup.insert(id);
            const auto assess = [&] {
                const auto applies = decl && decl->condition ? dupCondition(*ref, decl->condition->expression, id).value : std::optional{true};
                const auto declared = decl && decl->mode ? interner.text(*decl->mode) : std::string_view{};
                std::optional<DupMode> fixed;
                if (!members.destructors.empty() || (declared == "void" && applies.value_or(false))) fixed = DupMode::Disabled;
                else if (members.enumeration && result.table[checker().enumTag(members)].name == "void") fixed = DupMode::Implicit;
                const auto automatic = declared == "auto" && applies.value_or(true);
                bool allImplicit = true, disabled = false, maybeDisabled = declared == "void" && !applies;
                const auto component = [&](ID part) {
                    const auto mode = duplication(part);
                    allImplicit &= mode == DupMode::Implicit;
                    disabled |= mode == DupMode::Disabled;
                    maybeDisabled |= mode == DupMode::Dependent || mode == DupMode::NonImplicit;
                };
                for (auto field : members.fields) {
                    const auto type = concreteField(id, field, fieldBinding(field).at.source);
                    result.fieldTypes[{id, field.file, field.declaration.index, field.declarator, field.fieldElement}] = type;
                    if (!fixed) component(type);
                }
                if (fixed) return *fixed;
                for (auto block : members.blocks) {
                    const auto* enumeration = std::get_if<EnumDecl>(&ast(block.file).decls[block.declaration.index].syntax);
                    if (!enumeration) continue;
                    for (const auto& item : enumeration->body.variants)
                        if (const auto* variant = std::get_if<Variant>(&item); variant && variant->payload)
                            component(specializeType(id, checker().type(block.file, *variant->payload), variant->at.source));
                }
                if (automatic) return applies && allImplicit ? DupMode::Implicit : DupMode::Dependent;
                if (disabled) return DupMode::Disabled;
                return maybeDisabled ? DupMode::NonImplicit : DupMode::Explicit;
            };
            const auto mode = assess();
            evaluatingDup.erase(id);
            return mode;
        }

        inline DupMode duplication(ID id) {
            id = result.table.valueType(id);
            if (duplicationCycle(id)) return DupMode::Dependent;
            if (auto it = result.duplication.find(id); it != result.duplication.end()) return it->second;
            // Recursive by-value records outside a policy query are diagnosed by layout checking.
            auto& mode = result.duplication[id] = DupMode::Explicit;
            activeDuplications.emplace(id, activeDuplications.size());
            struct ActiveDuplication {
                std::map<ID, std::size_t>& active;
                ID id;
                ~ActiveDuplication() { active.erase(id); }
            } active{activeDuplications, id};
            const auto shape = result.table[id];
            switch (shape.form) {
                case TypeForm::Parameter: case TypeForm::TraitSelf: case TypeForm::DependentType: case TypeForm::PackElement:
                case TypeForm::Deferred: case TypeForm::Auto:
                    return checkingDefinitions ? mode = DupMode::Dependent : mode;
                case TypeForm::Array: case TypeForm::Nullable: return mode = duplication(shape.parts.front());
                case TypeForm::Closure:
                    if (shape.captures.empty()) return mode = DupMode::Implicit;
                    for (auto capture : shape.captures) {
                        const auto item = duplication(capture);
                        if (item == DupMode::Disabled) return mode = DupMode::Disabled;
                        if (item == DupMode::Dependent || item == DupMode::NonImplicit) mode = DupMode::NonImplicit;
                    }
                    return mode;
                case TypeForm::TraitImplementation: case TypeForm::Primitive: case TypeForm::Literal: case TypeForm::Slice:
                case TypeForm::Pointer: case TypeForm::Range: case TypeForm::InclusiveRange: return mode = DupMode::Implicit;
                case TypeForm::Iterator: return mode = DupMode::Disabled;
                case TypeForm::Nominal: break;
                default: return mode;
            }
            const auto* members = membersOf(id);
            if (!members) return mode;
            // Until the body is known, either a copy or a move could be legal.
            // Leave the source live so later uses do not assume it was moved.
            if (hasCompoundHole(id)) return mode = DupMode::Implicit;
            if (!concreteType(id)) {
                if (checkingDefinitions) {
                    mode = DupMode::Dependent;
                    mode = symbolicDuplication(id, *members);
                }
                return mode;
            }
            if (instantiationSites.contains(id) && !permittedType(id, instantiationSites.at(id))) return mode;
            bool disabled = !members->destructors.empty(), automatic = true;
            auto child = [&](ID type) {
                const auto item = duplication(type);
                disabled |= item == DupMode::Disabled;
                automatic &= item == DupMode::Implicit;
            };
            // A by-value cycle through an expanding instantiation cannot produce a finite layout.
            for (auto parent : evaluatingDup) if (growingLayout(parent, id)) {
                // Do not expand a rejected payload again when computing enum layouts.
                rejectedTypes.insert(id);
                if (instantiationSites.contains(parent)) fail(instantiationSites.at(parent), "type.layout-cycle", "This instantiation has a recursive by-value field.");
                return mode;
            }
            evaluatingDup.insert(id);
            for (auto field : members->fields) {
                const auto at = fieldBinding(field).at.source;
                const auto concrete = concreteField(id, field, at);
                result.fieldTypes[{id, field.file, field.declaration.index, field.declarator, field.fieldElement}] = concrete;
                if (concrete != error && permittedComponents(concrete, at)) child(concrete);
            }
            for (auto ref : members->blocks) {
                const auto* e = std::get_if<EnumDecl>(&ast(ref.file).decls[ref.declaration.index].syntax);
                if (!e) continue;
                for (const auto& item : e->body.variants) {
                    const auto* v = std::get_if<Variant>(&item);
                    if (v && v->payload) {
                        const auto payload = specializeType(id, checker().type(ref.file, *v->payload), v->at.source);
                        if (payload == error) continue;
                        child(payload);
                        if (duplication(payload) != DupMode::Implicit && result.table[checker().enumTag(*members)].name == "void")
                            fail(v->at.source, "own.untagged-payload", "An untagged payload must have implicit `dup`.");
                    }
                }
                if (result.table[checker().enumTag(*members)].name == "void") mode = DupMode::Implicit;
            }
            if (!members->duplications.empty()) {
                const auto ref = members->duplications.front();
                const auto& node = ast(ref.file).decls[ref.declaration.index];
                const auto& d = std::get<DupDecl>(node.syntax);
                const auto applies = d.condition ? dupCondition(ref, d.condition->expression, id) : EvaluatedCondition{true};
                if (!applies.value && !applies.invalid)
                    fail(node.source, "own.dup-condition", "The `dup` condition must evaluate to a compile-time boolean for this type.");
                if (!applies.value) {
                    // Avoid ownership follow-ups after an invalid policy.
                    evaluatingDup.erase(id);
                    return mode = DupMode::Implicit;
                }
                if (d.mode && applies.value.value_or(false)) {
                    if (interner.text(*d.mode) == "void") disabled = true;
                    else if (disabled || !automatic) fail(instantiationSites.contains(id) ? instantiationSites.at(id) : node.source, "own.invalid-auto-dup", "Implicit `dup` requires implicit `dup` for every component and no destructor.");
                    else mode = DupMode::Implicit;
                }
            }
            evaluatingDup.erase(id);
            return disabled ? mode = DupMode::Disabled : mode;
        }

        inline ID declarationType(DeclarationRef ref) {
            const auto [file, id, slot, element] = ref;
            const Key key{file, id.index, slot};
            const auto& node = ast(file).decls[id.index];
            if (const auto* field = std::get_if<FieldDecl>(&node.syntax);
                field && checker().invalidAutoTypes.contains({file, field->type.index})) return checker().type(file, field->type);
            auto& state = scope(node.source);
            if (const auto it = state.declared.find(key); it != state.declared.end()) return it->second;
            if (!state.active.insert(key).second)
                return fail(node.source, "type.declaration-cycle", "The type of this declaration depends on itself.");
            const auto& syntax = node.syntax;
            ID answer = deferred;
            if (const auto* alias = std::get_if<AliasDecl>(&syntax)) {
                if (!alias->parameters) {
                    if (alias->trait) answer = traitAlias(checker().type(file, alias->target));
                    else if (aliasDepth(node.source)) {
                        const Site site{file, id.index};
                        activeTypeAliases.push_back(site);
                        answer = checker().aliasOperand(file, alias->target);
                        activeTypeAliases.pop_back();
                    }
                    else answer = error;
                }
            }
            else if (const auto* trait = std::get_if<TraitDecl>(&syntax)) {
                if (trait->name && !trait->parameters)
                    answer = result.table.intern({TypeForm::Trait, std::string(interner.text(trait->name->symbol)), {}, {}, Site{file, id.index}});
            }
            else if (const auto* named = std::get_if<TypeDecl>(&syntax)) {
                if (named->name && !named->parameters) answer = nominal(ref, *named->name);
            }
            else if (const auto* enumeration = std::get_if<EnumDecl>(&syntax)) {
                if (enumeration->name && !enumeration->parameters) answer = nominal(ref, *enumeration->name);
            }
            else if (const auto* fn = std::get_if<FunctionDecl>(&syntax)) {
                if (!fn->parameters.errors.empty()) answer = error;
                else if (!fn->comptimeParameters && !runtimePacks(fn->parameters))
                    answer = signature(file, fn->result, fn->parameters, TypeForm::Closure, ownerType(file, id));
            }
            else if (const auto* op = std::get_if<OperatorDecl>(&syntax); op && !op->comptimeParameters && !op->condition) {
                const auto returns = op->result ? op->result : op->operation.conversion;
                if (returns) answer = signature(file, *returns, op->parameters, TypeForm::Closure, ownerType(file, id));
            }
            else if (const auto* fields = std::get_if<FieldDecl>(&syntax)) {
                const auto previous = std::exchange(readingPackPattern, fields->pack);
                answer = valueTypeAt(checker().type(file, fields->type), ast(file).types[fields->type.index].source);
                checker().checkVoidStorage(file, fields->type, answer, "field");
                readingPackPattern = previous;
            }
            else if (const auto* vars = std::get_if<VariableDecl>(&syntax)) {
                const auto& item = vars->declarators[slot];
                if (!item.comptimeParameters) {
                    const bool mut = writtenMutableType(file, vars->type);
                    answer = bindingType(valueTypeAt(checker().type(file, vars->type), ast(file).types[vars->type.index].source), mut);
                    checker().checkVoidStorage(file, vars->type, answer, "variable");
                    const auto value = result.table.valueType(answer);
                    if (value == inferred || result.table.inferredArray(value)) {
                        state.initialized.insert(key);
                        auto initial = constantExpression(file, item.initializer, {value, writtenPattern(file, vars->type, answer)});
                        const auto* assignment = std::get_if<AssignmentExpr>(&ast(file).exprs[ungroup(file, item.initializer).index].syntax);
                        if (assignment && interner.text(assignment->operation) == ":=" && result.table[initial].name == "void")
                            initial = fail(item.at.source, "own.transfer-value", "A transfer does not produce a value to bind.");
                        answer = bindingType(initial, mut);
                    }
                }
            }
            state.active.erase(key);
            state.declared.emplace(key, answer);
            return answer;
        }

        inline ID resolved(const NameUse* entry, bool asType, ID expected) {
            if (!entry || !entry->name) return deferred;
            const auto& target = entry->target;
            const auto word = interner.text(*entry->name);
            if (target.status == NameStatus::Error) return error;
            if (target.status == NameStatus::Builtin) {
                if (asType && detail::isPrimitiveTypeName(word)) return result.table.primitive(word);
                if (!asType && (word == "true" || word == "false")) return result.table.primitive("bool");
                return fail(entry->range, "type.name-category", "A type name cannot be used as a value here.");
            }
            if (target.identity && std::holds_alternative<ModuleID>(*target.identity))
                return fail(entry->range, "type.name-category", "This name denotes a module.");
            if (target.identity) {
                if (const auto* keyword = std::get_if<CKeywordType>(&*target.identity))
                    return asType ?
                        result.table.primitive(keyword->primitive)
                        : fail(entry->range, "type.name-category", "A type name cannot be used as a value here.");
            }
            if (const auto* ref = identity(entry)) {
                const auto& decl = ast(ref->file).decls[ref->declaration.index].syntax;
                const bool isType = std::holds_alternative<TypeDecl>(decl)
                    || std::holds_alternative<EnumDecl>(decl)
                    || std::holds_alternative<AliasDecl>(decl)
                    || std::holds_alternative<TraitDecl>(decl);
                if (asType != isType && target.kind != "variant")
                    return fail(entry->range, "type.name-category", asType ? "This name does not denote a type." : "This name does not denote a value.");
                if (const auto* alias = std::get_if<AliasDecl>(&decl); alias && !alias->trait) {
                    const ComptimeArgumentList omitted{{entry->range, {}}, {}, {}};
                    if (alias->parameters) return appliedType(entry->range.file, entry, omitted);
                    const auto value = declarationType(*ref);
                    if (result.table[value].form == TypeForm::AliasDeclaration)
                        return appliedType(entry->range.file, entry, omitted);
                    rememberAlias(*entry, value);
                    return value;
                }
                return declarationType(*ref);
            }
            if (target.status == NameStatus::Local && target.binding) {
                checker().bindDefinitionLocal({target.binding->file, target.binding->begin});
                const auto& bindings = lexicalBindings(*entry);
                if (target.kind == "pack") {
                    const auto value = packBinding(entry);
                    if (result.table[value].form == TypeForm::Pack || packParameters.contains(value)) {
                        if (readingPackPattern || entry->range == bareRuntimePack) return value;
                        const auto hint = runtimePackPattern && runtimePackPattern->begin <= entry->range.begin
                            && entry->range.end <= runtimePackPattern->end && runtimePackPattern->file == entry->range.file
                            ? "To apply a type constructor to every element, write an alias such as `Slice<Ts>... values`." : "";
                        return fail(entry->range, "type.bare-pack", "A pack must be expanded, indexed, iterated or queried.", hint);
                    }
                    if (const auto known = valueBinding(entry); known != deferred)
                        return asType ? fail(entry->range, "type.name-category", "This pack contains values.") : result.table[known].parts.front();
                    return value;
                }
                if (auto it = bindings.find({target.binding->file, target.binding->begin}); it != bindings.end()) {
                    if (const auto value = valueBinding(entry); value != deferred)
                        return asType ? fail(entry->range, "type.name-category", "A compile-time value is not a type.") : result.table[value].parts.front();
                    if ((target.kind == "comptime-parameter") != asType) return fail(entry->range, "type.name-category", "The name has the wrong category here.");
                    return specializeBinding(it->second, entry->range);
                }
            }
            if (target.status == NameStatus::None) {
                const auto& shape = result.table[expected];
                if (shape.declaration) {
                    const auto it = index.members.find(*shape.declaration);
                    if (it != index.members.end() && (!it->second.completeBody || !concreteType(expected))) return deferred;
                }
                if (entry->name) {
                    const auto& module = index.graph.modules[index.graph.files.at(entry->range.file).module.index];
                    const auto symbol = *entry->name;
                    if (module.conflictingNames.contains(symbol)) return error;
                    if (const auto shared = module.nameSites.find(symbol); shared != module.nameSites.end())
                        return fail(entry->range, "type.unknown-name", "No binding for " + diagnosticCode(word) + " in this file.",
                            "Write " + diagnosticCode("module:" + std::string(word)) + " or import the declaration.", {{shared->second, "Declaration in this module"}});
                    if (const auto hidden = module.privateSites.find(symbol); hidden != module.privateSites.end()) {
                        std::vector<DiagnosticRelated> declarations;
                        for (auto at : hidden->second) declarations.push_back({at, "Private declaration"});
                        return fail(entry->range, "type.unknown-name", diagnosticCode(word) + " is private to each file that declares it.", {}, std::move(declarations));
                    }
                }
                return fail(entry->range, "type.unknown-name", "No binding for " + diagnosticCode(word) + " in this context.");
            }
            return deferred;
        }
    };
} // namespace AOO::Frontend