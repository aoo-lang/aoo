#pragma once

#include "TraitMatching.hpp"

namespace AOO::Frontend {
    template<typename Derived>
    struct OperatorChecker : TraitMatching<TypeChecker> {
        using TraitMatching<TypeChecker>::TraitMatching;

    protected:
        inline Derived& checker() { return static_cast<Derived&>(*this); }

        std::set<Key> invalidPackRequirements;
        std::set<Key> invalidTraitFields;

        inline void validateTraitFields(ID owner, const ImplementedTrait& impl, const NameIndex::TypeMembers& members, bool definition = false) {
            const auto* concrete = membersOf(owner);
            for (auto field : members.fields) {
                const auto& requirement = std::get<FieldRequirementDecl>(syntaxOf(field));
                if (!requirement.name) continue;
                const auto name = requirement.name->symbol;
                const Key key{impl.implementation.file, impl.implementation.declaration.index, name.index};
                if (invalidTraitFields.contains(key)) continue;
                const auto wanted = requirementType(field, owner, impl.identity);
                if (concrete && !concrete->enumeration) {
                    const auto it = concrete->names.find(name);
                    if (it != concrete->names.end() && it->second.kind == "field-pack"
                        && (definition || invalidPackRequirements.contains({impl.implementation.file, impl.implementation.declaration.index, name.index}))) continue;
                    if (it != concrete->names.end() && it->second.kind == "field") {
                        const auto actual = specializeType(owner, declarationType(*identityOf(it->second)));
                        if (actual == wanted || actual == error || wanted == error
                            || (definition && (!concreteType(actual) || !concreteType(wanted)))) continue;
                    }
                }
                if (definition) invalidTraitFields.insert(key);
                std::vector<DiagnosticRelated> related;
                if (!definition) if (const auto use = instantiationSites.find(owner); use != instantiationSites.end())
                    related.push_back({use->second, "Instantiated here"});
                fail(impl.at, "type.trait-field",
                    "Expected the field " + diagnosticCode(interner.text(name)) + " with exact type " + diagnosticCode(result.table.spelling(wanted)) + ".", {},
                    std::move(related));
            }
        }

        inline void validateImplementations(ID owner) {
            if (owner != result.table.valueType(owner)) return;
            const auto* entries = implementationsFor(owner);
            if (!entries) return;
            const auto* concrete = membersOf(owner);
            std::map<ID, const ImplementedTrait*> seen;
            for (const auto& impl : *entries) {
                if (impl.invalidForwardingForm) continue;
                if (!impl.forwarded && !implementationEnabled(impl.implementation, owner, true)) continue;
                if (rejectedTypes.contains(owner) || !permittedComponents(impl.identity, impl.at)) continue;
                // Aliases and generic owners may have substituted previously
                // unknown arguments since the implementation was indexed.
                const auto& params = std::get<TraitDecl>(syntaxOf(impl.trait)).parameters;
                if (params && !requirements(*params, result.table[impl.identity].parts, impl.at)) continue;
                if (const auto [first, fresh] = seen.emplace(impl.identity, &impl); !fresh) {
                    const auto at = impl.forwarded ? std::ranges::find(*entries, impl.identity, &ImplementedTrait::identity)->at : impl.at;
                    const auto key = std::pair{owner, impl.identity};
                    if (firstPointerForwardingOverlap(owner, *first->second, impl)
                        && std::ranges::none_of(traitQueryErrors, [&](const auto& entry) { return entry.first == key; }))
                        fail(at, "type.duplicate-implementation", "This type already implements "
                            + diagnosticCode(result.table.spelling(impl.identity)) + ".", {}, {{first->second->at, "Previous implementation"}});
                    continue;
                }
                if (impl.pointerForwarded) {
                    checkForwardingMembers(impl.implementation, owner, impl.identity);
                    continue;
                }
                const auto& members = traits.at(*result.table[impl.identity].declaration);
                validateTraitFields(owner, impl, members);
                if (impl.forwarded) {
                    for (auto ref : concrete->blocks) for (const auto& item : std::get<EnumDecl>(syntaxOf(ref)).body.variants) {
                        const auto* v = std::get_if<Variant>(&item);
                        if (!v || !v->name) continue;
                        if (v->payload) {
                            const auto payload = specializeType(owner, type(ref.file, *v->payload));
                            if (satisfies(payload, impl.identity, v->name->at.source) == false)
                                fail(v->name->at.source, "type.trait-payload", "The payload does not implement " + diagnosticCode(result.table.spelling(impl.identity)) + ".");
                        }
                        else {
                            const auto nonVoid = [&](DeclarationRef method) {
                                const auto pattern = methodPattern(method);
                                if (!pattern) return false;
                                const auto sig = traitSignature(method, owner, impl.identity, pattern->parameters);
                                return sig.index > inferred.index && result.table[result.table[sig].parts.front()].name != "void";
                            };
                            if (
                                std::ranges::any_of(members.operators, nonVoid)
                                || std::ranges::any_of(
                                    members.names,
                                    [&](const auto& m) {
                                        return m.second.kind == "method" && nonVoid(*identityOf(m.second));
                                    }
                                )
                            ) fail(v->name->at.source, "type.trait-payload", "A variant without a payload cannot supply a result of a type other than `void`.");
                        }
                    }
                    for (auto op : members.operators)
                        if (mentionsSelf(op)) fail(impl.at, "type.trait-forward", "Cannot forward an operator that uses `type(self)` outside its receiver.");
                }
                std::vector<ProgramTypes::RequiredMethod> missing;
                auto* actions = recordEditorActions && !speculative && !checkingDefinitions && !impl.forwarded ? &missing : nullptr;
                validateTraitMethods(owner, impl, members, nullptr, actions);
                if (!impl.forwarded) validateTraitOperators(owner, impl, members, nullptr, actions);
                if (actions) {
                    std::ranges::sort(missing, {}, [&](const auto& method) {
                        return ast(method.declaration.file).decls[method.declaration.declaration.index].source;
                    });
                    auto [entry, fresh] = result.requiredMethods.try_emplace(impl.at, ProgramTypes::RequiredMethods{impl.implementation, missing});
                    if (!fresh && (entry->second.implementation != impl.implementation
                        || !std::ranges::equal(entry->second.methods, missing, [&](const auto& left, const auto& right) {
                            return left.declaration == right.declaration && left.parameters == right.parameters
                                && sameRequiredSignature(left.declaration, left.signature, right.signature);
                        })))
                        entry->second.consistent = false;
                }
            }
        }

        inline bool sameRequiredSignature(DeclarationRef ref, ID left, ID right) const {
            if (left == right) return true;
            if (left <= inferred || right <= inferred) return false;
            const auto& syntax = syntaxOf(ref);
            const auto* fn = std::get_if<FunctionDecl>(&syntax);
            const auto& params = fn ? fn->parameters : std::get<OperatorDecl>(syntax).parameters;
            const auto& a = result.table[left];
            const auto& b = result.table[right];
            if (a.parts.size() != 1 + params.items.size() || a.parts.size() != b.parts.size()
                || a.parts.front() != b.parts.front() || a.transfers != b.transfers) return false;
            // The edit spells the receiver as `self`, regardless of its type.
            for (std::size_t i = 0; i < params.items.size(); ++i)
                if (!params.items[i].receiver && a.parts[i + 1] != b.parts[i + 1]) return false;
            return true;
        }

        inline bool independentRequiredSignatures(const ProgramTypes::RequiredMethods& missing, const GenericImplementation& pattern) {
            if (result.table[pattern.trait].form != TypeForm::Trait) return false;
            checkingDefinitions = true;
            return std::ranges::all_of(missing.methods, [&](const auto& method) {
                if (method.signature <= inferred) return false;
                const auto before = result.diagnostics.size();
                const auto symbolic = traitSignature(method.declaration, pattern.target.signature, pattern.trait, method.parameters);
                return result.diagnostics.size() == before && sameRequiredSignature(method.declaration, method.signature, symbolic);
            });
        }

        inline void recordRequiredMethod(DeclarationRef requirement, ID owner, ID trait, const Parameters& parameters,
            std::vector<ProgramTypes::RequiredMethod>& missing) {
            const auto pattern = checker().methodPattern(requirement);
            const auto signature = !pattern || runtimePacks(parameters) ? deferred
                : traitSignature(requirement, owner, trait, pattern->parameters);
            missing.push_back({requirement, signature, pattern ? pattern->parameters : std::vector<ID>{}});
        }

        inline void validateTraitMethods(ID owner, const ImplementedTrait& impl, const NameIndex::TypeMembers& members,
            std::vector<DeclID>* definitionMethods = nullptr, std::vector<ProgramTypes::RequiredMethod>* missing = nullptr) {
            for (const auto& [name, method] : impl.methods) {
                const auto declared = members.names.find(name);
                const auto& fn = std::get<FunctionDecl>(syntaxOf(method));
                if (declared == members.names.end() && hasTraitHole(impl.identity)) {
                    if (definitionMethods) {
                        if (methodEnabled(method, owner, impl.identity) != false) definitionMethods->push_back(method.declaration);
                    } else if (fn.body && !fn.comptimeParameters && !runtimePacks(fn.parameters) && methodEnabled(method, owner, impl.identity) != false) {
                        const auto signature = traitSignature(method, owner, impl.identity);
                        if (signature.index > inferred.index) {
                            const auto instance = checker().functionInstance(impl.at, method, {owner, impl.identity}, signature, owner);
                            if (instance) result.instances[*instance].trait = impl.identity;
                        }
                    }
                } else if (declared == members.names.end() || declared->second.kind != "method") {
                    fail(fn.name->at.source, "type.trait-member", "The trait does not declare this method.");
                }
            }
            for (const auto& [name, member] : members.names) {
                if (member.kind != "method") continue;
                const auto requirement = *identityOf(member);
                const auto& fn = std::get<FunctionDecl>(syntaxOf(requirement));
                const auto word = interner.text(name);
                const auto def = impl.methods.find(name);
                if (definitionMethods ? !definitionMethodEnabled(requirement, owner, impl.identity)
                    : methodEnabled(requirement, owner, impl.identity) == false) continue;
                if (impl.forwarded) {
                    if (fn.parameters.items.empty() || !fn.parameters.items.front().receiver || mentionsSelf(requirement))
                        fail(impl.at, "type.trait-forward", "Cannot forward " + diagnosticCode(word) + ". It needs a receiver and cannot use `type(self)` elsewhere.");
                    continue;
                }
                if (def == impl.methods.end() && !fn.body) {
                    fail(impl.at, "type.trait-required", "The required method " + diagnosticCode(word) + " is missing.");
                    if (missing) recordRequiredMethod(requirement, owner, impl.identity, fn.parameters, *missing);
                    continue;
                }
                if (def != impl.methods.end()) {
                    const auto& supplied = std::get<FunctionDecl>(syntaxOf(def->second));
                    if (!matchingSignature(requirement, def->second, owner, impl.identity, definitionMethods != nullptr)) {
                        fail(supplied.name->at.source, "type.trait-signature", "The method signature does not match the trait.");
                        continue;
                    }
                    if (definitionMethods) definitionMethods->push_back(def->second.declaration);
                }
                if (!definitionMethods && !fn.comptimeParameters && !runtimePacks(fn.parameters)) traitMethod(owner, impl, requirement, impl.at);
            }
        }

        inline void validateTraitOperators(ID owner, const ImplementedTrait& impl, const NameIndex::TypeMembers& members,
            std::vector<DeclID>* definitionMethods = nullptr, std::vector<ProgramTypes::RequiredMethod>* missing = nullptr) {
            checkMemberOperators(impl.operators, owner, impl.identity);
            const auto matching = [&](DeclarationRef ref, const std::vector<DeclarationRef>& list) -> std::optional<DeclarationRef> {
                const auto& op = operatorDecl(ref);
                for (auto other : list) {
                    const auto& candidate = operatorDecl(other);
                    if (op.operation.spelling != candidate.operation.spelling || op.parameters.items.size() != candidate.parameters.items.size()) continue;
                    if (
                        op.operation.conversion
                        && (
                            !candidate.operation.conversion
                            || conversionTarget(ref, owner, impl.identity) != conversionTarget(other, owner, impl.identity)
                        )
                    ) continue;
                    if (std::ranges::equal(op.parameters.items, candidate.parameters.items, {}, &Parameter::receiver, &Parameter::receiver)) return other;
                }
                return {};
            };
            const auto active = [&](DeclarationRef ref) {
                return definitionMethods ? definitionMethodEnabled(ref, owner, impl.identity) : methodEnabled(ref, owner, impl.identity) != false;
            };
            for (auto ref : members.operators) {
                const auto& op = operatorDecl(ref);
                if (!op.body && active(ref) && !matching(ref, impl.operators)) {
                    fail(impl.at, "type.trait-required", "A required operator is missing.");
                    if (missing) recordRequiredMethod(ref, owner, impl.identity, op.parameters, *missing);
                }
            }
            for (auto ref : impl.operators) {
                const auto declared = matching(ref, members.operators);
                const auto at = operatorDecl(ref).operation.nameSource();
                if (!declared) {
                    if (!hasTraitHole(impl.identity)) fail(at, "type.trait-member", "The trait does not declare this operator.");
                }
                else if (!active(*declared)) continue;
                else if (!matchingSignature(*declared, ref, owner, impl.identity, definitionMethods != nullptr))
                    fail(at, "type.trait-signature", "The operator signature does not match the trait.");
                else if (definitionMethods) definitionMethods->push_back(ref.declaration);
            }
        }

        inline GenericBodyChecks::ImplementationDefinitions checkImplementationDefinitions(const std::vector<GenericImplementation>& patterns) {
            GenericBodyChecks::ImplementationDefinitions methods;
            for (const auto& pattern : patterns) {
                const auto ref = pattern.declaration;
                auto& bodies = methods[{ref.file, ref.declaration.index}];
                const auto trait = pattern.trait;
                if (result.table[trait].form != TypeForm::Trait || rejectedImplementationDefinitions.contains({ref.file, ref.declaration.index})
                    || std::get<TraitImplementationDecl>(syntaxOf(ref)).forwarding || !checkImplementationCondition(ref)) continue;
                const auto impl = describeImplementation(ref, trait);
                const auto& members = traits.at(*result.table[trait].declaration);
                validateTraitFields(pattern.target.signature, impl, members, true);
                validateTraitMethods(pattern.target.signature, impl, members, &bodies);
                validateTraitOperators(pattern.target.signature, impl, members, &bodies);
            }
            return methods;
        }

        inline ID traitMember(TypedExpression& checked, const SpelledName& name, ID owner, ID trait, bool bound, bool dynamic = false) {
            const auto& members = traits.at(*result.table[trait].declaration);
            const auto at = name.at.source;
            const auto it = members.names.find(name.symbol);
            if (it == members.names.end()) {
                if (hasTraitHole(trait)) return unknownHoleOperation();
                const auto before = result.diagnostics.size();
                fail(at, "type.unknown-member", "This trait does not declare the requested member.");
                markDefinitionOperation(before, at);
                return error;
            }
            const auto ref = *identityOf(it->second);
            const auto concrete = runtimeType(owner);
            const bool symbolic = checkingDefinitions && (!concreteType(concrete) || !concreteType(trait));
            const auto query = owner == deferred || owner == trait || validatingDefault() || symbolic
                ? ImplementationQuery{} : implementation(concrete, runtimeType(trait), at);
            if (query.failed) return error;
            const auto* impl = query.value;
            if (owner != deferred && owner != trait && !impl && !validatingDefault() && !symbolic)
                return fail(at, "type.trait-missing", "This type does not implement the requested trait.");
            if ((!current || current->trait != trait) && !members.fieldVisible(name.symbol, at, interner))
                return fail(at, "type.private-field", "This trait member is private.");
            checked.trait = trait;
            checked.target = ref;
            if (dynamic) {
                const auto restriction = dispatchRestriction(ref);
                if (!restriction.empty())
                    return fail(at, "type.trait-pointer-member", diagnosticCode(interner.text(name.symbol)) + ": " + std::string(restriction));
                const auto* fn = std::get_if<FunctionDecl>(&syntaxOf(ref));
                if (fn && runtimePacks(fn->parameters)) checked.builtin = "dispatch-pack";
                else {
                    const auto& layout = dispatchLayout(trait);
                    const auto slot = std::ranges::find_if(layout.slots, [&](const auto& candidate) { return candidate == ref; });
                    checked.dispatchSlot = static_cast<std::size_t>(slot - layout.slots.begin());
                    if (fn) checked.builtin = "dispatch";
                }
            }
            if (it->second.kind == "requirement") {
                if (!bound) return fail(at, "type.trait-field", "A field requires a value.");
                if (const auto* record = membersOf(concrete)) {
                    const auto found = record->names.find(name.symbol);
                    if (found != record->names.end()) checked.target = *identityOf(found->second);
                }
                return requirementType(ref, owner, trait);
            }
            const auto& fn = std::get<FunctionDecl>(syntaxOf(ref));
            if (invalidParameters(fn.comptimeParameters)) return error;
            if (bound) {
                if (fn.parameters.items.empty() || !fn.parameters.items.front().receiver)
                    return fail(at, "type.static-receiver", "This function needs a declaration path.");
                const auto& self = fn.parameters.items.front();
                checked.receiver = self.transfer ? "~self" : self.mutableReceiver ? "self!" : "self";
            }
            checked.traitDeclaration = ref;
            if (owner == deferred) return deferred;
            if (methodEnabled(ref, owner == trait ? deferred : owner, trait) == false)
                return fail(at, "type.declaration-condition", "This trait member's declaration condition is false for the selected arguments.");
            if (fn.comptimeParameters || runtimePacks(fn.parameters)) {
                if (checkingDefinitions && impl) {
                    const auto method = impl->methods.find(name.symbol);
                    if (method != impl->methods.end()) checked.target = method->second;
                }
                checked.traitOwner = owner;
                return deferred;
            }
            const auto signature = traitSignature(ref, owner, trait, {}, &checked);
            if (!impl || signature.index <= inferred.index) return signature;
            auto target = traitMethod(concrete, *impl, ref, at);
            if (!target) return deferred;
            checked.target = target->declaration;
            checked.instance = target->instance;
            return signature;
        }

        inline ID fallbackMethod(TypedExpression& checked, const SpelledName& name, ID owner) {
            const auto* entries = implementationsFor(owner);
            const ImplementedTrait* selected = nullptr;
            const ImplementedTrait* hidden = nullptr;
            std::vector<std::pair<ID, DeclarationRef>> hiddenMethods;
            if (entries) for (const auto& entry : *entries) {
                const auto& members = traits.at(*result.table[entry.identity].declaration);
                const auto it = members.names.find(name.symbol);
                if (it == members.names.end() || it->second.kind != "method") continue;
                if (!traitVisible(name.at.source, entry.identity)) {
                    hidden = &entry;
                    if (recordEditorActions && !speculative && !checkingDefinitions && !entry.invalidForwardingForm
                        && members.fieldVisible(name.symbol, name.at.source, interner)) {
                        const auto method = *identityOf(it->second);
                        const auto& fn = std::get<FunctionDecl>(syntaxOf(method));
                        if (!fn.parameters.items.empty() && fn.parameters.items.front().receiver
                            && (fn.body || entry.forwarded || entry.methods.contains(name.symbol)))
                            hiddenMethods.emplace_back(entry.identity, method);
                    }
                    continue;
                }
                const auto query = implementation(owner, entry.identity, name.at.source);
                if (query.failed) return error;
                if (query.value != &entry) continue;
                if (selected) return fail(
                    name.at.source,
                    "type.ambiguous-method",
                    "Ambiguous method between " + diagnosticCode(result.table.spelling(selected->identity)) + " and " + diagnosticCode(result.table.spelling(entry.identity)) + ".",
                    "Choose the trait explicitly, as in " + diagnosticCode(result.table.spelling(selected->identity)
                        + ":" + std::string(interner.text(name.symbol)) + "(value)") + "."
                );
                selected = &entry;
            }
            if (selected) return traitMember(checked, name, owner, selected->identity, true);
            const auto* members = membersOf(owner);
            if (members && !members->completeBody) return deferred;
            if (!concreteType(owner)) {
                // A specialization can select a trait method, but it cannot
                // add member names to a complete nominal declaration.
                if (!checkingDefinitions || !members || std::ranges::any_of(traits, [&](const auto& entry) {
                    const auto found = entry.second.names.find(name.symbol);
                    return found != entry.second.names.end() && found->second.kind == "method";
                })) return deferred;
            }
            if (entries && std::ranges::any_of(*entries, [&](const ImplementedTrait& item) {
                return traitVisible(name.at.source, item.identity) && hasTraitHole(item.identity);
            })) return unknownHoleOperation();
            Diagnostic diagnostic{"type.unknown-member", "This type does not declare the requested member.", name.at.source};
            if (hidden) {
                const auto trait = declarationOf(hidden->identity);
                const auto& scope = index.graph.files.at(name.at.source.file);
                const auto origin = index.graph.files.at(trait.file).module;
                const auto traitName = result.table[hidden->identity].name;
                const auto visibility = typeVisibility(hidden->identity);
                std::string help;
                if (visibility != Visibility::Private && scope.module == origin)
                    help = "Import the trait or call " + diagnosticCode("module:" + traitName + ":" + std::string(interner.text(name.symbol)) + "(value)") + ".";
                else if (visibility == Visibility::Exported) help = "Import the trait that declares this method.";
                if (!help.empty()) {
                    diagnostic.message = "Trait " + diagnosticCode(traitName) + " is outside this file's scope.";
                    diagnostic.help = std::move(help);
                    diagnostic.related.push_back({typeDeclarationSite(trait), "Trait declared here"});
                }
            }
            if (diagnostic.help.empty()) diagnostic.help = privateTypeHelp(owner);
            if (!hiddenMethods.empty()) {
                // Checking a hidden implementation can evaluate conditions or report errors of its own.
                diagnostic.traitImportCandidates = checker().checkingTrial([&](Derived& trial) {
                    std::vector<DeclarationSite> candidates;
                    for (const auto& [trait, method] : hiddenMethods) {
                        const auto query = trial.implementation(owner, trait, name.at.source);
                        if (!query.value || query.failed || trial.methodEnabled(method, owner, trait) == false) continue;
                        const auto declaration = trial.declarationOf(trait);
                        candidates.emplace_back(declaration.file, declaration.declaration.index);
                    }
                    return candidates;
                });
            }
            return fail(std::move(diagnostic));
        }

        inline bool traitVisible(SourceRange at, ID trait) {
            const auto& scope = index.graph.files.at(at.file);
            const auto declaration = declarationOf(trait);
            const auto namesTrait = [&](const auto& entry) {
                const auto* ref = std::get_if<DeclarationRef>(&entry.second);
                if (!ref) return false;
                if (ref->file == declaration.file && ref->declaration == declaration.declaration) return true;
                const auto* alias = std::get_if<AliasDecl>(&syntaxOf(*ref));
                return alias && alias->trait && includesTrait(declarationType(*ref), trait);
            };
            if (std::ranges::any_of(scope.imports, namesTrait) || std::ranges::any_of(scope.names, namesTrait)) return true;
            const auto found = localTraits.find(at.file);
            return found != localTraits.end()
                && std::ranges::any_of(
                    found->second,
                    [&](const auto& entry) {
                        const auto& [range, target] = entry;
                        return range.begin <= at.begin && at.end <= range.end && includesTrait(declarationType(target), trait);
                    }
                );
        }

        inline ID conversionTarget(DeclarationRef ref, ID owner, ID trait) {
            const auto sig = traitSignature(ref, owner, trait);
            return sig.index <= inferred.index ? sig : result.table[sig].parts.front();
        }

        std::set<SourceRange> duplicateOperators;

        inline void checkMemberOperators(const std::vector<DeclarationRef>& operators, ID owner, ID trait = deferred) {
            std::map<std::tuple<std::string_view, std::size_t, std::size_t, ID>, SourceRange> seen;
            for (auto ref : operators) {
                const auto& op = operatorDecl(ref);
                const auto& items = op.parameters.items;
                const auto receiver = std::ranges::find_if(items, [](const auto& item) { return item.receiver; });
                if (receiver == items.end()) continue;
                const auto target = !op.operation.conversion ? deferred : trait != deferred ? conversionTarget(ref, owner, trait)
                    : specializeType(owner, type(ref.file, *op.operation.conversion));
                if (op.operation.conversion && target.index <= inferred.index) continue;
                const auto at = op.operation.nameSource();
                const auto [first, fresh] = seen.try_emplace(std::tuple{op.operation.spelling ? interner.text(*op.operation.spelling) : std::string_view{}, items.size(),
                    static_cast<std::size_t>(receiver - items.begin()), target}, at);
                if (!fresh && duplicateOperators.insert(at).second)
                    fail(at, "type.duplicate-member", "This operator form has already been declared.", {}, {{first->second, "Previous declaration"}});
            }
        }

        inline std::optional<DeclarationRef> findOperator(
            const std::vector<DeclarationRef>& operators,
            std::string_view name,
            std::size_t count,
            std::size_t receiver,
            ID conversion = deferred,
            ID owner = deferred,
            ID trait = deferred
        ) {
            for (auto ref : operators) {
                const auto& op = operatorDecl(ref);
                if (op.parameters.items.size() != count || !op.parameters.items[receiver].receiver) continue;
                if (op.operation.spelling && interner.text(*op.operation.spelling) == name) {
                    if (name == ".." && op.condition && owner.index > inferred.index && concreteType(owner)
                        && result.table[owner].form != TypeForm::TraitSelf
                        && evaluateCondition(ref, op.condition->expression, owner, op.comptimeParameters, {owner},
                            trait == deferred ? std::nullopt : std::optional{trait}).value == false) continue;
                    return ref;
                }
                if (
                    op.operation.conversion
                    && conversion != deferred
                    && (trait == deferred ? specializeType(owner, type(ref.file, *op.operation.conversion)) : conversionTarget(ref, owner, trait)) == conversion
                ) return ref;
            }
            return {};
        }

        inline std::optional<DeclarationRef> ownOperator(ID owner, std::string_view name, std::size_t count = 1, std::size_t receiver = 0, ID conversion = deferred) {
            const auto* members = membersOf(owner);
            return members ? findOperator(members->operators, name, count, receiver, conversion, owner) : std::nullopt;
        }

        inline void validateIteration(DeclarationRef ref, ID owner, ID signature, bool mut) {
            const auto& op = operatorDecl(ref);
            const auto at = op.operation.at.source;
            const auto& params = op.parameters.items;
            if (params.size() != 1 || !params.front().receiver || params.front().transfer || params.front().mutableReceiver != mut)
                fail(at, "type.iteration-receiver", "An iteration operator takes only the corresponding view receiver.");
            const auto iter = result.table[signature].parts.front();
            const auto item = iterationElement(iter, true);
            if (item == error || (mut && result.table[item].form != TypeForm::Mutable)) {
                fail(at, "type.iteration-result", mut ? "A mutable iteration operator must yield a non-nullable pointer with a mutable pointee."
                    : "An iteration operator must yield a non-nullable pointer.");
                return;
            }
            if (!mut) return;
            if (const auto read = ownOperator(owner, "in")) {
                const auto sig = operatorSignature(*read, owner);
                if (sig.index <= inferred.index) return;
                const auto other = iterationElement(result.table[sig].parts.front(), true);
                if (other != error && result.table.valueType(other) != result.table.valueType(item))
                    fail(at, "type.iteration-result", "The two iteration operators must yield pointers to the same element type.");
            }
        }

        std::set<SourceRange> invalidEndOperators;

        inline bool validateEndOperator(DeclarationRef ref, std::optional<ID> returned = {}) {
            const auto& op = operatorDecl(ref);
            const auto& params = op.parameters.items;
            if (index.files.at(ref.file)->hasError(op.parameters.at.source)) return false;
            if (!op.comptimeParameters && params.size() == 1 && params.front().receiver && !params.front().transfer && !params.front().mutableReceiver) {
                const auto type = returned ? *returned : op.result ? this->type(ref.file, *op.result) : deferred;
                if (type == deferred || type == result.table.primitive("usize")) return true;
                if (type == error) return false;
            }
            const auto at = op.operation.nameSource();
            if (invalidEndOperators.insert(at).second)
                fail(at, "type.end-signature", "An end operator must have the signature `usize op..(self)` with no compile-time parameters.");
            return false;
        }

        inline void checkEndOperatorDeclarations() {
            const auto spelling = interner.find("..");
            if (!spelling) return;
            for (const auto& [file, input] : index.files) for (std::size_t i = 0; i < input->ast.decls.size(); ++i) {
                const auto* op = std::get_if<OperatorDecl>(&input->ast.decls[i].syntax);
                if (op && op->operation.spelling == spelling) validateEndOperator({file, DeclID{i}});
            }
        }

        inline void validateIndex(DeclarationRef ref, ID owner, ID sig) {
            const auto& op = operatorDecl(ref);
            if (!op.operation.spelling || sig.index <= inferred.index) return;
            const auto name = interner.text(*op.operation.spelling);
            if (name == "..") {
                validateEndOperator(ref, result.table[sig].parts.front());
                return;
            }
            if (name == "in" || name == "in!") {
                validateIteration(ref, owner, sig, name == "in!");
                return;
            }
            const bool slice = name == "[..]" || name == "[..]!";
            if (!slice && name != "[]" && name != "[]!") return;
            const bool mut = name.ends_with('!');
            const auto at = op.operation.at.source;
            const auto& parts = result.table[sig].parts;
            const auto usize = result.table.primitive("usize");
            const auto parameter = slice ? result.table.wrap(TypeForm::Range, usize) : usize;
            if (
                parts.size() != 3
                || op.parameters.items.size() != 2
                || !op.parameters.items.front().receiver
                || op.parameters.items.front().mutableReceiver != mut
                || op.parameters.items.front().transfer
                || op.parameters.items[1].transfer
                || result.table[parts[2]].form == TypeForm::Mutable
                || (slice ? parts[2] != parameter
                    : result.table[parts[2]].form == TypeForm::Range || result.table[parts[2]].form == TypeForm::InclusiveRange)
            ) {
                fail(at, "type.index-signature", slice ? "Expected the appropriate `self` receiver and a `usize..usize` view parameter."
                    : "Expected the appropriate `self` receiver and an immutable view parameter of a non-range type.");
                return;
            }
            const auto& returned = result.table[parts.front()];
            if (
                returned.form != (slice ? TypeForm::Slice : TypeForm::Pointer)
                || (mut && result.table[returned.parts.front()].form != TypeForm::Mutable)
                || (!slice && (result.table[result.table.valueType(returned.parts.front())].name == "void"
                    || result.table.pointedTrait(parts.front()) != deferred))
            ) {
                fail(
                    at,
                    "type.index-result",
                    slice ?
                        "A slicing operator must return a slice with the required mutability."
                        : "An indexing operator must return a dereferenceable, non-nullable pointer with the required mutability."
                );
                return;
            }
            if (!mut) return;
            if (auto read = ownOperator(owner, slice ? "[..]" : "[]", 2, 0)) {
                const auto readSig = operatorSignature(*read, owner);
                if (readSig.index <= inferred.index || result.table[readSig].parts.size() != 3) return;
                const auto& readParts = result.table[readSig].parts;
                if (readParts[2] != parts[2]) fail(at, "type.index-signature", "Read and write index operators must take the same index type.");
                const auto& other = result.table[readParts.front()];
                if (other.form == returned.form && result.table.valueType(other.parts.front()) != result.table.valueType(returned.parts.front()))
                    fail(at, "type.index-result", "Read and write operators must agree on the element type.");
            }
        }

        inline void validateGenericIndexPair(DeclarationRef ref, ID owner) {
            const auto& write = operatorDecl(ref);
            if (!write.operation.spelling || interner.text(*write.operation.spelling) != "[]!") return;
            const auto read = ownOperator(owner, "[]", 2, 0);
            if (!read) return;
            const auto& a = operatorDecl(*read).comptimeParameters;
            const auto& b = write.comptimeParameters;
            if (!a && !b) return;
            const auto at = write.operation.at.source;
            const auto mismatch = [&] {
                fail(at, "type.index-signature", "Read and write index operators must declare the same compile-time parameters and index type.");
            };
            if (!a || !b || a->items.size() != b->items.size()) return mismatch();
            const auto left = methodPattern(*read);
            const auto right = methodPattern(ref);
            if (!left || !right) return;
            for (std::size_t i = 0; i < a->items.size(); ++i) {
                const auto& x = a->items[i];
                const auto& y = b->items[i];
                if (x.category != y.category || x.pack != y.pack || bool(x.constraint) != bool(y.constraint)
                    || x.defaults.size() != y.defaults.size()) return mismatch();
                if (x.constraint && type(read->file, *x.constraint) != substitute(*right, type(ref.file, *y.constraint), left->parameters))
                    return mismatch();
                if (!x.defaults.empty()) {
                    const bool different = checker().checkingTrial([&](Derived& trial) {
                        const auto first = trial.defaultArgument(*a, *left, left->parameters, i, owner);
                        const auto second = trial.defaultArgument(*b, *right, left->parameters, i, owner);
                        return first.index > inferred.index && second.index > inferred.index && first != second;
                    });
                    if (different) return mismatch();
                }
            }
            const auto& l = result.table[traitSignature(*read, owner, {}, left->parameters)].parts;
            const auto& r = result.table[traitSignature(ref, owner, {}, left->parameters)].parts;
            if (l.size() == 3 && r.size() == 3 && (l[2] != r[2]
                || (result.table[l.front()].form == TypeForm::Pointer && result.table[r.front()].form == TypeForm::Pointer
                    && result.table.valueType(result.table[l.front()].parts.front()) != result.table.valueType(result.table[r.front()].parts.front())))) mismatch();
        }

        inline ID operatorSignature(DeclarationRef ref, ID owner) {
            if (result.table[owner].form == TypeForm::TraitSelf) return traitSignature(ref, owner, result.table[owner].parts.front());
            if (owner == ownerType(ref.file, ref.declaration)) return declarationType(ref);
            const auto& op = operatorDecl(ref);
            const auto returns = op.result ? op.result : op.operation.conversion;
            if (!returns || op.comptimeParameters || op.condition || !concreteType(owner)) return deferred;
            if (const auto* impls = implementationsFor(owner)) for (const auto& impl : *impls) {
                const auto& candidates = impl.forwarded ? impl.operators : impl.defaults;
                if (!std::ranges::any_of(candidates, [&](auto candidate) { return candidate == ref; })) continue;
                const auto query = implementation(owner, impl.identity, impl.at);
                if (query.failed) return error;
                if (query.value != &impl) continue;
                const auto target = traitMethod(owner, impl, ref, impl.at);
                if (!target) return deferred;
                result.operatorInstances[{ref.file, ref.declaration.index, owner}] = target->instance;
                return result.instances[target->instance].signature;
            }
            if (!op.body) return deferred;
            auto [it, inserted] = result.operatorInstances.try_emplace({ref.file, ref.declaration.index, owner}, result.instances.size());
            if (!inserted) return result.instances[it->second].signature;
            const auto at = ast(ref.file).decls[ref.declaration.index].source;
            countInstance(at);
            auto& instance = result.instances.emplace_back(FunctionInstance{at, ref.declaration, {owner}, deferred, {}});
            instance.owner = owner;
            auto saved = std::exchange(current, &instance);
            auto savedScope = std::exchange(local, {});
            const auto savedID = std::exchange(currentID, it->second);
            instance.signature = signature(ref.file, *returns, op.parameters, TypeForm::Closure, owner);
            local = std::move(savedScope);
            current = saved;
            currentID = savedID;
            validateIndex(ref, owner, instance.signature);
            return instance.signature;
        }

        inline bool builtinOperator(ID owner, std::string_view op, std::size_t count) {
            const auto& t = result.table[owner];
            const bool number = TypeTable::width(t.name) != 0, integer = number && !t.name.starts_with('f');
            if (op == "!") return integer || t.name == "bool" || t.form == TypeForm::Nullable || ownOperator(owner, "if").has_value();
            if (op == "==" || op == "!=") {
                if (const auto* m = membersOf(owner); m && m->enumeration) return result.table[checker().enumTag(*m)].name != "void";
                return number
                    || t.name == "bool"
                    || t.form == TypeForm::Array
                    || t.form == TypeForm::Slice
                    || t.form == TypeForm::Pointer
                    || t.form == TypeForm::Nullable
                    || t.form == TypeForm::Function
                    || t.form == TypeForm::Closure;
            }
            if (op == "%" || op == "&" || op == "|" || op == "^" || op == "<<" || op == ">>") return integer;
            if (count == 1 && op == "-") return number && !t.name.starts_with('u');
            if (op == "+" || op == "-") return number || (count == 2 && t.form == TypeForm::Pointer);
            return number && (op == "*" || op == "/" || op == "<" || op == ">" || op == "++" || op == "--");
        }

        inline bool permitsComparisonOperator(DeclarationRef ref, ID owner, const std::vector<ID>& args,
            SourceRange at, ComparisonProbe* probe) {
            const auto& op = operatorDecl(ref);
            if (!probe || !op.condition) return true;
            const auto first = result.diagnostics.size();
            const auto value = evaluateCondition(ref, op.condition->expression, owner, op.comptimeParameters, args).value;
            const bool errors = std::ranges::any_of(result.diagnostics | std::views::drop(first),
                [](const Diagnostic& diagnostic) { return diagnostic.severity == DiagnosticSeverity::Error; });
            if (value == true && !errors) return true;
            probe->invalidCondition = value != false || errors;
            permits(ref, op.condition, {}, op.comptimeParameters, args, owner, at);
            return false;
        }

        inline OperatorMatch lookupOperator(
            SourceRange at,
            ID owner,
            std::string_view op,
            std::size_t count,
            std::size_t receiver,
            std::optional<ID> trait = {},
            ID conversion = deferred,
            bool builtinApplicable = true
        ) {
            if (result.table[owner].form == TypeForm::TraitSelf) {
                const auto required = result.table[owner].parts.front();
                if (trait && *trait != required) return {};
                const auto& operators = traits.at(*result.table[required].declaration).operators;
                return {findOperator(operators, op, count, receiver, conversion, owner, required), false, required};
            }
            if (!trait) {
                if (auto ref = ownOperator(owner, op, count, receiver, conversion)) return {ref};
                if (op == "if" || (builtinApplicable && builtinOperator(owner, op, count))) return {};
            }
            OperatorMatch match{};
            const auto* impls = implementationsFor(owner);
            if (!impls) return {};
            for (const auto& impl : *impls) {
                if (trait ? impl.identity != *trait : !traitVisible(at, impl.identity)) continue;
                auto ref = findOperator(impl.operators, op, count, receiver, conversion, owner, impl.identity);
                if (!ref) ref = findOperator(impl.defaults, op, count, receiver, conversion, owner, impl.identity);
                if (ref) {
                    if (op == "..") {
                        const auto& members = traits.at(*result.table[impl.identity].declaration);
                        if (!findOperator(members.operators, op, count, receiver, conversion, owner, impl.identity)) continue;
                    }
                    const auto query = implementation(owner, impl.identity, at);
                    if (query.failed) return {.failed = true};
                    if (query.value != &impl) continue;
                    if (match.ref) return {{}, true};
                    if (operatorDecl(*ref).comptimeParameters) {
                        const auto& members = traits.at(*result.table[impl.identity].declaration);
                        ref = findOperator(members.operators, op, count, receiver, conversion, owner, impl.identity);
                    }
                    match.ref = ref;
                    match.trait = impl.identity;
                }
            }
            return match;
        }

        // A generic operator has one fixed receiver and at most one other
        // operand. Use the method deduction rules for that operand. The chosen
        // instance belongs to this expression, since one owner can use several.
        inline ID selectOperator(
            FileID file,
            ExprID id,
            OperatorMatch& match,
            ID owner,
            std::size_t receiver,
            std::optional<ExprID> operand = {},
            ID actual = deferred,
            ArgumentFailure* rejected = nullptr,
            const ComptimeArgumentList* explicitArgs = nullptr,
            ID expectedClosure = deferred,
            ComparisonProbe* probe = nullptr,
            const ExpansionFrame* operandFrame = nullptr,
            bool structuralOperand = false
        ) {
            const auto ref = *match.ref;
            const auto& op = operatorDecl(ref);
            const auto spelling = op.operation.spelling ? interner.text(*op.operation.spelling) : std::string_view{};
            const bool iteration = spelling == "in" || spelling == "in!";
            const bool indexed = spelling == "[]" || spelling == "[]!" || spelling == "[..]" || spelling == "[..]!";
            const bool sliceEnd = spelling == "..";
            if (!op.comptimeParameters) {
                if (explicitArgs) return fail(explicitArgs->at.source, "type.argument-count", "This operator has no compile-time parameters.");
                if (op.condition && (iteration || indexed || sliceEnd || spelling == "==" || spelling == "<" || spelling == ">")
                    && result.table[owner].form != TypeForm::TraitSelf && concreteType(owner)) {
                    const auto sig = traitSignature(ref, owner, match.trait);
                    if (sig.index <= inferred.index) return sig;
                    const auto at = ast(file).exprs[id.index].source;
                    const auto concrete = runtimeType(owner);
                    const std::vector args{concrete};
                    const bool enabled = iteration || indexed || sliceEnd ? permits(ref, op.condition, {}, {}, args, concrete, at)
                        : permitsComparisonOperator(ref, concrete, args, at, probe);
                    if (!enabled) return error;
                    if (match.trait) {
                        const auto query = implementation(concrete, runtimeType(*match.trait), at);
                        if (query.failed) return error;
                        const auto* impl = query.value;
                        if (!impl) return fail(at, "type.trait-missing", "This type does not implement the requested trait.");
                        const auto& operators = traits.at(*result.table[impl->identity].declaration).operators;
                        const auto requirement = findOperator(operators, spelling, op.parameters.items.size(), receiver, deferred, concrete, impl->identity);
                        if (!requirement) return error;
                        const auto target = traitMethod(concrete, *impl, *requirement, at);
                        if (!target) return error;
                        match.ref = target->declaration;
                        match.instance = target->instance;
                    }
                    else match.instance = checker().functionInstance(at, ref, args, runtimeType(sig), concrete);
                    return match.instance ? sig : error;
                }
                return operatorSignature(ref, owner);
            }
            const auto at = ast(file).exprs[id.index].source;
            auto pattern = methodPattern(ref);
            if (!pattern) return deferred;
            pattern->signature = traitSignature(ref, owner, match.trait, pattern->parameters);
            if (pattern->signature.index <= inferred.index) return pattern->signature;
            const auto& parts = result.table[pattern->signature].parts;
            const auto& params = *op.comptimeParameters;
            Deduction deduction{params, *pattern};
            auto& types = deduction.types;
            ComptimeDefaultSites defaults;
            if (explicitArgs) {
                if (auto issue = checker().explicitArguments(file, *explicitArgs, params, *pattern, types, deduction.fixed, defaults, owner, match.trait, &deduction.pending, &deduction.argumentPatterns))
                    return *issue;
            }
            if (operand) {
                const auto other = result.table.valueType(parts[receiver ? 1 : 2]);
                const auto kind = actual == deferred ? argumentKind(file, *operand) : ArgumentKind::Typed;
                deduction.inputs.push_back({
                    *operand,
                    other,
                    kind,
                    structuralOperand ? ExpressionUse::StructuralOperand : indexed ? ExpressionUse::Index : ExpressionUse::Value,
                    actual == deferred ? std::nullopt : std::optional{actual},
                    operandFrame
                });
            }
            const auto signature = checker().deduceSignature(file, id, fixedType(deferred), deduction, DeductionMode::Final, {}, owner, match.trait,
                rejected, expectedClosure, rejected ? SignatureUse::OperatorCandidate : SignatureUse::Call);
            if (signature.index <= inferred.index) return signature;
            if (!requirements(params, types, at, owner, match.trait, rejected)) return rejected && rejected->parameter ? deferred : error;
            recordComptimeDefaults(defaults, types);
            if (validatingDefault()) return signature;
            const auto concrete = runtimeType(owner);
            for (auto& arg : types) arg = runtimeType(arg);
            if (match.trait) {
                const auto query = implementation(concrete, runtimeType(*match.trait), at);
                if (query.failed) return error;
                const auto* impl = query.value;
                if (!impl) return fail(at, "type.trait-missing", "This type does not implement the requested trait.");
                const auto definition = impl->forwarded ? ref : implementingOperator(ref, concrete, *impl).value_or(ref);
                if (iteration && !permits(definition, operatorDecl(definition).condition, {}, op.comptimeParameters, types, concrete, at)) return error;
                if (!permitsComparisonOperator(definition, concrete, types, at, probe)) return error;
                const auto target = traitMethod(concrete, *impl, ref, at, types);
                if (!target) return error;
                match.ref = target->declaration;
                match.instance = target->instance;
            }
            else {
                if (iteration && !permits(ref, op.condition, {}, op.comptimeParameters, types, concrete, at)) return error;
                if (!permitsComparisonOperator(ref, concrete, types, at, probe)) return error;
                types.insert(types.begin(), concrete);
                match.instance = checker().functionInstance(at, ref, types, runtimeType(signature), concrete);
                if (!match.instance) return error;
            }
            return signature;
        }

        inline std::optional<ID> operatorExpression(FileID file, ExprID id, std::string_view op, ID owner) {
            const auto at = ast(file).exprs[id.index].source;
            if (result.table[owner].form == TypeForm::TraitImplementation)
                return fail(at, "type.operator-operand", "A trait implementation object cannot be an operator operand.");
            auto match = lookupOperator(at, owner, op, 1, 0);
            if (match.failed) return error;
            if (match.ambiguous) return fail(at, "type.ambiguous-operator", "More than one visible trait supplies this operator form.");
            if (!match.ref) {
                if (hasCompoundHole(owner)) return unknownHoleOperation();
                return {};
            }
            ArgumentFailure rejected;
            const auto sig = selectOperator(file, id, match, owner, 0, {}, deferred, &rejected);
            if (rejected.parameter) return argumentFailure(at, rejected);
            if (sig == error) return error;
            if (sig.index <= inferred.index) return {};
            record(file, id).target = match.ref;
            record(file, id).trait = match.trait;
            record(file, id).instance = match.instance;
            return result.table[sig].parts.front();
        }

        std::set<std::pair<SourceRange, SourceRange>> reportedForwardingMembers;
        std::set<std::pair<SourceRange, std::optional<ID>>> reportedPointerDefaults;
        std::set<std::pair<ID, ID>> checkedPointerDefaultInstances;

        inline SourceRange implementationSource(DeclarationRef ref) const {
            return ast(ref.file).decls[ref.declaration.index].source;
        }

        inline bool independentForwardingCondition(DeclarationRef ref, std::optional<ID> owner = {}) {
            const auto& impl = std::get<TraitImplementationDecl>(syntaxOf(ref));
            if (!impl.condition) return true;
            const auto at = ast(ref.file).exprs[impl.condition->expression.index].source;
            if (dependsOnParameter(at)) return false;
            return owner ? implementationEnabled(ref, *owner) : checkImplementationCondition(ref);
        }

        inline bool usesPointerDefault(DeclarationRef member, ID owner, ID trait) {
            const auto& fn = std::get<FunctionDecl>(syntaxOf(member));
            return fn.comptimeParameters && fn.body && dispatchRestriction(member, true).empty()
                && (result.table[owner].parts.front() != trait || !fn.parameters.items.front().mutableReceiver)
                && methodEnabled(member, owner, trait) == true;
        }

        inline void checkForwardingMembers(DeclarationRef declaration, ID owner, ID trait) {
            const auto& members = traits.at(*result.table[trait].declaration);
            const auto at = implementationSource(declaration);
            const bool writable = result.table[owner].parts.front() != trait;
            const auto reject = [&](DeclarationRef member, std::string name, std::string_view reason, std::string help = {}) {
                const auto previous = implementationSource(member);
                if (!reportedForwardingMembers.emplace(at, previous).second) return;
                fail(at, "type.trait-pointer-forwarding", "Cannot forward " + diagnosticCode(name) + ". " + std::string(reason),
                    std::move(help), {{previous, "Trait member declared here"}});
            };
            for (auto field : members.fields) {
                const auto& requirement = std::get<FieldRequirementDecl>(syntaxOf(field));
                if (requirement.name) reject(field, std::string(interner.text(requirement.name->symbol)), "A trait pointer has no fields.");
            }
            for (auto op : members.operators)
                if (methodEnabled(op, owner, trait) == true)
                    reject(op, operatorDecl(op).operation.spelling
                        ? FunctionInstance::operatorSpelling(interner.text(*operatorDecl(op).operation.spelling)) : "op as",
                        "A trait pointer cannot dispatch this operator.");
            for (const auto& [name, target] : members.names) {
                if (target.kind != "method") continue;
                const auto member = *identityOf(target);
                if (methodEnabled(member, owner, trait) != true) continue;
                const auto& fn = std::get<FunctionDecl>(syntaxOf(member));
                const auto restriction = dispatchRestriction(member, true);
                const auto word = std::string(interner.text(name));
                if (!restriction.empty()) reject(member, word, restriction);
                else if (!writable && fn.parameters.items.front().mutableReceiver)
                    reject(member, word, "This method needs a mutable pointee.",
                        "Write " + diagnosticCode(result.table.spelling(trait) + "!*") + " as the implementation target.");
                else if (fn.comptimeParameters && !fn.body)
                    reject(member, word, "A method with compile-time parameters needs a default implementation.");
            }
        }

        inline void reportPointerDefault(DeclarationRef replacement, DeclarationRef forwarding,
            std::optional<ID> instance = {}, std::optional<SourceRange> site = {}) {
            const auto& fn = std::get<FunctionDecl>(syntaxOf(replacement));
            const auto at = fn.name->at.source;
            if (reportedPointerDefaults.contains({at, {}}) || !reportedPointerDefaults.emplace(at, instance).second) return;
            std::vector<DiagnosticRelated> related{{implementationSource(forwarding), "Forwarding implementation"}};
            if (site) related.push_back({*site, "Instantiated here"});
            fail(at, "type.trait-pointer-default", "The forwarding implementation relies on the default of "
                + diagnosticCode(interner.text(fn.name->symbol)) + ".", {}, std::move(related));
        }

        inline void validatePointerDefaults(ID owner, const ImplementedTrait& implementation, SourceRange at) {
            if (implementation.methods.empty() || !concreteType(owner)) return;
            const auto trait = implementation.identity;
            const auto declaration = *result.table[trait].declaration;
            if (!forwardingTraitDeclarations.contains(declaration) || !checkedPointerDefaultInstances.emplace(owner, trait).second)
                return;
            const auto& members = traits.at(declaration);
            for (bool writable : {false, true}) {
                const auto pointer = result.table.wrap(TypeForm::Pointer, bindingType(trait, writable));
                const auto* candidates = implementationsFor(pointer);
                if (!candidates) continue;
                for (const auto& candidate : *candidates) {
                    if (!candidate.pointerForwarded || candidate.identity != trait || !implementationEnabled(candidate.implementation, pointer)) continue;
                    for (const auto& [name, replacement] : implementation.methods) {
                        const auto member = members.names.find(name);
                        if (member != members.names.end() && member->second.kind == "method"
                            && usesPointerDefault(*identityOf(member->second), pointer, trait))
                            reportPointerDefault(replacement, candidate.implementation, owner, at);
                    }
                }
            }
        }

        inline void validatePointerForwarding(const std::vector<GenericImplementation>& patterns) {
            std::vector<GenericImplementation> forwardingPatterns;
            for (const auto& entry : patterns) {
                const auto& impl = std::get<TraitImplementationDecl>(syntaxOf(entry.declaration));
                if (result.table[entry.trait].form != TypeForm::Trait
                    || rejectedImplementationDefinitions.contains({entry.declaration.file, entry.declaration.declaration.index})) continue;
                const auto pointee = forwardingPointee(entry.target.signature);
                const bool same = pointee == entry.trait;
                const bool canMatch = pointee != deferred && result.table[pointee].declaration == result.table[entry.trait].declaration;
                if (impl.forwarding && canMatch) forwardingTraitDeclarations.insert(*result.table[entry.trait].declaration);
                if ((!impl.forwarding && !same) || (impl.forwarding && canMatch && !same)
                    || !independentForwardingCondition(entry.declaration)) continue;
                if (!impl.forwarding || !canMatch) {
                    rejectForwardingForm(entry.declaration, impl.forwarding);
                    rejectedImplementationDefinitions.emplace(entry.declaration.file, entry.declaration.declaration.index);
                } else {
                    checkForwardingMembers(entry.declaration, entry.target.signature, entry.trait);
                    forwardingPatterns.push_back(entry);
                }
            }

            for (const auto& [trait, declarations] : pointerForwarding) {
                for (const auto& [owner, declaration] : declarations) {
                    if (!implementationEnabled(declaration, owner)) continue;
                    checkForwardingMembers(declaration, owner, trait);
                    forwardingPatterns.push_back({declaration, GenericFunction{owner, {}}, trait});
                }
            }
            std::ranges::sort(forwardingPatterns, {}, [&](const auto& entry) {
                const auto at = implementationSource(entry.declaration);
                return std::pair{index.files.at(at.file)->path, at.begin};
            });
            if (forwardingPatterns.empty()) return;
            const auto check = [&](const ImplementedTrait& implementation, std::optional<ID> owner = {}) {
                if (implementation.methods.empty()) return;
                const auto trait = implementation.identity;
                const auto& members = traits.at(*result.table[trait].declaration);
                for (const auto& forwarding : forwardingPatterns) {
                    const auto& pattern = forwarding.target;
                    std::vector<ID> arguments(pattern.parameters.size(), deferred);
                    const std::vector<bool> fixed(arguments.size());
                    if (pattern.match(result.table, forwarding.trait, trait, arguments, fixed) != GenericFunction::Match::Success
                        || substitute(pattern, forwarding.trait, arguments) != trait) continue;
                    const auto pointer = substitute(pattern, pattern.signature, arguments);
                    for (const auto& [name, replacement] : implementation.methods) {
                        const auto member = members.names.find(name);
                        if (member != members.names.end() && member->second.kind == "method"
                            && usesPointerDefault(*identityOf(member->second), pointer, trait)
                            && independentForwardingCondition(implementation.implementation, owner))
                            reportPointerDefault(replacement, forwarding.declaration);
                    }
                }
            };
            for (const auto& entry : patterns) {
                const auto& impl = std::get<TraitImplementationDecl>(syntaxOf(entry.declaration));
                if (!impl.forwarding && result.table[entry.trait].form == TypeForm::Trait
                    && !rejectedImplementationDefinitions.contains({entry.declaration.file, entry.declaration.declaration.index}))
                    check(describeImplementation(entry.declaration, entry.trait));
            }
            // Evaluation may discover more implementations. Definition checks here
            // only need the implementations that already have concrete targets.
            std::vector<std::pair<ID, ImplementedTrait>> concrete;
            for (const auto& [owner, entries] : implementations) for (const auto& entry : entries)
                if (!entry.forwarded && !entry.pointerForwarded && !entry.invalidForwardingForm && !entry.methods.empty())
                    concrete.emplace_back(owner, entry);
            for (const auto& [owner, entry] : concrete) check(entry, owner);
        }

        inline std::string_view dispatchRestriction(DeclarationRef ref, bool allowComptime = false) const {
            const auto& syntax = syntaxOf(ref);
            if (std::holds_alternative<FieldRequirementDecl>(syntax))
                return mentionsSelf(ref) ? "The field type depends on `type(self)`." : "";
            const auto& fn = std::get<FunctionDecl>(syntax);
            if (fn.parameters.items.empty() || !fn.parameters.items.front().receiver)
                return "A static function has no receiver.";
            if (fn.parameters.items.front().transfer)
                return "A trait pointer cannot transfer ownership of its pointee.";
            if (fn.contracts && fn.parameters.items.front().name && std::ranges::any_of(fn.contracts->items, [&](const auto& contract) {
                return !contract.path.empty() && contract.path.front().symbol == fn.parameters.items.front().name->symbol;
            })) return "A trait pointer cannot void part of its pointee.";
            if (fn.comptimeParameters && !allowComptime) return "The method has compile-time parameters of its own.";
            if (mentionsSelf(ref)) return "The method signature depends on `type(self)`.";
            if (fn.condition) {
                const auto& tree = ast(ref.file);
                const auto condition = tree.exprs[fn.condition->expression.index].source;
                if (std::ranges::any_of(tree.exprs, [&](const auto& expression) {
                    const auto* literal = std::get_if<LiteralExpr>(&expression.syntax);
                    return literal && condition.begin <= expression.source.begin && expression.source.end <= condition.end
                        && interner.text(literal->spelling) == "self";
                })) return "The method condition depends on `type(self)`.";
            }
            return {};
        }

        inline const DispatchLayout& dispatchLayout(ID trait) {
            auto [entry, inserted] = dispatchLayouts.try_emplace(trait);
            auto& layout = entry->second;
            if (!inserted) return layout;
            const auto& members = traits.at(*result.table[trait].declaration);
            const auto add = [&](DeclarationRef ref) {
                if (dispatchRestriction(ref).empty()) layout.slots.push_back(ref);
            };
            for (auto ref : members.fields) add(ref);
            layout.fields = layout.slots.size();
            for (const auto& [name, member] : members.names)
                if (member.kind == "method") {
                    const auto ref = *identityOf(member);
                    if (!runtimePacks(std::get<FunctionDecl>(syntaxOf(ref)).parameters)
                        && methodEnabled(ref, deferred, trait) != false) add(ref);
                }
            return layout;
        }

        inline std::size_t packedDispatchSlot(ID trait, DeclarationRef method, ID signature, const std::vector<std::size_t>& slots, SourceRange at) {
            auto& entries = packedDispatch[trait];
            const auto existing = std::ranges::find_if(entries, [&](const auto& entry) {
                return entry.method == method && entry.signature == signature && entry.parameterSlots == slots;
            });
            const auto index = static_cast<std::size_t>(existing - entries.begin());
            if (existing == entries.end()) entries.push_back({method, signature, slots, at});
            return dispatchLayout(trait).slots.size() + index;
        }

        // A runtime pack has a different native signature for each distribution.
        // Every implementation of this trait uses the same slot for that signature.
        inline void completePackedDispatch() {
            if (packedDispatch.empty()) return;
            for (auto& [key, table] : result.dispatchTables) {
                const auto [owner, trait] = key;
                const auto entries = packedDispatch.find(trait);
                if (!table.components.empty() || entries == packedDispatch.end() || failedDispatchTables.contains(key)) continue;
                const auto& layout = dispatchLayout(trait);
                const auto first = table.fields.size() + table.methods.size() - layout.slots.size();
                if (first == entries->second.size()) continue;
                const auto query = implementation(owner, trait, entries->second[first].at);
                if (query.failed) {
                    failedDispatchTables.insert(key);
                    continue;
                }
                const auto* impl = query.value;
                for (std::size_t i = first; i < entries->second.size(); ++i) {
                    const auto entry = entries->second[i];
                    const auto& fn = std::get<FunctionDecl>(syntaxOf(entry.method));
                    const auto signature = dispatchSignature(entry.signature, owner, fn.parameters.items.front().mutableReceiver);
                    const auto target = impl ? traitMethod(owner, *impl, entry.method, entry.at, {}, signature, entry.parameterSlots) : std::nullopt;
                    if (!target) {
                        failedDispatchTables.insert(key);
                        fail(entry.at, "type.trait-pointer-member", "The dispatch table could not instantiate this runtime parameter pack.");
                        break;
                    }
                    table.methods.push_back(*target);
                }
            }
        }

        inline std::optional<bool> dispatchTable(ID owner, ID trait, SourceRange at) {
            if (result.table[owner].form == TypeForm::TraitSelf) {
                if (validatingDefault()) return true;
                owner = runtimeType(owner);
                trait = runtimeType(trait);
            }
            const auto key = std::pair{owner, trait};
            if (result.dispatchTables.contains(key)) return true;
            const auto& shape = result.table[trait];
            if (shape.form == TypeForm::TraitCombination) {
                if (!result.table.traitPointee(trait)) return false;
                for (const auto part : shape.parts) {
                    const auto ready = dispatchTable(owner, part, at);
                    if (!ready || !*ready) return ready;
                }
                result.dispatchTables.emplace(key, DispatchTable{{}, {}, shape.parts});
                return true;
            }
            const auto query = implementation(owner, trait, at);
            if (query.failed) return {};
            const auto* impl = query.value;
            if (!impl) return false;
            const auto& layout = dispatchLayout(trait);
            DispatchTable table;
            for (std::size_t i = 0; i < layout.fields; ++i) {
                const auto& field = std::get<FieldRequirementDecl>(syntaxOf(layout.slots[i]));
                if (!field.name) return false;
                table.fields.emplace_back(interner.text(field.name->symbol));
            }
            for (std::size_t i = layout.fields; i < layout.slots.size(); ++i) {
                const auto method = traitMethod(owner, *impl, layout.slots[i], at);
                if (!method) return false;
                table.methods.push_back(*method);
            }
            result.dispatchTables.emplace(key, std::move(table));
            return true;
        }

        inline ID operatorSignaturePattern(DeclarationRef ref, ID owner, ID writtenOwner, std::optional<ID> trait, std::size_t receiver) {
            if (trait) {
                const auto& op = operatorDecl(ref);
                if (!op.operation.spelling) return deferred;
                const auto& members = traits.at(*result.table[*trait].declaration);
                const auto requirement = findOperator(members.operators, interner.text(*op.operation.spelling),
                    op.parameters.items.size(), receiver, deferred, owner, *trait);
                if (!requirement) return deferred;
                ref = *requirement;
                trait = traitPattern(owner, writtenOwner, *trait);
            }
            const auto& declaration = operatorDecl(ref);
            const auto parameters = declaration.comptimeParameters ? checker().methodPattern(ref) : std::nullopt;
            if (declaration.comptimeParameters && !parameters) return deferred;
            return traitSignature(ref, writtenOwner, trait, parameters ? parameters->parameters : std::vector<ID>{});
        }

        inline ID operatorOperandPattern(FileID file, ExprID self, ID owner, const OperatorMatch& match, std::size_t receiver) {
            if (!current) return deferred;
            const auto writtenOwner = checker().expressionPattern(file, self);
            if (dependentReceiverType(writtenOwner)) return writtenOwner;
            if (writtenOwner.index <= inferred.index || (writtenOwner == owner && concreteType(owner))) return deferred;
            const auto written = operatorSignaturePattern(*match.ref, owner, writtenOwner, match.trait, receiver);
            const auto& shape = result.table[written];
            return shape.parts.size() == 3 ? shape.parts[receiver ? 1 : 2] : deferred;
        }

        inline ID indexOperatorSignature(FileID file, ExprID id, OperatorMatch& match, ID owner, ExprID index,
                                         std::optional<ID> argument, bool slice = false) {
            const auto pattern = slice || argument ? deferred : operatorOperandPattern(file,
                std::get<IndexExpr>(ast(file).exprs[id.index].syntax).operand, owner, match, 0);
            ID sig;
            if (!checkingDefinitions || concreteType(owner) || result.table[owner].form == TypeForm::TraitSelf)
                sig = selectOperator(file, id, match, owner, 0, index, argument.value_or(deferred));
            else {
                const auto& op = operatorDecl(*match.ref);
                if (match.trait || op.condition || op.comptimeParameters || !op.result) return deferred;
                sig = specializeType(owner, memberSignature(*match.ref, *op.result, op.parameters, owner));
            }
            if (!slice && sig.index > inferred.index && result.table[sig].parts.size() == 3
                && checker().checkOperatorOperand(file, index, argument, result.table[sig].parts[2], ExpressionUse::Index, pattern) == error) return error;
            return sig;
        }
    };
} // namespace AOO::Frontend