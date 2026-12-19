#pragma once

#include "TargetLayouts.hpp"
#include "TypeCheckingContext.hpp"

namespace AOO::Frontend {
    // Declarations can depend on expressions and bodies. Resolve those on the
    // same checker, including when a speculative check runs on a copy.
    template<typename Derived>
    struct DeclarationChecker : TypeCheckingContext {
        using TypeCheckingContext::TypeCheckingContext;

    protected:
        inline Derived& checker() { return static_cast<Derived&>(*this); }

        inline std::optional<bool> exposureGuard(const Guard& guard, FunctionInstance* frame) {
            if (guard.head->type) return {};
            const auto file = guard.arm.file;
            const auto expr = guard.head->condition;
            const auto& syntax = ast(file).exprs[ungroup(file, expr).index].syntax;
            if (const auto* literal = std::get_if<LiteralExpr>(&syntax)) {
                const auto word = interner.text(literal->spelling);
                if (word == "true" || word == "false") return word == "true";
            }
            if (current != frame) return {};
            // Determining whether the guard is runtime-dependent can itself
            // need the guards of other address-taken bindings.
            checkEvaluation(ast(file).exprs[expr.index].source);
            constantCallers.push_back({current, currentID, &local});
            if (checker().runtimeInput(file, expr)) {
                constantCallers.pop_back();
                return {};
            }
            // Inspect a later guard in its lexical environment. Keep its temporary
            // expression records separate from those of the normal statement walk.
            FunctionInstance evaluation{ast(file).exprs[expr.index].source, {}, {}, {}, {}};
            if (frame) evaluation.owner = frame->owner;
            auto* caller = std::exchange(current, &evaluation);
            auto callerScope = std::exchange(local, {});
            constantCallers.back().bindings = &callerScope;
            const auto diagnostics = result.diagnostics.size();
            const auto actual = constantExpression(file, expr, fixedType(deferred));
            const auto known = actual == error ? std::nullopt : knownCondition(file, expr);
            guardDiagnostics.insert(guardDiagnostics.end(), result.diagnostics.begin() + diagnostics, result.diagnostics.end());
            result.diagnostics.resize(diagnostics);
            constantCallers.pop_back();
            local = std::move(callerScope);
            current = caller;
            return known;
        }

        inline bool addressExposed(Site site) {
            const auto found = exposures.find(site);
            if (found == exposures.end()) return false;
            if (!queryingExposure.insert(site).second) return true;
            const bool exposed = std::ranges::any_of(
                found->second,
                [&](SourceRange at) {
                    auto frame = environment(at).instance;
                    if (!frame && result.discarded(at)) return false;
                    std::optional<std::size_t> runtimeTail;
                    for (const auto& guard : guards[at.file]) {
                        if (at.begin < guard.arm.begin || at.end > guard.arm.end) continue;
                        if (frame) {
                            const auto it = frame->checkedBranches.find({guard.arm.begin, guard.arm.end});
                            if (it != frame->checkedBranches.end() && !it->second) return false;
                        }
                        const auto known = runtimeTail == guard.statement.begin ? std::nullopt : exposureGuard(guard, frame);
                        if (known && *known != guard.yes) return false;
                        runtimeTail = !known && !guard.yes ? std::optional{guard.arm.begin} : std::nullopt;
                    }
                    return true;
                }
            );
            queryingExposure.erase(site);
            return exposed;
        }

        inline bool valueParameterType(ID id, std::set<ID>& visiting) {
            const auto& shape = result.table[result.table.valueType(id)];
            if (shape.form == TypeForm::Primitive) return TypeTable::width(shape.name) || shape.name == "bool" || shape.name == "void";
            if (shape.form == TypeForm::Pointer) return result.table.pointedTrait(id) == deferred;
            if (shape.form == TypeForm::Closure) return shape.captures.empty();
            if (shape.form == TypeForm::Nullable || shape.form == TypeForm::Array || shape.form == TypeForm::Range || shape.form == TypeForm::InclusiveRange)
                return valueParameterType(shape.parts.front(), visiting);
            const auto* m = membersOf(id);
            if (!m || !m->completeBody || !m->destructors.empty()) return false;
            for (auto parent : visiting)
                if (result.table[parent].declaration == shape.declaration && !hasTypeArgument(parent, id)) return false;
            if (!visiting.insert(id).second) return false;
            bool valid = !m->enumeration || result.table[enumTag(*m)].name != "void";
            for (auto ref : m->fields) valid &= valueParameterType(specializeType(id, declarationType(ref)), visiting);
            if (m->enumeration) for (const auto& [name, target] : m->names) {
                const auto* ref = identityOf(target);
                if (ref && target.kind == "variant" && variantItem(*ref).payload)
                    valid &= valueParameterType(specializeType(id, type(ref->file, *variantItem(*ref).payload)), visiting);
            }
            visiting.erase(id);
            return valid;
        }

        inline bool valueParameterType(ID id) {
            std::set<ID> visiting;
            return result.table[id].name != "void" && valueParameterType(id, visiting);
        }

        inline void collectParameters(Site owner, const ComptimeParameterList& list, std::map<Site, GenericFunction>& into) {
            if (!visitedParameterLists.insert(owner).second) return;
            auto generic = parameterPattern(owner, list);
            if (!generic) return;
            into.emplace(owner, std::move(*generic));
        }

        inline std::optional<GenericFunction> parameterPattern(Site owner, const ComptimeParameterList& list, std::map<Site, ID>* bindings = nullptr) {
            GenericFunction generic;
            // Each constraint sees all parameters declared before it.
            const auto append = [&](const SpelledName& name, SemanticType shape) {
                const auto id = result.table.intern(std::move(shape));
                generic.parameters.push_back(id);
                const Site site{name.at.source.file, name.at.source.begin};
                global.bindings.emplace(site, id);
                if (bindings) bindings->emplace(site, id);
                if (list.items[generic.parameters.size() - 1].pack) packParameters.insert(id);
            };
            for (const auto& param : list.items) {
                if (!param.name) return {};
                SemanticType shape{TypeForm::Parameter, std::string(interner.text(param.name->symbol)), {}, {}, owner};
                if (param.constraint) {
                    const auto t = type(owner.first, *param.constraint);
                    if (t.index <= inferred.index) return {};
                    const auto& kind = result.table[t];
                    if (kind.form == TypeForm::Trait || kind.form == TypeForm::TraitCombination || traitKindParameters.contains(t)) {
                        append(*param.name, std::move(shape));
                        continue;
                    }
                    if (kind.form == TypeForm::Slice || kind.form == TypeForm::Function || kind.form == TypeForm::Iterator) {
                        fail(param.at.source, "type.comptime-parameter", "This type cannot be used for a compile-time value parameter.");
                        return {};
                    }
                    if (concreteType(t) && !valueParameterType(t)) {
                        if (
                            kind.form == TypeForm::Nominal
                            || kind.form == TypeForm::Array
                            || kind.form == TypeForm::Closure
                            || kind.form == TypeForm::Nullable
                            || kind.form == TypeForm::Primitive
                        )
                            fail(param.at.source, "type.comptime-parameter", "This type cannot be used for a compile-time value parameter.");
                        return {};
                    }
                    shape.form = TypeForm::ValueParameter;
                    shape.parts.push_back(t);
                }
                else if (!param.category) return {};
                append(*param.name, std::move(shape));
                if (param.category && interner.text(*param.category) == "trait") traitKindParameters.insert(generic.parameters.back());
            }
            return generic;
        }

        inline ID specializeMember(ID value, std::optional<ID> owner, std::optional<ID> trait) {
            if (owner) {
                const auto arguments = implementationArguments.find(result.table.valueType(*owner));
                if (arguments != implementationArguments.end()) {
                    if (const auto binding = arguments->second.find(value); binding != arguments->second.end())
                        value = binding->second;
                }
                value = specializeType(*owner, value);
            }
            if (trait && !result.table[*trait].parts.empty())
                value = substitute(traitParameters.at(*result.table[*trait].declaration), value, result.table[*trait].parts);
            return value;
        }

        inline ID specializeBinding(ID value, SourceRange at) {
            if (!current || !current->contains(at)) return value;
            return specializeMember(value, current->owner, current->trait);
        }

        inline ID packBinding(const NameUse* use, bool whole = false) {
            if (!use || use->target.kind != "pack" || !use->target.binding) return deferred;
            const auto at = *use->target.binding;
            const auto& bindings = lexicalBindings(*use);
            const auto found = bindings.find({at.file, at.begin});
            if (found == bindings.end()) return deferred;
            const auto value = specializeBinding(found->second, use->range);
            if (!whole && result.table[value].form == TypeForm::Pack)
                if (const auto selected = selectedPackElement(*use); selected && *selected < result.table[value].parts.size())
                    return result.table[value].parts[*selected];
            return value;
        }

        inline const NameIndex::TypeMembers* expandedFieldPack(FileID file, const NameUse& name) {
            const auto fields = [&](const auto* path) -> const NameIndex::TypeMembers* {
                if (!path) return nullptr;
                const auto subject = reflectionBase(file, path->base);
                if (!subject) return nullptr;
                const auto owner = reflectionType(file, *subject);
                if (!concreteType(owner)) return nullptr;
                const auto* members = membersOf(owner);
                if (members && !members->enumeration) return members;
                fail(name.range, "type.fields-reflection", "The `fields` item requires a compound type.");
                return nullptr;
            };
            if (const auto* expr = std::get_if<ExprID>(&name.node))
                return fields(std::get_if<PathExpr>(&ast(file).exprs[expr->index].syntax));
            if (const auto* type = std::get_if<TypeID>(&name.node))
                return fields(std::get_if<PathType>(&ast(file).types[type->index].syntax));
            return nullptr;
        }

        inline std::optional<std::vector<ExpansionFrame>> expand(SourceRange at) {
            const auto& bindings = names.at(at.file);
            const auto participating = bindings.expansionUses.find(at.begin);
            if (participating == bindings.expansionUses.end()) {
                fail(at, "type.pack-expansion", "This expansion must select at least one pack element.");
                return {};
            }
            const auto outer = expansionContext();
            std::optional<std::size_t> length;
            std::set<SourceRange> counted;
            for (const auto i : participating->second) {
                const auto& name = bindings.uses[i];
                if (!counted.insert(name.target.binding.value_or(name.range)).second) continue;
                std::size_t size = 0;
                if (name.target.kind == "reflection-pack") {
                    const auto* members = expandedFieldPack(at.file, name);
                    if (!members) return {};
                    size = members->fields.size();
                } else {
                    const auto pack = packBinding(&name, true);
                    if (result.table[pack].form != TypeForm::Pack) return {};
                    size = result.table[pack].parts.size();
                }
                if (length && *length != size) {
                    const auto site = current && current->callSite ? *current->callSite : at;
                    fail(site, "type.pack-length", "Packs in a synchronized expansion must have the same length.", {},
                        site == at ? std::vector<DiagnosticRelated>{} : std::vector<DiagnosticRelated>{{at, "Synchronized expansion"}});
                    return {};
                }
                length = size;
            }
            if (!length) return {};
            if (outer.path.size() >= maxInstantiationDepth) throw InstantiationLimit{depthDiagnostic(at)};
            if (*length > InstantiationLimits::count || expandedInstances > InstantiationLimits::count - *length)
                throw InstantiationLimit{{"type.instantiation-count", "Pack expansion exceeds 65,536 instantiated items.", at}};
            expandedInstances += *length;
            std::vector<ExpansionFrame> frames;
            if (*length == 0 && !checkingDefinitions) {
                if (current && current->contains(at)) current->emptyExpansions.insert(at.begin);
                else result.files.at(at.file).emptyExpansions.insert(at.begin);
            }
            frames.reserve(*length);
            for (std::size_t i = 0; i < *length; ++i)
                frames.emplace_back(outer).path.emplace_back(at.begin, i);
            return frames;
        }

        inline ID packLength(FileID file, TypeOrExpr base, const PathSegment& segment, TypedExpression* checked) {
            const auto* name = operandName(file, base);
            if (!name || name->target.kind != "pack" || name->expansion || !segment.name) return deferred;
            if (interner.text(segment.name->symbol) != "len")
                return fail(segment.name->at.source, "type.pack-item", "A parameter pack only has the item `len`.");
            const auto pack = packBinding(name, true);
            if (result.table[pack].form != TypeForm::Pack) return deferred;
            const auto usize = result.table.primitive("usize");
            if (checked) {
                checked->builtin = "pack-length";
                // Definition signatures omit runtime pack elements. Their size
                // is unresolved even though the placeholder has no elements.
                const Site binding{name->target.binding->file, name->target.binding->begin};
                if (!checkingDefinitions || !runtimePackBindings.contains(binding))
                    checked->constantBits = result.table[pack].parts.size();
            }
            return usize;
        }

        inline ID packElementPattern(FileID file, ID pack, ExprID bound) {
            const auto array = arrayType(file, pack, bound);
            if (array.index <= inferred.index) return array;
            auto shape = result.table[array];
            shape.form = TypeForm::PackElement;
            shape.packIndexSource = ast(file).exprs[bound.index].source;
            return result.table.intern(std::move(shape));
        }

        inline std::optional<std::size_t> packIndex(FileID file, const IndexExpr& index, ID pack) {
            const auto at = ast(file).exprs[index.index.index].source;
            const auto usize = result.table.primitive("usize");
            const auto value = constantExpression(file, index.index, fixedType(usize));
            if (value == error) return {};
            const auto bits = record(file, index.index).constantBits;
            if (index.slice || !bits || !result.table[value].name.starts_with('u')) {
                fail(at, "type.pack-index", "A parameter pack index must be an unsigned compile-time value.");
                return {};
            }
            if (*bits >= result.table[pack].parts.size()) {
                fail(at, "type.pack-index", "The index is outside this parameter pack.");
                return {};
            }
            return static_cast<std::size_t>(*bits);
        }

        inline ID valueBinding(const NameUse* use) {
            if (use && use->target.kind == "pack") {
                const auto value = packBinding(use);
                return result.table[value].form == TypeForm::ValueArgument ? value : deferred;
            }
            if (!use || (use->target.kind != "comptime-parameter" && use->target.kind != "loop-variable") || !use->target.binding) return deferred;
            const auto at = *use->target.binding;
            const auto& bindings = lexicalBindings(*use);
            auto it = bindings.find({at.file, at.begin});
            if (it == bindings.end()) return deferred;
            const auto value = specializeBinding(it->second, use->range);
            const auto form = result.table[value].form;
            return form == TypeForm::ValueParameter || form == TypeForm::ValueExpression || form == TypeForm::ValueArgument ? value : deferred;
        }

        inline ID constantExpression(FileID file, ExprID expr, Expected expected, bool exact = false) {
            const auto saved = std::exchange(needConstant, true);
            const auto actual = checker().expression(file, expr, expected, exact);
            needConstant = saved;
            return actual;
        }

        inline ID comptimeArgument(
            FileID file,
            TypeOrExpr operand,
            const GenericFunction& generic,
            const std::vector<ID>& arguments,
            std::size_t slot,
            std::optional<ID> owner,
            std::optional<ID> trait,
            bool expanded = false
        ) {
            const auto& pattern = result.table[generic.parameters[slot]];
            const auto* expr = std::get_if<ExprID>(&operand);
            const auto at = expr ? ast(file).exprs[expr->index].source : ast(file).types[std::get<TypeID>(operand).index].source;
            if (pattern.form != TypeForm::ValueParameter) {
                const auto type = traitKindParameters.contains(generic.parameters[slot]) ? traitOperand(file, operand) : typeArgument(file, operand);
                if (expanded && !checkingDefinitions && type.index > inferred.index)
                    if (auto* frame = activeExpansion(at)) frame->comptimeTypes.insert_or_assign(at.begin, type);
                return type;
            }
            const auto want = specializeMember(substitute(generic, pattern.parts.front(), arguments), owner, trait);
            if (want != pattern.parts.front() && concreteType(want) && !valueParameterType(want))
                return fail(at, "type.comptime-parameter", "This type cannot be used for a compile-time value parameter.");
            if (want == error || want == deferred) return want;
            if (!expr) return fail(at, "type.comptime-value", "Supply a compile-time value here.");
            const auto actual = constantExpression(file, *expr, {want, pattern.parts.front()}, true);
            if (actual == error) return error;
            if (const auto value = knownValue(file, *expr, want); value != deferred) return value;
            const auto binding = valueBinding(use(file, ungroup(file, *expr)));
            if (binding != deferred && result.table[binding].parts.front() == want) return binding;
            if (validatingDefault() && checker().pendingConstant(file, *expr)) return deferred;
            // Preserve dependent arguments of type applications in the signature.
            // A bare deferred ID would discard the entire callable pattern.
            if (typeValueParameter(generic.parameters[slot])) {
                if (auto expression = dependentExpression(file, *expr)) {
                    SemanticType value{TypeForm::ValueExpression, {}, {want}};
                    value.dependentExpression = std::move(expression);
                    return result.table.intern(std::move(value));
                }
            }
            return fail(ast(file).exprs[expr->index].source, "type.comptime-value", "The argument must be known at compile time.");
        }

        inline ID defaultArgument(const ComptimeParameterList& list, const GenericFunction& generic, const std::vector<ID>& arguments, std::size_t slot, std::optional<ID> owner = {}, std::optional<ID> trait = {}, ValueSpelling* spelling = nullptr) {
            const auto offset = arguments.size() - list.items.size();
            const auto& parameter = list.items[slot - offset];
            if (parameter.defaults.empty()) return parameter.pack ? result.table.pack({}) : deferred;
            const auto at = parameter.at.source;
            if (!evaluatingDefaults.emplace(at.file, at.begin).second)
                return fail(at, "type.declaration-cycle", "This compile-time argument depends on its own default.");
            checkEvaluation(at);
            FunctionInstance evaluation{parameter.at.source, {}, {}, {}, {}};
            evaluation.owner = owner;
            evaluation.trait = trait;
            auto* caller = std::exchange(current, &evaluation);
            auto callerScope = std::exchange(local, {});
            constantCallers.push_back({caller, currentID, &callerScope});
            for (std::size_t i = offset; i < slot; ++i) {
                const auto name = list.items[i - offset].name->at.source;
                local.bindings.emplace(Site{name.file, name.begin}, arguments[i]);
            }
            ID value = deferred;
            if (!parameter.pack) {
                value = comptimeArgument(at.file, parameter.defaults.front(), generic, arguments, slot, owner, trait);
                if (spelling) *spelling = literalSpelling(at.file, parameter.defaults.front());
            }
            else {
                std::vector<ID> elements;
                for (const auto& operand : parameter.defaults) {
                    value = comptimeArgument(at.file, operand, generic, arguments, slot, owner, trait);
                    if (value.index <= inferred.index) break;
                    elements.push_back(value);
                    if (spelling) spelling->elements.push_back(literalSpelling(at.file, operand));
                }
                if (elements.size() == parameter.defaults.size()) value = result.table.pack(std::move(elements));
            }
            local = std::move(callerScope);
            current = caller;
            constantCallers.pop_back();
            evaluatingDefaults.erase({at.file, at.begin});
            return value;
        }

        inline void collectGeneric(FileID file, DeclID id) {
            const auto& syntax = ast(file).decls[id.index].syntax;
            if (const auto* exported = std::get_if<ExportDecl>(&syntax)) {
                collectGeneric(file, exported->declaration);
                return;
            }
            if (const auto* visibility = std::get_if<TopLevelVisibilityDecl>(&syntax)) {
                collectGeneric(file, visibility->declaration);
                return;
            }
            const auto* fn = std::get_if<FunctionDecl>(&syntax);
            if (!fn || !fn->name) return;
            if (fn->comptimeParameters) collectParameters({file, id.index}, *fn->comptimeParameters, generics);
            else if (runtimePacks(fn->parameters)) generics.try_emplace(Site{file, id.index});
        }

        inline void checkInstance(std::size_t instanceID) {
            if (result.forwarding.contains(instanceID)) return;
            auto& instance = result.instances[instanceID];
            const auto& declaration = ast(instance.source.file).decls[instance.declaration.index].syntax;
            if (std::holds_alternative<VariableDecl>(declaration) || std::holds_alternative<FieldDecl>(declaration)) return;
            if (const auto use = instanceUses.find(instanceID); use != instanceUses.end()) instance.callSite = use->second;
            else if (instance.owner) {
                if (const auto use = instantiationSites.find(*instance.owner); use != instantiationSites.end()) instance.callSite = use->second;
            }
            current = &instance;
            currentID = instanceID;
            const auto file = instance.source.file;
            const auto firstDiagnostic = result.diagnostics.size();
            if (instance.defaultMethod) {
                const std::vector<ID> arguments(instance.arguments.begin() + 2, instance.arguments.end());
                defaultBody({file, instance.declaration}, arguments);
                specializeDefault(instance);
            }
            else if (instance.owner) {
                if (std::holds_alternative<FunctionDecl>(declaration) || std::holds_alternative<OperatorDecl>(declaration)) {
                    const auto& params = methodParameters({file, instance.declaration});
                    if (params) {
                        const auto offset = instance.arguments.size() - params->items.size();
                        for (std::size_t i = 0; i < params->items.size(); ++i) bind(params->items[i].name, fixedType(instance.arguments[offset + i]));
                    }
                }
                if (const auto* fn = std::get_if<FunctionDecl>(&declaration)) {
                    checker().functionBody(file, *fn, instance.signature);
                }
                else if (const auto* op = std::get_if<OperatorDecl>(&declaration)) {
                    const auto& parts = result.table[instance.signature].parts;
                    if (!parts.empty()) {
                        if (op->operation.spelling && interner.text(*op->operation.spelling) == "if" && parts.front() != result.table.primitive("bool"))
                            fail(op->operation.at.source, "type.condition-result", "`op if` must return `bool`.");
                        if (op->comptimeParameters || op->condition) validateIndex({file, instance.declaration}, *instance.owner, instance.signature);
                        if (op->body) checker().callableBody(file, *op, parts);
                    }
                }
                else {
                    const auto& d = std::get<DestructorDecl>(declaration);
                    bind(d.receiver, bindingType({*instance.owner, ownerPattern(*instance.owner)}, d.mutableReceiver));
                    const auto saved = std::exchange(returnType, result.table.primitive("void"));
                    checker().statement(file, d.body, returnType);
                    returnType = saved;
                }
            }
            else {
                const auto& fn = std::get<FunctionDecl>(declaration);
                if (fn.comptimeParameters)
                    for (std::size_t i = 0; i < fn.comptimeParameters->items.size(); ++i)
                        bind(fn.comptimeParameters->items[i].name, fixedType(instance.arguments[i]));
                checker().functionBody(file, fn, instance.signature);
            }
            if (result.diagnostics.size() > firstDiagnostic) annotateInstanceDiagnostics(instanceID, firstDiagnostic);
            current = nullptr;
            local = {};
        }

        // Check editor definitions in a private copy of the checker. The
        // parameters remain symbolic, and neither its diagnostics nor the
        // additional instances become part of the executable program.
        inline void checkDefinitions(GenericDefinitions& definitions) try {
            checkingDefinitions = true;
            for (auto& [file, types] : result.files) types.aliasApplications.clear();
            result.checkedBranches.clear();
            for (const auto& [file, input] : index.files) {
                for (std::size_t i = 0; i < input->ast.decls.size(); ++i) {
                    const auto& node = input->ast.decls[i];
                    const auto* fn = std::get_if<FunctionDecl>(&node.syntax);
                    const auto* op = std::get_if<OperatorDecl>(&node.syntax);
                    if ((!fn || !fn->name || !fn->body) && (!op || !op->result || !op->body)) continue;
                    const auto& params = fn ? fn->comptimeParameters : op->comptimeParameters;
                    const auto enclosing = owners.find({file, i});
                    std::optional<ID> owner;
                    if (enclosing != owners.end()) {
                        const auto site = enclosing->second;
                        const auto args = typeParameters.find(site);
                        if (args != typeParameters.end()) {
                            const auto& declaration = ast(site.first).decls[site.second].syntax;
                            const auto* record = std::get_if<TypeDecl>(&declaration);
                            const auto& name = record ? record->name : std::get<EnumDecl>(declaration).name;
                            if (!name) continue;
                            auto pattern = result.table[nominal({site.first, DeclID{site.second}}, *name)];
                            pattern.parts = args->second.parameters;
                            owner = result.table.intern(std::move(pattern));
                        }
                        else if (params) owner = ownerType(file, DeclID{i});
                        else continue;
                    }
                    else if (!params) continue;

                    std::vector<ID> arguments = owner ? result.table[*owner].parts : std::vector<ID>{};
                    if (params) {
                        const auto ownArguments = generics.find({file, i});
                        if (ownArguments != generics.end()) arguments.append_range(ownArguments->second.parameters);
                        else if (op) {
                            const auto pattern = methodPattern({file, DeclID{i}});
                            if (!pattern) continue;
                            arguments.append_range(pattern->parameters);
                        }
                        else continue;
                    }
                    const auto slot = result.instances.size();
                    auto& frame = result.instances.emplace_back(FunctionInstance{node.source, DeclID{i}, std::move(arguments), {}, {}});
                    frame.owner = owner;

                    try {
                        current = &frame;
                        currentID = slot;
                        frame.signature = signature(file, fn ? fn->result : *op->result, fn ? fn->parameters : op->parameters,
                            TypeForm::Closure, owner.value_or(deferred));
                        if (frame.signature.index > inferred.index) {
                            checkInstance(slot);
                            definitions.bodies.push_back(slot);
                        }
                        current = nullptr;
                        local = {};
                    } catch (const InstantiationLimit&) {
                        // A speculative check must not stop ordinary editor analysis.
                        definitions.types = std::move(result);
                        return;
                    }
                }
            }
            for (std::size_t i = 0; i < result.table.entries.size(); ++i) {
                const ID id{i};
                duplication(id);
                const auto* members = membersOf(id);
                if (!members || result.table[id].parts.empty()) continue;
                if (members->enumeration && concreteType(id) && !result.enums.contains(id))
                    for (auto ref : members->blocks) checkEnum(ref, std::get<EnumDecl>(ast(ref.file).decls[ref.declaration.index].syntax), id);
            }
            definitions.types = std::move(result);
        } catch (const InstantiationLimit&) {
            definitions.bodies.clear();
        }

        inline ID nominal(DeclarationRef ref, const SpelledName& name) {
            if (
                auto record = index.cImports.recordIdentity.find({ref.file, ref.declaration.index});
                record != index.cImports.recordIdentity.end()
                && record->second != ref
            ) return declarationType(record->second);
            const auto module = index.graph.files.at(ref.file).module;
            ref = index.graph.blockOwner(ref);
            std::string spelling(interner.text(name.symbol));
            auto ancestor = module;
            while (index.graph.modules[ancestor.index].parent) {
                const auto& part = index.graph.modules[ancestor.index];
                spelling = std::string(interner.text(*part.name)) + ":" + spelling;
                ancestor = *part.parent;
            }
            return result.table.intern({TypeForm::Nominal, std::move(spelling), {}, {}, Site{ref.file, ref.declaration.index}});
        }

        inline ID signature(FileID file, TypeID returns, const Parameters& params, TypeForm form, ID receiverType = deferred,
            SignatureSource source = SignatureSource::Declaration) {
            if (receiverType != deferred) for (const auto& p : params.items)
                    if (p.receiver) bind(p.name, bindingType({receiverType, ownerPattern(receiverType)}, p.mutableReceiver));
            SemanticType shape{form, {}, {type(file, returns)}};
            if (source != SignatureSource::Lambda && requireWrittenCallableType(file, returns, shape.parts.front(), true) == error) return error;
            const bool writtenType = source == SignatureSource::WrittenType;
            if (valueTypeAt(shape.parts.front(), ast(file).types[returns.index].source) == error) return error;
            if (result.table.inferredArray(shape.parts.front())) return fail(ast(file).types[returns.index].source, "type.array-length", "A return type needs a fixed array length.");
            for (const auto& param : params.items) {
                if (!param.type && !param.receiver) return deferred;
                const auto pack = std::exchange(readingPackPattern, param.pack);
                const auto parameter = param.receiver ? receiverType : type(file, *param.type);
                readingPackPattern = pack;
                if (param.receiver && parameter == deferred) return deferred;
                if (param.type && requireWrittenCallableType(file, *param.type, parameter, false) == error) return error;
                if (result.table.inferredArray(parameter)) return fail(param.at.source, "type.array-length", "A runtime parameter needs a fixed array length.");
                if (!param.receiver && valueTypeAt(parameter, param.at.source) == error) return error;
                const bool mut = writtenType && param.type ? callableMutableType(file, *param.type) : mutableParameter(file, param);
                if (writtenType && param.transfer && mut)
                    return fail(param.at.source, "type.callable-transfer-mutability", "A transfer parameter type cannot have a top-level !.");
                shape.parts.push_back(bindingType(parameter, !param.transfer && mut));
                shape.transfers.push_back(param.transfer);
            }
            return callableType(std::move(shape));
        }

        inline ID ownerType(FileID file, DeclID id) {
            if (const auto impl = implementationOwners.find({file, id.index}); impl != implementationOwners.end()) return impl->second;
            const auto it = owners.find({file, id.index});
            return it == owners.end() ? deferred : declarationType({it->second.first, DeclID{it->second.second}});
        }

        inline ID substitute(const GenericFunction& generic, ID pattern, const std::vector<ID>& arguments, const TypeExpansion* expansion = nullptr) {
            auto& table = result.table;
            const auto& parameters = generic.parameters;
            const auto found = std::ranges::find(parameters, pattern);
            if (found != parameters.end()) return arguments[found - parameters.begin()];
            const auto& original = table[pattern];
            // The identity of self is bound as a whole. Unknown arguments of
            // its trait do not make the receiver itself an unknown value.
            if (original.form == TypeForm::TraitSelf || (original.parts.empty() && original.captures.empty())) return pattern;
            auto shape = original;
            if (shape.lengthParameter) {
                const auto bound = substitute(generic, *shape.lengthParameter, arguments, expansion);
                if (bound == TypeTable::deferred || bound == TypeTable::error) return bound;
                if (table[bound].bits) {
                    shape.length = table[bound].bits;
                    shape.lengthParameter.reset();
                }
                else shape.lengthParameter = bound;
            }
            if (shape.dependentExpression) {
                bool concrete = true;
                for (auto& [site, argument] : shape.dependentExpression->bindings) {
                    argument = substitute(generic, argument, arguments, expansion);
                    if (argument.index <= inferred.index) return argument;
                    concrete &= concreteType(argument);
                }
                if (shape.form == TypeForm::ValueExpression) {
                    auto& want = shape.parts.front();
                    want = substitute(generic, want, arguments, expansion);
                    if (want.index <= inferred.index) return want;
                    if (concrete && concreteType(want)) return evaluateDependent(*shape.dependentExpression, want);
                    return shape == original ? pattern : table.intern(std::move(shape));
                }
                if (concrete) {
                    const auto bound = evaluateDependent(*shape.dependentExpression);
                    if (bound.index <= inferred.index) return bound;
                    shape.length = table[bound].bits;
                    shape.dependentExpression.reset();
                }
            }
            const bool callable = shape.form == TypeForm::Closure || shape.form == TypeForm::Function;
            for (std::size_t i = 0; i < shape.parts.size(); ++i) {
                auto& part = shape.parts[i];
                part = substitute(generic, part, arguments, expansion);
                if (part == TypeTable::deferred || part == TypeTable::error) return part;
                // The signature already records which parameters were declared mutable.
                if (callable && i != 0 && table[original.parts[i]].form != TypeForm::Mutable) part = table.valueType(part);
            }
            for (std::size_t i = 0; i < shape.captures.size(); ++i) {
                auto& capture = shape.captures[i];
                capture = substitute(generic, capture, arguments, expansion);
                if (capture == TypeTable::deferred || capture == TypeTable::error) return capture;
                if (table[original.captures[i]].form != TypeForm::Mutable) capture = table.valueType(capture);
            }
            if (shape.form == TypeForm::PackElement && table[shape.parts.front()].form == TypeForm::Pack && shape.length) {
                const auto& elements = table[shape.parts.front()].parts;
                if (*shape.length < elements.size()) return elements[*shape.length];
                return fail(*shape.packIndexSource, "type.pack-index", "The index is outside this parameter pack.");
            }
            if (shape == original) return pattern;
            if (shape.form == TypeForm::Nominal && shape.declaration) {
                if (expansion) return instantiateComponent(std::move(shape), *expansion);
                const auto [file, decl] = *shape.declaration;
                const auto at = instantiationSites.find(pattern);
                return internType(std::move(shape), at == instantiationSites.end() ? ast(file).decls[decl].source : at->second);
            }
            return table.intern(std::move(shape));
        }

        inline ID specializeType(ID owner, ID pattern, std::optional<SourceRange> site = {}) {
            const auto& shape = result.table[owner];
            if (shape.parts.empty() || !shape.declaration || !typeParameters.contains(*shape.declaration)) return pattern;
            const auto& generic = typeParameters.at(*shape.declaration);
            if (!site) return substitute(generic, pattern, shape.parts);
            const TypeExpansion expansion{owner, *site};
            return substitute(generic, pattern, shape.parts, &expansion);
        }

        inline Expected memberTypes(Expected owner, ID declared) {
            return {specializeType(owner.type, declared), specializeType(owner.pattern, declared)};
        }

        inline ID callablePattern(FileID file, TypeID output, const Parameters& parameters, ID actual) {
            auto shape = result.table[actual];
            if (shape.parts.size() != parameters.items.size() + 1) return deferred;
            shape.parts.front() = writtenPattern(file, output, shape.parts.front());
            for (std::size_t i = 0; i < parameters.items.size(); ++i) {
                const auto& p = parameters.items[i];
                if (p.type) shape.parts[i + 1] = writtenPattern(file, *p.type, shape.parts[i + 1]);
            }
            return result.table.intern(std::move(shape));
        }

        inline ID writtenPattern(FileID file, TypeOrExpr operand, ID actual) {
            if (!current || actual.index <= inferred.index) return actual;
            const NameUse* entry = nullptr;
            const ComptimeArgumentList* args = nullptr;
            std::optional<TypeOrExpr> element;
            if (const auto* id = std::get_if<TypeID>(&operand)) {
                const auto& node = ast(file).types[id->index];
                if (const auto it = global.syntaxTypes.find({file, id->index}); it != global.syntaxTypes.end() && it->second.index > inferred.index)
                    return it->second;
                if (const auto* group = std::get_if<GroupType>(&node.syntax)) return writtenPattern(file, group->type, actual);
                if (const auto* fn = std::get_if<FunctionType>(&node.syntax)) return callablePattern(file, fn->result, fn->parameters, actual);
                if (const auto* fn = std::get_if<ClosureType>(&node.syntax)) {
                    auto shape = result.table[callablePattern(file, fn->result, fn->parameters, actual)];
                    for (std::size_t i = 0; i < fn->captures.size() && i < shape.captures.size(); ++i)
                        shape.captures[i] = writtenPattern(file, fn->captures[i], shape.captures[i]);
                    return result.table.intern(std::move(shape));
                }
                if (const auto* iter = std::get_if<IteratorType>(&node.syntax); iter && result.table[actual].parts.size() == 2) {
                    auto shape = result.table[actual];
                    shape.parts.front() = writtenPattern(file, iter->yielded, shape.parts.front());
                    shape.parts.back() = writtenPattern(file, iter->returned, shape.parts.back());
                    return result.table.intern(std::move(shape));
                }
                if (const auto* range = std::get_if<RangeType>(&node.syntax)) element = range->first;
                if (const auto* q = std::get_if<QualifierType>(&node.syntax)) {
                    // A transfer parameter's binding mutability isn't part of its signature.
                    if (interner.text(q->qualifier) == "!" && result.table[actual].form != TypeForm::Mutable) {
                        const auto base = writtenPattern(file, q->type, actual);
                        // Substituting void erases a mutable qualifier that is
                        // still significant in the type pattern.
                        return result.table[actual].name == "void" ? result.table.wrap(TypeForm::Mutable, base) : base;
                    }
                    element = q->type;
                }
                if (const auto* array = std::get_if<ArrayType>(&node.syntax); array && result.table[actual].form == TypeForm::Array) {
                    auto shape = result.table[actual];
                    const auto item = writtenPattern(file, array->element, shape.parts.front());
                    if (array->length && dependsOnParameter(ast(file).exprs[array->length->index].source))
                        return arrayType(file, item, *array->length, true);
                    shape.parts.front() = item;
                    return result.table.intern(std::move(shape));
                }
                if (const auto* s = std::get_if<SliceType>(&node.syntax)) element = s->element;
                if (const auto* n = std::get_if<NamedType>(&node.syntax); n && n->arguments) args = &*n->arguments;
                if (const auto* p = std::get_if<PathType>(&node.syntax); p && p->segment.arguments) args = &*p->segment.arguments;
                if (const auto* of = std::get_if<TypeOf>(&node.syntax)) return expressionPattern(file, of->expression);
                entry = use(file, *id);
            }
            else {
                const auto expr = ungroup(file, std::get<ExprID>(operand));
                const auto& syntax = ast(file).exprs[expr.index].syntax;
                if (const auto* wrap = std::get_if<TypeOperandExpr>(&syntax)) return writtenPattern(file, wrap->type, actual);
                if (const auto* q = std::get_if<PostfixExpr>(&syntax)) {
                    if (interner.text(q->operation) == "!" && result.table[actual].form != TypeForm::Mutable) return writtenPattern(file, q->operand, actual);
                    element = q->operand;
                }
                if (const auto* a = std::get_if<IndexExpr>(&syntax)) element = a->operand;
                if (const auto* fn = std::get_if<CallExpr>(&syntax); fn && result.table[actual].form == TypeForm::Function) {
                    auto shape = result.table[actual];
                    if (shape.parts.size() != fn->arguments.items.size() + 1) return deferred;
                    shape.parts.front() = writtenPattern(file, fn->callee, shape.parts.front());
                    for (std::size_t i = 0; i < fn->arguments.items.size(); ++i) {
                        const auto& arg = fn->arguments.items[i];
                        if (!arg.value) continue;
                        auto value = *arg.value;
                        if (const auto* pre = std::get_if<PrefixExpr>(&ast(file).exprs[value.index].syntax); pre && interner.text(pre->operation) == "~")
                            value = pre->operand;
                        shape.parts[i + 1] = writtenPattern(file, value, shape.parts[i + 1]);
                    }
                    return result.table.intern(std::move(shape));
                }
                args = typeArguments(file, expr);
                entry = use(file, expr);
            }
            if (element && !result.table[actual].parts.empty()) {
                auto shape = result.table[actual];
                shape.parts.front() = writtenPattern(file, *element, shape.parts.front());
                return result.table.intern(std::move(shape));
            }
            if (args) {
                const auto found = local.applicationPatterns.find(patternSite(file, args->at.source.begin));
                if (found != local.applicationPatterns.end()) return found->second;
            }
            return bindingPattern(entry, actual);
        }

        inline ID expressionPattern(FileID file, ExprID id) {
            id = ungroup(file, id);
            const auto& checked = record(file, id);
            const auto actual = checked.type;
            if (!current || actual.index <= inferred.index) return actual;
            if (const auto it = local.expressionPatterns.find(patternSite(file, id.index)); it != local.expressionPatterns.end()) return it->second;
            const auto& syntax = ast(file).exprs[id.index].syntax;
            if (const auto* member = std::get_if<MemberExpr>(&syntax)) {
                const auto receiver = checked.traitReceiver.value_or(member->operand);
                auto owner = expressionPattern(file, receiver);
                auto concrete = record(file, receiver).type;
                if (member->dereference) {
                    owner = elementPattern(owner);
                    concrete = elementPattern(concrete);
                }
                if (result.table[owner].form != result.table[concrete].form
                    || result.table[owner].declaration != result.table[concrete].declaration) return deferred;
                if (checked.target && checked.receiver.empty()) {
                    if (const auto* field = std::get_if<FieldDecl>(&syntaxOf(*checked.target)))
                        return specializeType(owner, type(checked.target->file, field->type));
                    if (std::holds_alternative<EnumDecl>(syntaxOf(*checked.target))) {
                        const auto& payload = variantItem(*checked.target).payload;
                        if (payload) return specializeType(owner, type(checked.target->file, *payload));
                    }
                }
                if (checked.builtin == "start" || checked.builtin == "end") return elementPattern(owner);
                if (checked.builtin == "ptr") {
                    auto signature = result.table[actual];
                    signature.parts.front() = result.table.wrap(TypeForm::Pointer, result.table[owner].parts.front());
                    return result.table.intern(std::move(signature));
                }
                if (owner != concrete && checked.builtin != "len") return deferred;
            }
            if (checked.target) {
                const auto ref = *checked.target;
                if (const auto* op = std::get_if<OperatorDecl>(&syntaxOf(ref)); op && op->result && !op->comptimeParameters) {
                    if (const auto* path = std::get_if<PathExpr>(&syntax); path && checked.pathOwner) {
                        const auto owner = *checked.pathOwner;
                        const auto pattern = writtenPattern(file, path->base, owner);
                        if (pattern != owner)
                            return specializeType(pattern, memberSignature(ref, *op->result, op->parameters, owner));
                    }
                }
            }
            if (const auto* index = std::get_if<IndexExpr>(&syntax)) {
                auto owner = expressionPattern(file, index->operand);
                const auto key = expressionPattern(file, index->index);
                if (!index->slice && (key == deferred || result.table[key].form == TypeForm::Parameter)) return deferred;
                if (checked.target && std::holds_alternative<OperatorDecl>(syntaxOf(*checked.target))) {
                    const auto& value = operatorDecl(*checked.target).result;
                    if (owner != record(file, index->operand).type) return deferred;
                    if (value) owner = specializeType(owner, type(checked.target->file, *value));
                }
                const auto form = result.table[record(file, index->index).type].form;
                if (index->slice || checked.rangeType != deferred || form == TypeForm::Range || form == TypeForm::InclusiveRange) {
                    const auto& slice = result.table[actual];
                    if (slice.form != TypeForm::Slice) return owner;
                    auto element = elementPattern(owner);
                    if (result.table[slice.parts.front()].form == TypeForm::Mutable) element = result.table.wrap(TypeForm::Mutable, element);
                    return result.table.wrap(TypeForm::Slice, element);
                }
                return elementPattern(owner);
            }
            if (const auto* post = std::get_if<PostfixExpr>(&syntax)) {
                const auto operand = expressionPattern(file, post->operand);
                const auto op = interner.text(post->operation);
                if (op == "??") return elementPattern(operand);
                if (op == "!") return operand;
                return operand == record(file, post->operand).type ? actual : deferred;
            }
            if (const auto* pre = std::get_if<PrefixExpr>(&syntax)) {
                const auto op = interner.text(pre->operation);
                if (op == "*") return elementPattern(expressionPattern(file, pre->operand));
                if (op == "&" && result.table[actual].form == TypeForm::Pointer) {
                    auto element = expressionPattern(file, pre->operand);
                    const auto* access = std::get_if<PostfixExpr>(&ast(file).exprs[ungroup(file, pre->operand).index].syntax);
                    if (access && interner.text(access->operation) == "!") element = result.table.wrap(TypeForm::Mutable, element);
                    return result.table.wrap(TypeForm::Pointer, element);
                }
                const auto operand = expressionPattern(file, pre->operand);
                if (op == "dup") return operand;
                return operand == record(file, pre->operand).type ? actual : deferred;
            }
            if (const auto* binary = std::get_if<BinaryExpr>(&syntax)) {
                const auto op = interner.text(binary->operation);
                if (op == "&&" || op == "||") return actual;
                // Built-in arithmetic and overload selection can both change
                // when a concrete operand happens to have a numeric type.
                if (expressionPattern(file, binary->left) != record(file, binary->left).type
                    || expressionPattern(file, binary->right) != record(file, binary->right).type) return deferred;
                return actual;
            }
            if (const auto* ctor = std::get_if<ConstructionExpr>(&syntax)) return writtenPattern(file, ctor->constructor, actual);
            return result.table.valueType(bindingPattern(use(file, id), actual));
        }

        inline ID receiverPattern(FileID file, ExprID callee, ID owner) {
            if (!current) return owner;
            const auto& syntax = ast(file).exprs[callee.index].syntax;
            if (const auto* path = std::get_if<PathExpr>(&syntax)) return writtenPattern(file, path->base, owner);
            if (const auto* member = std::get_if<MemberExpr>(&syntax)) {
                const auto base = expressionPattern(file, member->operand);
                return member->dereference ? elementPattern(base) : base;
            }
            return owner;
        }

        inline ID memberSignature(DeclarationRef ref, TypeID output, const Parameters& parameters, ID owner) {
            auto* caller = std::exchange(current, nullptr);
            const auto sig = signature(ref.file, output, parameters, TypeForm::Closure, ownerPattern(owner));
            current = caller;
            return sig;
        }

        inline ID instantiateMethod(FileID file, ExprID id, SourceRange at, DeclarationRef ref, const FunctionDecl& fn, ID owner) {
            const auto sig = memberSignature(ref, fn.result, fn.parameters, owner);
            const auto method = specializeType(owner, sig);
            if (method.index <= inferred.index || validatingDefault()) return method;
            if (checkingDefinitions && !concreteType(owner)) return method;
            const auto pattern = receiverPattern(file, id, owner);
            if (pattern != owner) local.expressionPatterns[patternSite(file, id.index)] = specializeType(pattern, sig);
            auto& checked = record(file, id);
            // Call-site types retain the abstract self, but the method body
            // belongs to the actual instantiation of the containing type.
            const auto concrete = runtimeType(owner);
            checked.instance = functionInstance(at, ref, result.table[concrete].parts, runtimeType(method), concrete);
            return checked.instance ? method : error;
        }

        inline std::optional<bool> evaluateCondition(
            DeclarationRef ref,
            ExprID expr,
            std::optional<ID> owner,
            const std::optional<ComptimeParameterList>& params,
            const std::vector<ID>& args
        ) {
            const ConditionKey key{ref.file, ref.declaration.index, owner, args};
            const auto [entry, fresh] = evaluatedConditions.emplace(key, std::nullopt);
            if (!fresh) return entry->second;
            checkEvaluation(ast(ref.file).exprs[expr.index].source);
            const auto& node = ast(ref.file).decls[ref.declaration.index];
            FunctionInstance evaluation{node.source, ref.declaration, args, {}, {}};
            evaluation.owner = owner;
            auto* caller = std::exchange(current, &evaluation);
            auto callerScope = std::exchange(local, {});
            constantCallers.push_back({caller, currentID, &callerScope});
            if (params && args.size() >= params->items.size()) {
                const auto offset = args.size() - params->items.size();
                for (std::size_t i = 0; i < params->items.size(); ++i) bind(params->items[i].name, fixedType(args[offset + i]));
            }
            const auto actual = constantExpression(ref.file, expr, fixedType(deferred));
            checker().condition(ref.file, expr, actual);
            entry->second = knownCondition(ref.file, expr);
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
            if (params && !requirements(*params, args, site, owner)) return false;
            if (!clause) return true;
            const auto answer = evaluateCondition(ref, clause->expression, owner, params, args);
            const auto& node = ast(ref.file).decls[ref.declaration.index].syntax;
            if (const auto* fn = std::get_if<FunctionDecl>(&node); fn && fn->body) markBranch(ast(ref.file).stmts[fn->body->index].source, answer.value_or(false));
            if (const auto* op = std::get_if<OperatorDecl>(&node); op && op->body) markBranch(ast(ref.file).stmts[op->body->index].source, answer.value_or(false));
            if (answer.value_or(false)) return true;
            const auto at = ast(ref.file).exprs[clause->expression.index].source;
            if (!params && (!owner || result.table[*owner].parts.empty())) site = clause->at.source;
            if (conditionErrors.emplace(site.file, site.begin, at.file, at.begin).second) {
                const auto subject = name ? "The condition of " + diagnosticCode(interner.text(name->symbol)) : "The declaration condition";
                result.diagnostics.push_back({
                    "type.declaration-condition",
                    subject + (answer ? " is false for these arguments." : " must be known at compile time."),
                    site,
                    {{at, "Declaration condition", true}}
                });
            }
            return false;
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
            if (!result.table.containsApplications[id.index]) return !rejectedTypes.contains(id);
            std::set<ID> visited;
            return permittedComponents(id, site, visited);
        }

        inline bool permittedComponents(ID id, SourceRange site, std::set<ID>& visited) {
            if (!visited.insert(id).second) return true;
            const auto& type = result.table[id];
            if (rejectedTypes.contains(id)) return false;
            if (!result.table.containsApplications[id.index]) return true;
            if (type.form == TypeForm::Nominal && !permittedType(id, site)) return false;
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
            const auto* alias = std::get_if<AliasDecl>(&syntaxOf(*ref));
            if (alias && !alias->trait) rememberAlias(*name, value);
            return value;
        }

        inline ID appliedType(FileID file, DeclarationRef ref, const ComptimeArgumentList& args) {
            const auto& node = syntaxOf(ref);
            if (const auto* alias = std::get_if<AliasDecl>(&node)) {
                if (alias->trait) return traitApplication(file, ref, args);
                if (alias->parameters) return applyTypeAlias(file, ref, *alias, args);
                const auto target = declarationType(ref);
                if (target.index <= inferred.index) return target;
                if (genericDeclaration(target)) return appliedType(file, declarationOf(target), args);
                return fail(args.at.source, "type.argument-count", "This type alias takes no compile-time arguments.");
            }
            if (std::holds_alternative<TraitDecl>(node)) return traitApplication(file, ref, args);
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
            if (!typeParameters.contains(key)) return deferred;
            auto shape = result.table[nominal(ref, *n)];
            const auto& generic = typeParameters.at(key);
            shape.parts.resize(params.items.size(), deferred);
            std::vector<bool> supplied(shape.parts.size());
            std::vector<ID> patterns(current ? shape.parts.size() : 0, deferred);
            if (auto issue = checker().explicitArguments(file, args, params, generic, shape.parts, supplied, {}, {}, nullptr, &patterns)) return *issue;
            for (std::size_t i = 0; i < shape.parts.size(); ++i) {
                if (shape.parts[i] != deferred) continue;
                if (params.items[i].defaults.empty() && !params.items[i].pack)
                    return fail(args.at.source, "type.deduction-missing", "Supply the missing compile-time argument.");
                shape.parts[i] = defaultArgument(params, generic, shape.parts, i);
                if (shape.parts[i].index <= inferred.index) return shape.parts[i];
            }
            const auto id = internType(std::move(shape), args.at.source);
            if (current) {
                auto pattern = result.table[id];
                for (std::size_t i = 0; i < patterns.size(); ++i)
                    if (patterns[i] != deferred) pattern.parts[i] = patterns[i];
                local.applicationPatterns[patternSite(file, args.at.source.begin)] = result.table.intern(std::move(pattern));
            }
            instantiationSites.try_emplace(id, args.at.source);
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
            const auto target = aliasOperand(ref.file, alias.target);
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
            if (auto issue = checker().explicitArguments(file, args, params, generic, values, supplied, owner, trait, nullptr, &patterns)) return *issue;
            for (std::size_t i = 0; i < values.size(); ++i) {
                if (values[i] != deferred) continue;
                if (params.items[i].defaults.empty() && !params.items[i].pack) return fail(args.at.source, "type.deduction-missing", "Supply the missing compile-time argument.");
                values[i] = defaultArgument(params, generic, values, i, owner, trait);
                if (values[i].index <= inferred.index) return values[i];
            }
            if (collectingImplementations) pendingRequirements.push_back({&params, values, args.at.source, deferred});
            else if (!requirements(params, values, args.at.source, owner, trait)) return error;
            const auto target = aliasTarget(ref, alias, definition, values, args.at.source);
            if (current && activeTypeAliases.empty() && target.index > inferred.index) {
                for (std::size_t i = 0; i < patterns.size(); ++i)
                    if (patterns[i] == deferred) patterns[i] = values[i];
                if (patterns != values) {
                    const auto pattern = aliasTarget(ref, alias, definition, generic.parameters, args.at.source);
                    local.applicationPatterns[patternSite(file, args.at.source.begin)] = substitute(generic, pattern, patterns);
                }
            }
            return target;
        }

        inline std::optional<bool> dupCondition(FileID file, ExprID expr, ID owner) {
            const auto& node = ast(file).exprs[expr.index];
            if (auto q = dupQuery(file, expr)) {
                const auto type = specializeType(owner, typeArgument(file, q->first));
                if (evaluatingDup.contains(type) || (result.table[type].declaration == result.table[owner].declaration && !result.table[type].parts.empty() && !hasTypeArgument(owner, type))) {
                    if (circularDup.emplace(file, expr.index).second) fail(node.source, "own.dup-cycle", "This condition depends on the `dup` mode it defines.");
                    return false;
                }
                if (type.index <= inferred.index) return {};
                return duplication(type) == (q->second ? DupMode::Implicit : DupMode::Disabled);
            }
            if (const auto* g = std::get_if<GroupExpr>(&node.syntax)) return dupCondition(file, g->expression, owner);
            if (const auto* p = std::get_if<PrefixExpr>(&node.syntax); p && interner.text(p->operation) == "!") {
                auto v = dupCondition(file, p->operand, owner);
                if (v) return !*v;
            }
            if (const auto* b = std::get_if<BinaryExpr>(&node.syntax)) {
                const auto op = interner.text(b->operation);
                if (op == "&&" || op == "||") {
                    auto left = dupCondition(file, b->left, owner);
                    if (left && (*left == (op == "||"))) return left;
                    if (left) return dupCondition(file, b->right, owner);
                }
            }
            if (const auto* test = std::get_if<ComparisonExpr>(&node.syntax)) {
                const auto* left = std::get_if<ExprID>(&test->left);
                const auto* right = std::get_if<ExprID>(&test->right);
                const auto op = interner.text(test->operation);
                if ((op == "==" || op == "!=") && (!left || !right || namesType(file, *left) || namesType(file, *right))) {
                    const auto a = specializeType(owner, typeArgument(file, test->left));
                    const auto b = specializeType(owner, typeArgument(file, test->right));
                    if (concreteType(a) && concreteType(b)) return (a == b) == (op == "==");
                } else if (left && right) {
                    auto constants = literals(file);
                    if (constants.matches(*left) && constants.matches(*right)) constants.compare(expr, *left, *right, op);
                }
            }
            const auto* literal = std::get_if<LiteralExpr>(&node.syntax);
            if (const auto* name = std::get_if<NameExpr>(&node.syntax); name && name->name) {
                const auto word = interner.text(name->name->symbol);
                if (word == "true" || word == "false") return word == "true";
            }
            if (literal && interner.text(literal->spelling) == "true") return true;
            if (literal && interner.text(literal->spelling) == "false") return false;
            if (auto value = record(file, expr).constantBits) return *value != 0;
            return {};
        }

        inline DupMode duplication(ID id) {
            id = result.table.valueType(id);
            if (auto it = result.duplication.find(id); it != result.duplication.end()) return it->second;
            // Recursive by-value records are diagnosed by layout checking.
            auto& mode = result.duplication[id] = DupMode::Explicit;
            const auto shape = result.table[id];
            switch (shape.form) {
                case TypeForm::Array: case TypeForm::Nullable: return mode = duplication(shape.parts.front());
                case TypeForm::Closure:
                    if (shape.captures.empty()) return mode = DupMode::Implicit;
                    return mode = std::ranges::any_of(shape.captures, [&](ID cap) { return duplication(cap) == DupMode::Disabled; }) ? DupMode::Disabled : DupMode::Explicit;
                case TypeForm::TraitImplementation: case TypeForm::Primitive: case TypeForm::Literal: case TypeForm::Slice:
                case TypeForm::Pointer: case TypeForm::Range: case TypeForm::InclusiveRange: return mode = DupMode::Implicit;
                case TypeForm::Iterator: return mode = DupMode::Disabled;
                case TypeForm::Nominal: break;
                default: return mode;
            }
            const auto* members = membersOf(id);
            if (!members || !concreteType(id)) return mode;
            if (instantiationSites.contains(id) && !permittedType(id, instantiationSites.at(id))) return mode;
            bool disabled = !members->destructors.empty(), automatic = true;
            auto child = [&](ID type) {
                const auto item = duplication(type);
                disabled |= item == DupMode::Disabled;
                automatic &= item == DupMode::Implicit;
            };
            // A by-value cycle through an expanding instantiation cannot produce a finite layout.
            for (auto parent : evaluatingDup) if (
                result.table[parent].declaration == shape.declaration
                && !hasTypeArgument(parent, id)
            ) {
                // Do not expand a rejected payload again when computing enum layouts.
                rejectedTypes.insert(id);
                if (instantiationSites.contains(parent)) fail(instantiationSites.at(parent), "type.layout-cycle", "This instantiation has a recursive by-value field.");
                return mode;
            }
            evaluatingDup.insert(id);
            for (auto field : members->fields) {
                const auto at = fieldBinding(field).at.source;
                const auto concrete = specializeType(id, declarationType(field), at);
                result.fieldTypes[{id, field.file, field.declaration.index, field.declarator}] = concrete;
                if (concrete != error && permittedComponents(concrete, at)) child(concrete);
            }
            for (auto ref : members->blocks) {
                const auto* e = std::get_if<EnumDecl>(&ast(ref.file).decls[ref.declaration.index].syntax);
                if (!e) continue;
                for (const auto& item : e->body.variants) {
                    const auto* v = std::get_if<Variant>(&item);
                    if (v && v->payload) {
                        const auto payload = specializeType(id, type(ref.file, *v->payload), v->at.source);
                        if (payload == error) continue;
                        child(payload);
                        if (duplication(payload) != DupMode::Implicit && result.table[enumTag(*members)].name == "void")
                            fail(v->at.source, "own.untagged-payload", "An untagged payload must have implicit `dup`.");
                    }
                }
                if (result.table[enumTag(*members)].name == "void") mode = DupMode::Implicit;
            }
            if (!members->duplications.empty()) {
                const auto ref = members->duplications.front();
                const auto& node = ast(ref.file).decls[ref.declaration.index];
                const auto& d = std::get<DupDecl>(node.syntax);
                const auto applies = d.condition ? dupCondition(ref.file, d.condition->expression, id) : std::optional{true};
                if (!applies) fail(node.source, "own.dup-condition", "The `dup` condition must evaluate to a compile-time boolean for this type.");
                if (d.mode && applies.value_or(false)) {
                    if (interner.text(*d.mode) == "void") disabled = true;
                    else if (disabled || !automatic) fail(instantiationSites.contains(id) ? instantiationSites.at(id) : node.source, "own.invalid-auto-dup", "Implicit `dup` requires implicit `dup` for every component and no destructor.");
                    else mode = DupMode::Implicit;
                }
            }
            evaluatingDup.erase(id);
            return disabled ? mode = DupMode::Disabled : mode;
        }

        inline ID declarationType(DeclarationRef ref) {
            const auto [file, id, slot] = ref;
            const Key key{file, id.index, slot};
            const auto& node = ast(file).decls[id.index];
            auto& state = scope(node.source);
            if (const auto it = state.declared.find(key); it != state.declared.end()) return it->second;
            if (!state.active.insert(key).second)
                return fail(node.source, "type.declaration-cycle", "The type of this declaration depends on itself.");
            const auto& syntax = node.syntax;
            ID answer = deferred;
            if (const auto* alias = std::get_if<AliasDecl>(&syntax)) {
                if (!alias->parameters) {
                    if (alias->trait) answer = traitAlias(type(file, alias->target));
                    else if (aliasDepth(node.source)) {
                        const Site site{file, id.index};
                        activeTypeAliases.push_back(site);
                        answer = aliasOperand(file, alias->target);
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
            else if (const auto* fields = std::get_if<FieldDecl>(&syntax)) answer = valueTypeAt(type(file, fields->type), ast(file).types[fields->type.index].source);
            else if (const auto* vars = std::get_if<VariableDecl>(&syntax)) {
                const auto& item = vars->declarators[slot];
                if (!item.comptimeParameters) {
                    const bool mut = writtenMutableType(file, vars->type);
                    answer = bindingType(valueTypeAt(type(file, vars->type), ast(file).types[vars->type.index].source), mut);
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
                const auto& bindings = lexicalBindings(*entry);
                if (target.kind == "pack") {
                    const auto value = packBinding(entry);
                    if (result.table[value].form == TypeForm::Pack || packParameters.contains(value)) {
                        if (readingPackPattern) return value;
                        return fail(entry->range, "type.bare-pack", "A pack must be expanded, indexed, iterated or queried.");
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

        inline ID reflectionType(FileID file, TypeOrExpr base) {
            const auto* expr = std::get_if<ExprID>(&base);
            const auto* name = expr ? use(file, *expr) : nullptr;
            const auto subject = name && name->target.binding && !namesType(file, *expr)
                ? checker().expression(file, *expr)
                : typeArgument(file, base);
            return result.table.valueType(runtimeType(subject));
        }

        inline std::optional<ID> reflectedElement(FileID file, TypeOrExpr base, const PathSegment& segment) {
            if (!segment.name || interner.text(segment.name->symbol) != "ElementType") return {};
            const auto subject = reflectionBase(file, base);
            if (!subject) return {};
            const auto owner = reflectionType(file, *subject);
            if (!concreteType(owner)) return deferred;
            const auto& t = result.table[owner];
            if (t.form == TypeForm::Array) return t.parts.front();
            return fail(segment.name->at.source, "type.array-reflection", "`ElementType` requires an array type.");
        }

        inline ID bareTypeDeclaration(FileID file, TypeOrExpr operand) {
            const NameUse* name = nullptr;
            if (const auto* type = std::get_if<TypeID>(&operand)) {
                const auto& syntax = ast(file).types[type->index].syntax;
                if (const auto* group = std::get_if<GroupType>(&syntax)) return bareTypeDeclaration(file, group->type);
                if (const auto* named = std::get_if<NamedType>(&syntax); named && !named->arguments) name = use(file, *type);
                if (const auto* path = std::get_if<PathType>(&syntax); path && !path->segment.arguments) name = use(file, *type);
            }
            else {
                const auto expr = ungroup(file, std::get<ExprID>(operand));
                const auto& syntax = ast(file).exprs[expr.index].syntax;
                if (const auto* wrapped = std::get_if<TypeOperandExpr>(&syntax)) return bareTypeDeclaration(file, wrapped->type);
                if (!typeArguments(file, expr)) name = use(file, expr);
            }
            if (const auto* ref = identity(name)) {
                const auto& syntax = syntaxOf(*ref);
                if (const auto* record = std::get_if<TypeDecl>(&syntax); record && record->parameters && record->name)
                    return nominal(*ref, *record->name);
                if (const auto* enumeration = std::get_if<EnumDecl>(&syntax); enumeration && enumeration->parameters && enumeration->name)
                    return nominal(*ref, *enumeration->name);
                if (const auto* alias = std::get_if<AliasDecl>(&syntax); alias && !alias->trait && alias->name) {
                    if (!alias->parameters) return declarationType(*ref);
                    const Site site{ref->file, ref->declaration.index};
                    if (cyclicTypeAliases.contains(site)) return error;
                    if (activeAlias(site)) return aliasCycle(site, name->range);
                    // This value denotes the declaration for comparison and
                    // forwarding. An application still produces its target.
                    return result.table.intern({TypeForm::AliasDeclaration, std::string(interner.text(alias->name->symbol)), {}, {}, site});
                }
            }
            return deferred;
        }

        inline ID aliasOperand(FileID file, TypeOrExpr operand) {
            const auto declaration = bareTypeDeclaration(file, operand);
            return declaration == deferred ? typeArgument(file, operand) : declaration;
        }

        inline ID namedValueType(FileID file, const NameUse* name, const ComptimeArgumentList* args = nullptr,
            std::optional<TypeOrExpr> base = {}) {
            if (args && (!name || name->target.status != NameStatus::Deferred || !base))
                return appliedType(file, name, *args);
            const auto type = resolved(name, true, deferred);
            if (!name || type == error) return type;
            const auto* identity = this->identity(name);
            if (identity) {
                // A bare forwarding alias inherits the original declaration's
                // defaults. A type path still has separate deduction rules.
                const auto ref = genericDeclaration(type) ? declarationOf(type) : *identity;
                const auto& syntax = syntaxOf(ref);
                const auto* record = std::get_if<TypeDecl>(&syntax);
                const auto* enumeration = std::get_if<EnumDecl>(&syntax);
                const auto* params = record && record->parameters ? &*record->parameters
                    : enumeration && enumeration->parameters ? &*enumeration->parameters : nullptr;
                if (params && std::ranges::all_of(params->items, [](const auto& param) { return param.pack || !param.defaults.empty(); })) {
                    const ComptimeArgumentList omitted{{name->range, {}}, {}, {}};
                    return appliedType(file, name, omitted);
                }
                if (genericDeclaration(type) || params)
                    return fail(name->range, "type.deduction-missing", "Use a concrete instantiation of this type.");
            }
            if (base && name->target.kind == "type-dependent") {
                const auto* root = operandName(file, *base);
                const auto* ref = this->identity(root);
                const auto known = ref && (std::holds_alternative<TypeDecl>(syntaxOf(*ref))
                    || std::holds_alternative<EnumDecl>(syntaxOf(*ref)) || std::holds_alternative<AliasDecl>(syntaxOf(*ref)));
                if (known || (root && root->target.status == NameStatus::Builtin)) {
                    const auto owner = typeArgument(file, *base);
                    if (owner == error) return error;
                    if (!needsTypeInformation(owner))
                        return fail(name->range, "resolve.type-member", "The type has no type member named "
                            + diagnosticCode(interner.text(*name->name)) + ".");
                }
            }
            return type;
        }

        inline ID typeArgument(FileID file, TypeOrExpr operand) {
            if (const auto* id = std::get_if<TypeID>(&operand)) return type(file, *id);
            const auto id = std::get<ExprID>(operand);
            const auto& node = ast(file).exprs[id.index];
            if (const auto* wrapped = std::get_if<TypeOperandExpr>(&node.syntax)) return type(file, wrapped->type);
            if (const auto* group = std::get_if<GroupExpr>(&node.syntax)) return typeArgument(file, group->expression);
            if (const auto* folded = std::get_if<FoldExpr>(&node.syntax)) return combinationFold(file, id, *folded);
            if (const auto* literal = std::get_if<LiteralExpr>(&node.syntax); literal && interner.text(literal->spelling) == "void") {
                result.files.at(file).typeLiterals.insert(id.index);
                return result.table.primitive("void");
            }
            if (const auto* path = std::get_if<PathExpr>(&node.syntax))
                if (auto element = reflectedElement(file, path->base, path->segment)) return *element;
            if (const auto* path = std::get_if<PathExpr>(&node.syntax))
                return namedValueType(file, use(file, id), typeArguments(file, id), path->base);
            if (std::holds_alternative<NameExpr>(node.syntax)) return namedValueType(file, use(file, id), typeArguments(file, id));
            if (const auto* args = typeArguments(file, id)) return appliedType(file, use(file, id), *args);
            // The parser preserves ambiguous type/value syntax until the parameter category is known.
            if (const auto* postfix = std::get_if<PostfixExpr>(&node.syntax); postfix && interner.text(postfix->operation) == "!") {
                warnExplicitMutableVoid(file, postfix->operand, node.source);
                return result.table.wrap(TypeForm::Mutable, typeArgument(file, postfix->operand));
            }
            if (const auto* array = std::get_if<IndexExpr>(&node.syntax); array && !array->slice) {
                const auto* name = operandName(file, array->operand);
                const auto pack = packBinding(name);
                if (packParameters.contains(pack)) return packElementPattern(file, pack, array->index);
                if (result.table[pack].form == TypeForm::Pack) {
                    if (const auto index = packIndex(file, *array, pack)) return result.table[pack].parts[*index];
                    return error;
                }
                return arrayType(file, typeArgument(file, array->operand), array->index);
            }
            if (const auto* range = std::get_if<RangeExpr>(&node.syntax); range && range->first && range->last)
                return rangeType(node.source, typeArgument(file, *range->first), typeArgument(file, *range->last), range->inclusive);
            if (const auto* fn = std::get_if<CallExpr>(&node.syntax)) {
                SemanticType shape{TypeForm::Function, {}, {requireWrittenCallableType(file, fn->callee, typeArgument(file, fn->callee), true)}};
                if (shape.parts.front() == error) return error;
                for (const auto& arg : fn->arguments.items) {
                    if (!arg.value || arg.name || arg.expansion || arg.useDefault)
                        return fail(arg.at.source, "type.argument-type", "A function type requires parameter types here.");
                    auto value = *arg.value;
                    const auto* prefix = std::get_if<PrefixExpr>(&ast(file).exprs[value.index].syntax);
                    const bool transfer = prefix && interner.text(prefix->operation) == "~";
                    const auto parameter = transfer ? prefix->operand : value;
                    const bool mut = callableMutableType(file, parameter);
                    if (transfer && mut)
                        return fail(arg.at.source, "type.callable-transfer-mutability", "A transfer parameter type cannot have a top-level !.");
                    shape.transfers.push_back(transfer);
                    const auto typed = requireWrittenCallableType(file, parameter, typeArgument(file, parameter), false);
                    if (typed == error) return error;
                    shape.parts.push_back(bindingType(typed, mut));
                }
                return callableType(std::move(shape));
            }
            return fail(node.source, "type.argument-type", "This compile-time argument must be a type.");
        }

        inline ID type(FileID file, TypeID id) {
            const Site key{file, id.index};
            if (readingPackPattern || activeExpansion(ast(file).types[id.index].source)) return readType(file, id);
            auto& syntaxTypes = scope(ast(file).types[id.index].source).syntaxTypes;
            if (const auto found = syntaxTypes.find(key); found != syntaxTypes.end()) return found->second;
            auto resolvedType = readType(file, id);
            syntaxTypes.emplace(key, resolvedType);
            return resolvedType;
        }

        inline ID readType(FileID file, TypeID id) {
            const auto& node = ast(file).types[id.index];
            const auto& syntax = node.syntax;
            if (std::holds_alternative<ErrorType>(syntax) || index.files.at(file)->hasError(node.source)) return error;
            if (const auto* builtin = std::get_if<BuiltinType>(&syntax)) {
                const auto name = interner.text(builtin->spelling);
                return name == "auto" ? inferred : result.table.primitive(name);
            }
            if (const auto* of = std::get_if<TypeOf>(&syntax)) {
                const auto* literal = std::get_if<LiteralExpr>(&ast(file).exprs[of->expression.index].syntax);
                if (literal && interner.text(literal->spelling) == "self" && current && current->trait && current->owner && current->contains(node.source))
                    return current->defaultMethod ? traitSelf(*current->trait) : *current->owner;
                return checker().expression(file, of->expression);
            }
            if (const auto* named = std::get_if<NamedType>(&syntax))
                return named->arguments ? appliedType(file, use(file, id), *named->arguments) : namedValueType(file, use(file, id));
            if (const auto* path = std::get_if<PathType>(&syntax)) {
                if (auto element = reflectedElement(file, path->base, path->segment)) return *element;
                return namedValueType(file, use(file, id), path->segment.arguments ? &*path->segment.arguments : nullptr, path->base);
            }
            if (const auto* group = std::get_if<GroupType>(&syntax)) return type(file, group->type);
            if (const auto* folded = std::get_if<TraitFoldType>(&syntax)) {
                const auto before = result.diagnostics.size();
                const auto frames = expand(node.source);
                if (!frames) return result.diagnostics.size() == before ? deferred : error;
                if (frames->empty()) return fail(current && current->callSite ? *current->callSite : node.source,
                    "type.pack-fold", "A fold requires at least one pack element.");
                ID combined = deferred;
                for (const auto& frame : *frames) {
                    const auto element = inExpansion(frame, [&] { return type(file, folded->operand); });
                    combined = combined == deferred ? element : combination(interner.text(folded->operation), combined, element);
                }
                return combined;
            }
            if (const auto* combined = std::get_if<TraitCombinationType>(&syntax))
                return combination(interner.text(combined->operation), type(file, combined->left), type(file, combined->right));
            if (const auto* qual = std::get_if<QualifierType>(&syntax)) {
                const auto op = interner.text(qual->qualifier);
                if (op != "!" && op != "?" && op != "*") return deferred;
                const auto operand = typeArgument(file, qual->type);
                const auto base = result.table.valueType(operand);
                if (op == "*" && result.table[base].form == TypeForm::TraitCombination)
                    return fail(node.source, "type.trait-pointer", "A trait pointer must identify one concrete trait.");
                if (result.table[operand].name == "^")
                    return fail(node.source, "type.noreturn-attribute", "`^` only appears as a direct return type.");
                if (
                    op == "?"
                    && operand != error
                    && concreteType(operand)
                    && result.table[operand].form != TypeForm::Pointer
                    && (result.table[operand].form != TypeForm::Closure || !result.table[operand].captures.empty())
                )
                    return fail(node.source, "type.nullable-type", "Only a pointer or a closure without captures can be nullable.");
                return result.table.wrap(op == "!" ? TypeForm::Mutable : op == "?" ? TypeForm::Nullable : TypeForm::Pointer, operand);
            }
            if (const auto* range = std::get_if<RangeType>(&syntax)) {
                return rangeType(node.source, type(file, range->first), type(file, range->last), range->inclusive);
            }
            if (const auto* slice = std::get_if<SliceType>(&syntax)) return result.table.wrap(TypeForm::Slice, typeArgument(file, slice->element));
            if (const auto* array = std::get_if<ArrayType>(&syntax)) {
                if (array->length) {
                    const auto pack = packBinding(operandName(file, array->element));
                    if (packParameters.contains(pack)) return packElementPattern(file, pack, *array->length);
                    if (result.table[pack].form == TypeForm::Pack) {
                        if (const auto index = packIndex(file, IndexExpr{{}, *array->length, false}, pack)) return result.table[pack].parts[*index];
                        return error;
                    }
                }
                auto element = valueTypeAt(typeArgument(file, array->element), node.source);
                if (array->inferLength) return result.table.wrap(TypeForm::Array, element);
                return array->length ? arrayType(file, element, *array->length) : deferred;
            }
            if (const auto* iterator = std::get_if<IteratorType>(&syntax)) {
                const auto yielded = typeArgument(file, iterator->yielded);
                const auto returned = type(file, iterator->returned);
                if (yielded == error || returned == error) return error;
                if (yielded == deferred || returned == deferred) return deferred;
                return result.table.intern({TypeForm::Iterator, {}, {yielded, returned}});
            }
            if (const auto* fn = std::get_if<FunctionType>(&syntax)) return signature(file, fn->result, fn->parameters, TypeForm::Function, deferred, SignatureSource::WrittenType);
            if (const auto* fn = std::get_if<ClosureType>(&syntax)) {
                const auto sig = signature(file, fn->result, fn->parameters, TypeForm::Closure, deferred, SignatureSource::WrittenType);
                if (sig.index <= inferred.index || fn->captures.empty()) return sig;
                auto shape = result.table[sig];
                for (auto c : fn->captures) {
                    const auto capture = valueTypeAt(type(file, c), ast(file).types[c.index].source);
                    if (capture.index <= inferred.index) return capture;
                    shape.captures.push_back(bindingType(capture, writtenMutableType(file, c)));
                }
                return result.table.intern(std::move(shape));
            }
            return deferred;
        }

        inline ID arrayLengthValue(FileID file, ExprID bound) {
            const auto type = constantExpression(file, bound, fixedType(deferred));
            if (type == error) return error;
            if (type == deferred || type == inferred) return deferred;
            const auto at = ast(file).exprs[bound.index].source;
            if (!integerType(type) || !result.table[type].name.starts_with('u'))
                return fail(at, "type.array-length", "An array length must be an unsigned integer.");
            if (const auto bits = record(file, bound).constantBits) return result.table.valueArgument(type, *bits);
            if (checker().pendingConstant(file, bound)) return deferred;
            return fail(at, "type.array-length", "An array length must be known at compile time.");
        }

        inline ID evaluateDependent(const DependentExpression& bound, ID want = deferred) {
            const ExprID expr{bound.expression};
            const auto at = ast(bound.file).exprs[expr.index].source;
            auto [it, fresh] = evaluatedExpressions.try_emplace(std::pair{bound, want});
            if (!fresh) {
                if (it->second) return *it->second;
                if (want != deferred) return fail(at, "type.declaration-cycle", "This compile-time argument depends on itself.");
                return fail(at, "type.array-length", "This array length depends on itself.");
            }
            checkEvaluation(at);
            FunctionInstance evaluation{at, {}, {}, {}, {}};
            auto* caller = std::exchange(current, &evaluation);
            auto callerScope = std::exchange(local, {});
            constantCallers.push_back({caller, currentID, &callerScope});
            for (const auto& [offset, argument] : bound.bindings)
                local.bindings.emplace(Site{bound.file, offset}, argument);
            const auto savedWrapping = std::exchange(wrapping, false);
            if (want == deferred) {
                it->second = checker().runtimeInput(bound.file, expr) ?
                    fail(at, "type.array-length", "An array length must be known at compile time.")
                    : arrayLengthValue(bound.file, expr);
            }
            else {
                const auto actual = constantExpression(bound.file, expr, fixedType(want), true);
                const auto value = actual == error ? error : knownValue(bound.file, expr, want);
                it->second = value == deferred ? fail(at, "type.comptime-value", "The argument must be known at compile time.") : value;
            }
            wrapping = savedWrapping;
            local = std::move(callerScope);
            current = caller;
            constantCallers.pop_back();
            return *it->second;
        }

        inline ID arrayType(FileID file, ID element, ExprID bound, bool symbolic = false) {
            if (element == deferred || element == error) return element;
            const auto at = ast(file).exprs[bound.index].source;
            const auto* direct = use(file, ungroup(file, bound));
            auto parameter = valueBinding(direct);
            if (symbolic && direct && direct->target.binding) {
                const auto where = *direct->target.binding;
                if (const auto found = global.bindings.find({where.file, where.begin}); found != global.bindings.end())
                    parameter = found->second;
            }
            if (
                result.table[parameter].form == TypeForm::ValueParameter
                && std::holds_alternative<NameExpr>(ast(file).exprs[ungroup(file, bound).index].syntax)
            ) {
                const auto t = result.table[parameter].parts.front();
                SemanticType array{TypeForm::Array, {}, {element}};
                // In <type U, U N>, N can deduce a length before U is known.
                // Recheck the original bound after substitution, just like N + 1.
                if (result.table[t].form == TypeForm::Parameter)
                    array.dependentExpression = DependentExpression{file, bound.index, {{direct->target.binding->begin, parameter}}};
                else if (!integerType(t) || !result.table[t].name.starts_with('u'))
                    return fail(at, "type.array-length", "An array length must be an unsigned integer.");
                array.lengthParameter = parameter;
                return result.table.intern(std::move(array));
            }
            if (auto expression = dependentExpression(file, bound, symbolic)) {
                SemanticType array{TypeForm::Array, {}, {element}};
                array.dependentExpression = std::move(expression);
                return result.table.intern(std::move(array));
            }
            if (symbolic) return deferred;
            const auto value = arrayLengthValue(file, bound);
            if (value.index <= inferred.index) return value;
            return result.table.wrap(TypeForm::Array, element, result.table[value].bits);
        }

        inline ID rangeType(SourceRange at, ID first, ID last, bool inclusive) {
            if (first == error || last == error) return error;
            if (first == deferred || last == deferred) return deferred;
            if (first != last || (!integerType(first) && result.table[first].form != TypeForm::Parameter))
                return fail(at, "type.range-bounds", "Both range bounds must have the same integer type.");
            return result.table.wrap(inclusive ? TypeForm::InclusiveRange : TypeForm::Range, first);
        }

        // A dependent path can start with either a type expression or a
        // value. Its base supplies a static type only, never a bound receiver.
        inline ID pathOwner(FileID file, ExprID id, const PathExpr& path) {
            auto& owner = record(file, id).pathOwner;
            if (owner) return *owner;
            const auto* base = std::get_if<ExprID>(&path.base);
            if (checker().writtenTraitCombination(file, path.base)) owner = traitOperand(file, path.base);
            else if (base && !namesType(file, *base)) {
                const auto previous = std::exchange(pathBase, ast(file).exprs[base->index].source);
                const auto& syntax = ast(file).exprs[ungroup(file, *base).index].syntax;
                const auto use = std::holds_alternative<TraitQueryExpr>(syntax) ? ExpressionUse::Projection : ExpressionUse::Value;
                owner = result.table.withoutOuterAttributes(checker().expression(file, *base, fixedType(deferred), false, use));
                pathBase = previous;
            }
            else {
                const auto* args = pathBaseArguments(file, path.base);
                const auto* trait = args ? pathTraitDeclaration(file, path) : nullptr;
                if (trait) owner = traitApplication(file, *trait, *args, true);
                else {
                    const auto declaration = bareTypeDeclaration(file, path.base);
                    owner = declaration == deferred ? typeArgument(file, path.base) : declaration;
                }
            }
            return *owner;
        }

        inline ID dependentMember(FileID file, ExprID id, const PathExpr& path) {
            const auto& name = *path.segment.name;
            const auto at = name.at.source;
            const auto owner = pathOwner(file, id, path);
            auto& checked = record(file, id);
            if (isTraitPath(file, path, owner)) {
                const auto trait = pathTrait(file, path, owner, at);
                if (trait.index <= inferred.index) return trait;
                if (traitMember(checked, name, deferred, trait, false) == error) return error;
                return uncalledTraitPath(at);
            }
            if (owner == error || owner == deferred) return owner;
            const auto& shape = result.table[owner];
            if (shape.form == TypeForm::TraitImplementation)
                return traitMember(checked, name, shape.parts[0], shape.parts[1], false);
            if (shape.form == TypeForm::Pointer)
                return fail(at, "type.pointer-member", "Reach the member through the pointee type.");
            if (const auto* members = membersOf(owner)) {
                const auto found = members->names.find(name.symbol);
                if (found != members->names.end()) {
                    if (found->second.kind != "method") {
                        if (found->second.kind == "field") return fieldPathError(at, path.segment);
                        return deferred;
                    }
                    if (!memberVisible(*members, name.symbol, at)) return fail(at, "type.private-field", "This member is private here.");
                    const auto ref = *identityOf(found->second);
                    checked.target = ref;
                    const auto& fn = std::get<FunctionDecl>(syntaxOf(ref));
                    if (fn.comptimeParameters || runtimePacks(fn.parameters)) return deferred;
                    if (path.segment.arguments) return fail(at, "type.argument-count", "This function has no compile-time parameters.");
                    if (shape.parts.empty()) return declarationType(ref);
                    return instantiateMethod(file, id, at, ref, fn, owner);
                }
                if (!members->completeBody) return deferred;
            }
            if (shape.form != TypeForm::TraitSelf && !concreteType(owner)) return deferred;
            return fail(at, "resolve.type-member", "The type has no member named " + diagnosticCode(interner.text(name.symbol)) + ".");
        }

        inline std::optional<ID> variant(FileID file, ExprID id, Expected context, const Arguments* args = nullptr, bool requireArguments = true) {
            const auto expected = context.type;
            const auto* entry = use(file, id);
            if (!entry || !entry->name) return {};
            const DeclarationRef* ref = nullptr;
            if (entry->target.kind == "variant") ref = identity(entry);
            else if (
                const auto* path = std::get_if<PathExpr>(&ast(file).exprs[id.index].syntax);
                path
                && path->segment.name
                && entry->target.kind == "type-dependent"
            ) {
                const auto* members = membersOf(pathOwner(file, id, *path));
                if (!members || !members->enumeration) return {};
                const auto found = members->names.find(*entry->name);
                if (found != members->names.end() && found->second.kind == "variant") ref = identityOf(found->second);
            }
            else if (std::holds_alternative<NameExpr>(ast(file).exprs[id.index].syntax) && result.table[expected].declaration) {
                const auto& pattern = result.table[context.pattern];
                if (pattern.form != TypeForm::Nominal || pattern.declaration != result.table[expected].declaration) return {};
                const auto it = index.members.find(*pattern.declaration);
                if (it == index.members.end()) return {};
                const auto member = it->second.names.find(*entry->name);
                if (member == it->second.names.end() || member->second.kind != "variant") return {};
                if (entry->target.status == NameStatus::Error) return error;
                if (entry->target.status != NameStatus::None)
                    return fail(entry->range, "type.ambiguous-variant", "Use the full variant path to distinguish it from the visible binding.");
                ref = std::get_if<DeclarationRef>(&*member->second.identity);
            }
            if (!ref) return {};
            record(file, id).target = *ref;
            const auto& enumeration = std::get<EnumDecl>(ast(ref->file).decls[ref->declaration.index].syntax);
            auto owner = declarationType({ref->file, ref->declaration});
            auto pattern = deferred;
            if (enumeration.parameters) {
                const Site key{ref->file, ref->declaration.index};
                if (!typeParameters.contains(key)) return deferred;
                owner = deferred;
                if (const auto* path = std::get_if<PathExpr>(&ast(file).exprs[id.index].syntax)) {
                    const auto explicitType = pathOwner(file, id, *path);
                    if (!genericDeclaration(explicitType)) owner = explicitType;
                }
                if (owner == error) return error;
                if (owner == deferred) {
                    const auto& variant = variantItem(*ref);
                    const auto& params = typeParameters.at(key);
                    std::vector<ID> values(params.parameters.size(), deferred);
                    std::vector<ID> patterns(values.size(), deferred);
                    const auto hasContext = result.table[expected].declaration == key && concreteType(expected);
                    if (variant.payload && args && args->items.size() == 1 && args->items.front().value) {
                        const auto arg = *args->items.front().value;
                        const auto kind = argumentKind(file, arg);
                        if (kind == ArgumentKind::Typed || kind == ArgumentKind::GenericCall || (kind == ArgumentKind::Quoted && !hasContext)) {
                            const auto actual = kind == ArgumentKind::GenericCall ?
                                checker().nestedCallType(file, arg, DeductionMode::Independent) :
                                checker().expression(file, arg, fixedType(deferred), false, ExpressionUse::Consuming);
                            if (actual == error) return error;
                            const auto payload = type(ref->file, *variant.payload);
                            const std::vector<bool> locked(values.size());
                            if (params.match(result.table, payload, actual, values, locked) != GenericFunction::Match::Success)
                                return fail(ast(file).exprs[arg.index].source, "type.mismatch", "The payload does not match this variant.");
                            if (current) params.match(result.table, payload, expressionPattern(file, arg), patterns, locked);
                        }
                    }
                    for (std::size_t i = 0; i < values.size(); ++i) {
                        if (values[i] != deferred) continue;
                        if (hasContext) {
                            values[i] = result.table[expected].parts[i];
                            const auto& source = result.table[context.pattern];
                            patterns[i] = source.declaration == key && i < source.parts.size() ? source.parts[i] : inferred;
                            continue;
                        }
                        if (context.operandProbe) {
                            operandNeedsContext = true;
                            return deferred;
                        }
                        if (!requireArguments) return deferred;
                        const auto& param = enumeration.parameters->items[i];
                        if (param.defaults.empty()) return fail(entry->range, "type.deduction-missing", "Supply a compile-time argument for " + diagnosticCode(interner.text(param.name->symbol)) + ".");
                        values[i] = defaultArgument(*enumeration.parameters, params, values, i);
                        if (values[i].index <= inferred.index) return values[i];
                    }
                    auto s = result.table[nominal(*ref, *enumeration.name)];
                    s.parts = std::move(values);
                    owner = internType(std::move(s), entry->range);
                    if (current) {
                        auto symbolic = result.table[owner];
                        for (std::size_t i = 0; i < patterns.size(); ++i)
                            if (patterns[i] != deferred) symbolic.parts[i] = patterns[i];
                        pattern = result.table.intern(std::move(symbolic));
                    }
                    instantiationSites.try_emplace(owner, ast(file).exprs[id.index].source);
                    if (!permittedType(owner, entry->range)) return error;
                }
                if (!membersOf(owner) || result.table[owner].declaration != Site{ref->file, ref->declaration.index}) return deferred;
            }
            const auto& item = std::get<Variant>(enumeration.body.variants[ref->declarator]);
            if (pattern == deferred) {
                pattern = owner == expected ? context.pattern : owner;
                if (const auto* path = std::get_if<PathExpr>(&ast(file).exprs[id.index].syntax))
                    pattern = writtenPattern(file, path->base, owner);
            }
            if (current && pattern != owner) local.expressionPatterns[patternSite(file, id.index)] = pattern;
            SemanticType value{TypeForm::ValueArgument, {}, {owner}};
            value.variant = {ref->file, ref->declaration.index, ref->declarator};
            if (item.payload && (args || result.table[specializeType(owner, type(ref->file, *item.payload))].name != "void")) {
                if (!args || args->items.size() != 1 || !args->items[0].value || args->items[0].name || args->items[0].useDefault)
                    return fail(entry->range, "type.variant-payload", "Supply one positional payload for this variant.");
                const auto declared = type(ref->file, *item.payload);
                const auto payload = specializeType(owner, declared);
                const auto expr = *args->items[0].value;
                if (checker().expression(file, expr, {payload, specializeType(pattern, declared)}, false, ExpressionUse::Consuming) == error) return error;
                const auto known = knownValue(file, expr, payload);
                if (known == deferred) return owner;
                value.elements.append(known);
            }
            else if (args) return fail(entry->range, "type.variant-payload", "Write a payload-free variant without parentheses.");
            const auto* members = membersOf(owner);
            if (members && members->destructors.empty())
                record(file, id).constantValue = result.table.intern(std::move(value));
            return owner;
        }

        inline ID rangeType(FileID file, const RangeExpr& range, ID bound) {
            const auto form = range.inclusive ? TypeForm::InclusiveRange : TypeForm::Range;
            auto constants = literals(file);
            if (bound == deferred && range.first && range.last && constants.matches(*range.first) && constants.matches(*range.last))
                return result.table.wrap(form, constants.commonBounds(*range.first, *range.last));
            const bool inferFirst = bound == deferred && range.first && constants.matches(*range.first) && range.last;
            ID first = deferred, last = deferred;
            if (range.first && !inferFirst) first = checker().expression(file, *range.first, fixedType(bound));
            if (range.last) last = checker().expression(file, *range.last, fixedType(bound == deferred && integerType(first) && constants.matches(*range.last) ? first : bound));
            if (inferFirst) first = checker().expression(file, *range.first, fixedType(last));
            if (first == error || last == error) return error;
            if ((range.first && first == deferred) || (range.last && last == deferred)) return deferred;
            for (auto item : {range.first, range.last}) {
                if (item && !integerType(record(file, *item).type))
                    return fail(ast(file).exprs[item->index].source, "type.range-bounds", "A range bound must have an integer type.");
            }
            if (bound != deferred) return result.table.wrap(form, bound);
            if (!range.first) return result.table.wrap(form, last);
            if (!range.last) return result.table.wrap(form, first);
            if (result.table.accepts(first, last, false)) {
                finish(file, *range.last, last, first, false);
                return result.table.wrap(form, first);
            }
            if (result.table.accepts(last, first, false)) {
                finish(file, *range.first, first, last, false);
                return result.table.wrap(form, last);
            }
            return fail(ast(file).exprs[range.last->index].source, "type.range-bounds", "The range bounds have no common integer type.");
        }

        inline bool mayHaveTraitMembers(ID owner) {
            const auto* members = membersOf(owner);
            if (members) {
                // The declaration of a parametric enum is open, but the payloads
                // of a concrete instance with a complete body are known.
                if (!members->complete && !(members->enumeration && members->completeBody && concreteType(owner))) return true;
                for (auto ref : members->blocks) {
                    const auto& decl = ast(ref.file).decls[ref.declaration.index].syntax;
                    const auto* type = std::get_if<TypeDecl>(&decl);
                    const auto& body = type ? type->body.members : std::get<EnumDecl>(decl).body.members;
                    for (auto child : body) {
                        if (const auto* wrapper = std::get_if<MemberDecl>(&ast(ref.file).decls[child.index].syntax)) child = wrapper->declaration;
                        if (std::holds_alternative<TraitImplementationDecl>(ast(ref.file).decls[child.index].syntax)) return true;
                    }
                }
            }
            for (const auto& module : index.graph.modules) for (auto ref : module.implementations) {
                const auto& impl = std::get<TraitImplementationDecl>(ast(ref.file).decls[ref.declaration.index].syntax);
                if (impl.target && type(ref.file, *impl.target) == owner) return true;
            }
            return false;
        }

        inline bool collectGenericImplementation(DeclarationRef ref, TypeID target) {
            const auto* referenced = identity(use(ref.file, target));
            if (!referenced) return false;
            auto declaration = *referenced;
            const auto* alias = std::get_if<AliasDecl>(&syntaxOf(declaration));
            if (alias && alias->trait) return false;
            if (alias && !alias->parameters) {
                const auto owner = declarationType(declaration);
                if (!genericDeclaration(owner)) return false;
                declaration = declarationOf(owner);
                alias = std::get_if<AliasDecl>(&syntaxOf(declaration));
            }
            const Site site{declaration.file, declaration.declaration.index};
            const auto pattern = typeParameters.find(site);
            if (pattern == typeParameters.end() && !alias) return false;
            const auto& syntax = ast(ref.file).types[target.index].syntax;
            const auto* named = std::get_if<NamedType>(&syntax);
            const auto* path = std::get_if<PathType>(&syntax);
            const auto* args = named && named->arguments ? &*named->arguments : path && path->segment.arguments ? &*path->segment.arguments : nullptr;
            if (!args || !std::ranges::all_of(args->items, [](const auto& arg) { return std::holds_alternative<ComptimeParameter>(arg); }))
                return false;
            if (alias && alias->parameters) {
                auto& definition = typeAlias(declaration, *alias->parameters);
                if (!definition.parameters) return true;
                auto expanded = *definition.parameters;
                expanded.signature = aliasTarget(declaration, *alias, definition, expanded.parameters, args->at.source);
                if (expanded.signature.index <= inferred.index) return true;
                const auto& targetType = result.table[expanded.signature];
                if (targetType.form != TypeForm::Nominal || targetType.parts.empty() || !targetType.declaration) {
                    fail(args->at.source, "type.trait-target", "A generic implementation must target a parametric type.");
                    return true;
                }
                if (!bindImplementationParameters(ref, *args, expanded)) return true;
                aliasedImplementations[*targetType.declaration].emplace_back(ref, std::move(expanded), &*alias->parameters);
                implementationBodies[*targetType.declaration].push_back(std::get<TraitImplementationDecl>(syntaxOf(ref)).body.at.source);
                return true;
            }
            else {
                if (pattern == typeParameters.end() || !bindImplementationParameters(ref, *args, pattern->second)) return true;
                genericImplementations[site].push_back(ref);
            }
            implementationBodies[site].push_back(std::get<TraitImplementationDecl>(syntaxOf(ref)).body.at.source);
            return true;
        }

        inline bool implementationEnabled(DeclarationRef ref, ID owner) {
            const auto& impl = std::get<TraitImplementationDecl>(ast(ref.file).decls[ref.declaration.index].syntax);
            if (!impl.condition) return true;
            const auto answer = evaluateCondition(ref, impl.condition->expression, result.table.valueType(owner), {}, {});
            markBranch(impl.body.at.source, answer.value_or(false));
            if (!answer) {
                const auto at = impl.condition->at.source;
                if (conditionErrors.emplace(at.file, at.begin, at.file, at.begin).second)
                    fail(at, "type.declaration-condition", "A trait implementation condition must be known at compile time.");
            }
            return answer.value_or(false);
        }

        inline void collectTraits() {
            for (const auto& [file, input] : index.files) {
                for (std::size_t i = 0; i < input->ast.decls.size(); ++i) {
                    const auto& syntax = input->ast.decls[i].syntax;
                    const Site site{file, i};
                    if (const auto* trait = std::get_if<TraitDecl>(&syntax)) {
                        checkTraitNames(file, trait->body);
                        auto& members = traits[site];
                        members.enumeration = true; // Like an enum, a trait has public members by default.
                        members.typeBodies.push_back(trait->body.at.source);
                        NameIndex::addMembers(members, input->ast, trait->body.members);
                        if (trait->parameters) collectParameters(site, *trait->parameters, traitParameters);
                    }
                    else if (const auto* impl = std::get_if<TraitImplementationDecl>(&syntax)) {
                        checkTraitNames(file, impl->body);
                        const auto check = [&](const auto& fn) {
                            const auto reject = [&](const auto& parameter) {
                                if (!parameter.defaults.empty())
                                    fail(parameter.at.source, "type.trait-default", "Declare parameter defaults on the trait, not on its implementation.");
                            };
                            if (fn.comptimeParameters) for (const auto& p : fn.comptimeParameters->items) reject(p);
                            for (const auto& p : fn.parameters.items) reject(p);
                        };
                        for (auto id : impl->body.members) {
                            if (const auto* wrapper = std::get_if<MemberDecl>(&input->ast.decls[id.index].syntax)) id = wrapper->declaration;
                            const auto& member = input->ast.decls[id.index].syntax;
                            if (const auto* fn = std::get_if<FunctionDecl>(&member)) check(*fn);
                            if (const auto* op = std::get_if<OperatorDecl>(&member)) check(*op);
                        }
                    }
                    else if (const auto* alias = std::get_if<AliasDecl>(&syntax); alias && alias->trait && alias->parameters)
                        collectParameters(site, *alias->parameters, traitParameters);
                }
            }
        }

        inline ID traitApplication(FileID file, DeclarationRef ref, const ComptimeArgumentList& args, bool path = false) {
            const Site site{ref.file, ref.declaration.index};
            const auto& node = syntaxOf(ref);
            const auto* trait = std::get_if<TraitDecl>(&node);
            const auto* alias = std::get_if<AliasDecl>(&node);
            const auto& params = trait ? trait->parameters : alias->parameters;
            if (!params) return fail(args.at.source, "type.argument-count", "This trait has no compile-time parameters.");
            collectParameters(site, *params, traitParameters);
            const auto pattern = traitParameters.find(site);
            if (pattern == traitParameters.end()) return deferred;
            std::vector<ID> values(params->items.size(), deferred);
            std::vector<bool> supplied(values.size());
            if (auto issue = checker().explicitArguments(file, args, *params, pattern->second, values, supplied)) return *issue;
            for (std::size_t i = 0; i < values.size(); ++i) {
                if (values[i] == deferred && (params->items[i].pack || !params->items[i].defaults.empty())) values[i] = defaultArgument(*params, pattern->second, values, i);
                if (values[i] == deferred) return path ? missingPathTraitArguments(args.at.source)
                    : fail(args.at.source, "type.deduction-missing", "A trait argument is missing.");
            }
            const auto id = trait && trait->name ?
                result.table.intern({TypeForm::Trait, std::string(interner.text(trait->name->symbol)), values, {}, site})
                : deferred;
            if (collectingImplementations) pendingRequirements.push_back({&*params, values, args.at.source, id});
            else if (!requirements(*params, values, args.at.source)) return error;
            if (alias) {
                if (std::ranges::any_of(params->items, &ComptimeParameter::pack)) {
                    auto& definition = typeAlias(ref, *params);
                    return traitAlias(aliasTarget(ref, *alias, definition, values, args.at.source));
                }
                if (!activeTraitAliases.insert(site).second)
                    return fail(args.at.source, "type.declaration-cycle", "This trait alias depends on itself.");
                const auto target = type(ref.file, alias->target);
                activeTraitAliases.erase(site);
                return traitAlias(substitute(pattern->second, target, values));
            }
            return id == deferred ? error : id;
        }

        inline ID traitOperand(FileID file, TypeOrExpr operand) {
            if (const auto* value = std::get_if<ExprID>(&operand)) {
                const auto& syntax = ast(file).exprs[value->index].syntax;
                if (const auto* group = std::get_if<GroupExpr>(&syntax)) return traitOperand(file, group->expression);
                if (const auto* binary = std::get_if<BinaryExpr>(&syntax)) {
                    const auto op = interner.text(binary->operation);
                    if (op == "|" || op == "&")
                        return combination(op, traitOperand(file, binary->left), traitOperand(file, binary->right));
                }
            }
            return typeArgument(file, operand);
        }

        inline bool satisfies(ID owner, ID constraint) {
            owner = result.table.valueType(owner);
            constraint = result.table.valueType(constraint);
            const auto& shape = result.table[constraint];
            if (shape.form == TypeForm::TraitCombination) {
                const auto a = satisfies(owner, shape.parts[0]);
                if (shape.parts.size() == 1) return a;
                return shape.name == "|" ? a || satisfies(owner, shape.parts[1]) : a && satisfies(owner, shape.parts[1]);
            }
            if (shape.form == TypeForm::Function) {
                const auto& actual = result.table[owner];
                return (actual.form == TypeForm::Closure || actual.form == TypeForm::Function)
                    && actual.parts == shape.parts
                    && actual.transfers == shape.transfers;
            }
            if (shape.form != TypeForm::Trait) return constraint == owner;
            if (result.table[owner].form == TypeForm::TraitSelf) return result.table[owner].parts.front() == constraint;
            return implementation(owner, constraint) != nullptr;
        }

        inline bool requirements(
            const ComptimeParameterList& params,
            const std::vector<ID>& args,
            SourceRange at,
            std::optional<ID> owner = {},
            std::optional<ID> enclosingTrait = {},
            ArgumentFailure* pending = nullptr
        ) {
            if (params.items.size() > args.size()) return true;
            const auto offset = args.size() - params.items.size();
            for (std::size_t i = 0; i < params.items.size(); ++i) {
                const auto argument = runtimeType(args[offset + i]);
                const auto& group = result.table[argument];
                const auto elements = group.form == TypeForm::Pack ? group.parts : std::vector<ID>{argument};
                for (const auto arg : elements) {
                    const auto& param = params.items[i];
                    // Only the implementation can answer constraints about self.
                    // Member lookup inside the body still sees the declaring trait.
                    if (!concreteType(arg) || result.table[arg].form == TypeForm::TraitSelf || !param.name) continue;
                    const auto kind = result.table[arg].form;
                    const bool trait = kind == TypeForm::Trait || kind == TypeForm::TraitCombination;
                    if (param.category) {
                        const auto name = interner.text(*param.category);
                        const auto* members = membersOf(result.table.valueType(arg));
                        if ((name == "trait") == trait && (name != "enum" || (members && members->enumeration))) continue;
                    }
                    else if (param.constraint) {
                        auto constraint = type(param.at.source.file, *param.constraint);
                        if (kind == TypeForm::ValueArgument) continue;
                        GenericFunction pattern;
                        std::vector<ID> values;
                        for (std::size_t j = 0; j < i; ++j) {
                            if (!params.items[j].name) continue;
                            const auto source = params.items[j].name->at.source;
                            if (auto binding = global.bindings.find({source.file, source.begin}); binding != global.bindings.end()) {
                                pattern.parameters.push_back(binding->second);
                                values.push_back(args[offset + j]);
                            }
                        }
                        constraint = runtimeType(specializeMember(substitute(pattern, constraint, values), owner, enclosingTrait));
                        if (!concreteType(constraint) || satisfies(arg, constraint)) continue;
                    }
                    else continue;
                    argumentFailure(at, {&param, arg}, pending);
                    return false;
                }
            }
            return true;
        }

        inline ID traitQuery(FileID file, ExprID id, const TraitQueryExpr& query, ExpressionUse context) {
            auto constraint = traitOperand(file, query.trait);
            auto& info = record(file, id);
            ID owner = deferred;
            if (const auto* expr = std::get_if<ExprID>(&query.subject); expr && !namesType(file, *expr)) {
                owner = checker().expression(file, *expr, fixedType(deferred), false, context == ExpressionUse::Projection ? context : ExpressionUse::Value);
                info.traitReceiver = *expr;
            }
            else owner = typeArgument(file, query.subject);
            if (owner == error || constraint == error) return error;
            if (!concreteType(constraint) || !concreteType(owner)) return deferred;
            const auto isTrait = [&](ID value) {
                const auto form = result.table[value].form;
                return form == TypeForm::Trait || form == TypeForm::TraitCombination;
            };
            if (isTrait(owner) && !isTrait(constraint)) std::swap(owner, constraint);
            owner = result.table.valueType(owner);
            // Queries inspect the implementing type, but the receiver and the
            // method signature keep the abstract self type of the default body.
            if (!validatingDefault() || result.table[owner].form != TypeForm::TraitSelf)
                info.constantBits = satisfies(runtimeType(owner), runtimeType(constraint));
            if (result.table[constraint].form != TypeForm::Trait) return result.table.primitive("bool");
            return result.table.intern({TypeForm::TraitImplementation, "trait implementation", {owner, constraint}, {}, result.table[constraint].declaration});
        }

        inline void indexOutOfLineImplementation(DeclarationRef ref, TypeID target) {
            const auto& nodes = ast(ref.file).types;
            const auto* syntax = &nodes[target.index].syntax;
            while (const auto* group = std::get_if<GroupType>(syntax)) syntax = &nodes[group->type.index].syntax;
            const auto* qualifier = std::get_if<QualifierType>(syntax);
            const auto writtenMutable = qualifier && interner.text(qualifier->qualifier) == "!";
            if (!writtenMutable && collectGenericImplementation(ref, target)) return;
            const auto owner = writtenMutable ? deferred : type(ref.file, target);
            if (writtenMutable || owner != result.table.valueType(owner)) {
                fail(
                    nodes[target.index].source,
                    "type.trait-mutable-target",
                    "A trait implementation target must be written without an outermost `!`.",
                    "Use the type without the outermost `!`."
                );
                return;
            }
            indexImplementation(ref, owner);
        }

        inline void indexImplementation(DeclarationRef ref, ID owner, bool specialized = false, const GenericFunction* pattern = nullptr, const std::vector<ID>& arguments = {}) {
            if (!concreteType(owner)) return;
            const auto& impl = std::get<TraitImplementationDecl>(syntaxOf(ref));
            if (impl.trait.empty() || !impl.trait.back().name) return;
            const auto& segment = impl.trait.back();
            const auto at = segment.name->at.source;
            const auto& uses = names.at(ref.file).uses;
            const auto name = std::ranges::find_if(uses, [&](const NameUse& u) { return u.range.begin == at.begin && identityOf(u.target); });
            if (name == uses.end()) return;
            const auto target = *identityOf(name->target);
            const auto& node = syntaxOf(target);
            if (!std::holds_alternative<TraitDecl>(node) && !std::holds_alternative<AliasDecl>(node)) {
                fail(at, "type.trait", "An implementation must name a trait.");
                return;
            }
            auto identity = segment.arguments ? traitApplication(ref.file, target, *segment.arguments) : declarationType(target);
            if (pattern) identity = substitute(*pattern, identity, arguments);
            if (specialized) identity = specializeType(owner, identity);
            if (result.table[identity].form != TypeForm::Trait) {
                if (identity != error) fail(at, "type.trait", "An implementation needs one concrete trait.");
                return;
            }
            const auto trait = declarationOf(identity);
            const auto module = index.graph.files.at(ref.file).module;
            const auto& type = result.table[owner];
            if (
                !impl.inlineImplementation
                && module != index.graph.files.at(trait.file).module
                && (!type.declaration || module != index.graph.files.at(type.declaration->first).module)
            )
                fail(at, "type.trait-module", "An implementation belongs in the module of the trait or of the type.");
            if (!specialized) checkImplementationInterface(segment, owner, identity);
            auto& entry = implementations[owner].emplace_back(ImplementedTrait{trait, identity, ref, at});
            const auto& members = traits.at(*result.table[identity].declaration);
            for (auto op : members.operators)
                if (operatorDecl(op).body) entry.defaults.push_back(op);
            NameIndex::TypeMembers definitions;
            NameIndex::addMembers(definitions, ast(ref.file), impl.body.members);
            entry.operators = std::move(definitions.operators);
            for (const auto& [symbol, member] : definitions.names)
                if (member.kind == "method") entry.methods.emplace(symbol, *identityOf(member));
            if (!specialized) {
                if (!impl.inlineImplementation && type.form == TypeForm::Nominal && type.declaration)
                    implementationBodies[*type.declaration].push_back(impl.body.at.source);
                implementationOwners.emplace(Site{ref.file, ref.declaration.index}, owner);
                for (auto op : entry.operators) implementationOwners.emplace(Site{op.file, op.declaration.index}, owner);
            }
        }

        inline const std::vector<ImplementedTrait>* implementationsFor(ID owner) {
            owner = result.table.valueType(owner);
            const auto* members = membersOf(owner);
            if (members && concreteType(owner) && indexedSpecializations.insert(owner).second) {
                if (!result.table[owner].parts.empty()) {
                    for (auto impl : members->implementations) indexImplementation(impl, owner, true);
                    const auto site = *result.table[owner].declaration;
                    if (auto found = genericImplementations.find(site); found != genericImplementations.end())
                        for (auto impl : found->second) indexImplementation(impl, owner, true);
                    if (auto found = aliasedImplementations.find(site); found != aliasedImplementations.end())
                        for (const auto& impl : found->second) {
                            const auto& pattern = impl.pattern;
                            std::vector<ID> arguments(pattern.parameters.size(), deferred);
                            const std::vector<bool> fixed(arguments.size());
                            if (pattern.match(result.table, pattern.signature, owner, arguments, fixed) != GenericFunction::Match::Success
                                || std::ranges::any_of(arguments, [&](ID value) { return !concreteType(value); })) continue;
                            ArgumentFailure ignored;
                            const auto at = ast(impl.implementation.file).decls[impl.implementation.declaration.index].source;
                            if (!requirements(*impl.parameters, arguments, at, {}, {}, &ignored)) continue;
                            for (std::size_t i = 0; i < arguments.size(); ++i)
                                implementationArguments[owner].emplace(pattern.parameters[i], arguments[i]);
                            indexImplementation(impl.implementation, owner, true, &pattern, arguments);
                        }
                }
                if (members->enumeration && !members->blocks.empty()) {
                    const auto ref = members->blocks.front();
                    const auto& en = std::get<EnumDecl>(syntaxOf(ref));
                    if (en.trait) addForwarding(owner, ref.file, *en.trait, specializeType(owner, type(ref.file, *en.trait)));
                }
            }
            const auto it = implementations.find(owner);
            return it == implementations.end() ? nullptr : &it->second;
        }

        inline const ImplementedTrait* implementation(ID owner, ID trait) {
            if (const auto* entries = implementationsFor(owner))
                for (const auto& item : *entries)
                    if (item.identity == trait && (item.forwarded || implementationEnabled(item.implementation, owner))) return &item;
            return nullptr;
        }

        inline ID traitSignature(DeclarationRef ref, ID owner, std::optional<ID> trait, const std::vector<ID>& arguments = {}, TypedExpression* call = nullptr) {
            const auto& syntax = syntaxOf(ref);
            const auto* fn = std::get_if<FunctionDecl>(&syntax);
            const auto* op = std::get_if<OperatorDecl>(&syntax);
            const auto returns = fn ? std::optional{fn->result} : op->result ? op->result : op->operation.conversion;
            if (!returns) return deferred;
            const auto& params = fn ? fn->comptimeParameters : op->comptimeParameters;
            FunctionInstance frame{ast(ref.file).decls[ref.declaration.index].source, ref.declaration, {}, {}, {}};
            frame.owner = owner;
            frame.trait = trait;
            auto* caller = std::exchange(current, &frame);
            auto scope = std::exchange(local, {});
            if (params) for (std::size_t i = 0; i < params->items.size() && i < arguments.size(); ++i)
                    bind(params->items[i].name, fixedType(arguments[i]));
            auto sig = signature(ref.file, *returns, fn ? fn->parameters : op->parameters, TypeForm::Closure, owner);
            if (fn && call && sig.index > inferred.index) {
                call->traitDefaults.clear();
                const auto& parts = result.table[sig].parts;
                for (std::size_t i = 0; i < fn->parameters.items.size(); ++i) {
                    const auto& p = fn->parameters.items[i];
                    if (p.defaults.empty()) continue;
                    const auto actual = parts[i + 1];
                    const auto value = checkDefault(ref.file, p.defaults.front(), {actual, p.type ? writtenPattern(ref.file, *p.type, actual) : ownerPattern(owner)});
                    if (value == error) sig = error;
                    else if (value.index > inferred.index) call->traitDefaults.emplace_back(i, value);
                }
            }
            current = caller;
            local = std::move(scope);
            return sig;
        }

        inline ID requirementType(DeclarationRef field, ID owner, ID trait) {
            FunctionInstance frame{ast(field.file).decls[field.declaration.index].source, field.declaration, {}, {}, {}};
            frame.owner = owner;
            frame.trait = trait;
            auto* caller = std::exchange(current, &frame);
            auto scope = std::exchange(local, {});
            const auto id = type(field.file, std::get<FieldRequirementDecl>(syntaxOf(field)).type);
            current = caller;
            local = std::move(scope);
            return id;
        }

        // Self has the trait's capabilities even when its representation is already known.
        inline ID traitSelf(ID trait) {
            return result.table.intern({TypeForm::TraitSelf, "type(self)", {trait}});
        }

        inline ID runtimeType(ID type) {
            if (!current || !current->defaultMethod || validatingDefault()) return type;
            return substitute(GenericFunction{{}, {traitSelf(*current->trait)}}, type, {*current->owner});
        }

        inline void defaultBody(DeclarationRef method, const std::vector<ID>& arguments) {
            const auto trait = *current->trait;
            auto sig = traitSignature(method, traitSelf(trait), trait, arguments);
            if (const auto* fn = std::get_if<FunctionDecl>(&syntaxOf(method)); fn && runtimePacks(fn->parameters)) {
                if (current->signature.index <= inferred.index) return;
                auto shape = result.table[current->signature];
                if (!fn->parameters.items.empty() && fn->parameters.items.front().receiver)
                    shape.parts[1] = bindingType(traitSelf(trait), fn->parameters.items.front().mutableReceiver);
                sig = result.table.intern(std::move(shape));
            }
            if (sig.index <= inferred.index) return;
            const auto& params = methodParameters(method);
            if (params)
                for (std::size_t i = 0; i < params->items.size() && i < arguments.size(); ++i) bind(params->items[i].name, fixedType(arguments[i]));
            const auto& parts = result.table[sig].parts;
            if (const auto* fn = std::get_if<FunctionDecl>(&syntaxOf(method))) checker().callableBody(method.file, *fn, parts);
            else checker().callableBody(method.file, operatorDecl(method), parts);
        }

        inline void validateDefaults() {
            for (const auto& [site, members] : traits) {
                const DeclarationRef ref{site.first, DeclID{site.second}};
                auto trait = declarationType(ref);
                if (trait == deferred) {
                    const auto pattern = traitParameters.find(site);
                    const auto& decl = std::get<TraitDecl>(syntaxOf(ref));
                    if (pattern == traitParameters.end() || !decl.name) continue;
                    // Member types can depend on unknown type arguments. Value
                    // parameters retain their declared type for default arguments.
                    auto arguments = pattern->second.parameters;
                    for (auto& arg : arguments) if (result.table[arg].form == TypeForm::Parameter) arg = deferred;
                    trait = result.table.intern({TypeForm::Trait, std::string(interner.text(decl.name->symbol)), std::move(arguments), {}, site});
                }
                const auto check = [&](DeclarationRef method) {
                    const auto at = ast(method.file).decls[method.declaration.index].source;
                    if (dependsOnParameter(at)) return;
                    FunctionInstance frame{at, method.declaration, {}, {}, {}};
                    frame.owner = traitSelf(trait);
                    frame.trait = trait;
                    frame.defaultMethod = true;
                    current = &frame;
                    defaultBody(method, {});
                    current = nullptr;
                    local = {};
                };
                for (const auto& [name, member] : members.names)
                    if (member.kind == "method") check(*identityOf(member));
                for (auto op : members.operators) if (operatorDecl(op).body) check(op);
            }
        }

        // Materialize the already checked body for MIR. Member choices are never
        // looked up on the concrete type, including for indirect uses of self.
        inline void specializeDefault(FunctionInstance& instance) {
            const auto& ops = traits.at(*result.table[*instance.trait].declaration).operators;
            const auto* impl = implementation(*instance.owner, *instance.trait);
            for (auto& binding : instance.declarations) binding.type = runtimeType(binding.type);
            for (auto& [id, stmt] : instance.statements) {
                stmt.type = runtimeType(stmt.type);
                if (stmt.iterator) stmt.iterator = runtimeType(*stmt.iterator);
                for (auto& part : stmt.itemConversions) part.target = runtimeType(part.target);
            }
            for (auto& [id, expr] : instance.expressions) {
                expr.type = runtimeType(expr.type);
                expr.expected = runtimeType(expr.expected);
                if (expr.layoutType) expr.layoutType = runtimeType(*expr.layoutType);
                if (expr.unwrapBindingPayload) expr.unwrapBindingPayload = runtimeType(*expr.unwrapBindingPayload);
                if (expr.traitOwner) expr.traitOwner = runtimeType(*expr.traitOwner);
                if (expr.trait) expr.trait = runtimeType(*expr.trait);
                if (expr.pathOwner) expr.pathOwner = runtimeType(*expr.pathOwner);
                if (expr.constantValue) expr.constantValue = runtimeType(*expr.constantValue);
                for (auto& part : expr.conversions) part.target = runtimeType(part.target);
                for (auto& [offset, shorthand] : expr.shorthands) {
                    shorthand.type = runtimeType(shorthand.type);
                    for (auto& part : shorthand.conversions) part.target = runtimeType(part.target);
                }
                for (auto& pattern : expr.patterns) pattern.payload = runtimeType(pattern.payload);
                const auto bindOperator = [&](std::optional<DeclarationRef>& op, std::optional<std::size_t>& selected) {
                    if (!impl || !op || selected || !std::ranges::any_of(ops, [&](auto candidate) { return candidate == *op; })) return;
                    const auto target = traitMethod(*instance.owner, *impl, *op, ast(instance.source.file).exprs[id].source);
                    if (!target) return;
                    op = target->declaration;
                    // Different instantiations of one trait may share an operator declaration and owner.
                    selected = target->instance;
                };
                bindOperator(expr.target, expr.instance);
                bindOperator(expr.equalityOperator, expr.equalityInstance);
                bindOperator(expr.iterationOperator, expr.iterationInstance);
            }
        }

        inline std::optional<TraitTarget> traitMethod(
            ID owner,
            const ImplementedTrait& impl,
            DeclarationRef requirement,
            SourceRange at,
            const std::vector<ID>& args = {},
            ID concreteSignature = deferred,
            const std::vector<std::size_t>& parameterSlots = {}
        ) {
            owner = result.table.valueType(owner);
            if (rejectedTypes.contains(impl.identity) || rejectedTypes.contains(owner)) return {};
            const auto* fn = std::get_if<FunctionDecl>(&syntaxOf(requirement));
            auto ref = requirement;
            if (fn) {
                if (!fn->name) return {};
                const auto found = impl.methods.find(fn->name->symbol);
                if (found != impl.methods.end()) ref = found->second;
                else if (!fn->body && !impl.forwarded) return {};
            }
            else if (!impl.forwarded) {
                const auto found = implementingOperator(requirement, owner, impl);
                if (found) ref = *found;
                else if (!operatorDecl(requirement).body) return {};
            }
            const auto& params = methodParameters(ref);
            if ((params ? params->items.size() : 0) != args.size()) return {};
            const auto sig = concreteSignature != deferred ? concreteSignature : traitSignature(ref, owner, impl.identity, args);
            if (sig.index <= inferred.index) return {};
            std::vector<ID> key{owner, impl.identity};
            key.insert(key.end(), args.begin(), args.end());
            auto id = functionInstance(at, ref, key, sig, owner, parameterSlots);
            if (!id) return {};
            auto& instance = result.instances[*id];
            instance.trait = impl.identity;
            instance.defaultMethod = ref == requirement;
            if (impl.forwarded && !result.forwarding.contains(*id)) {
                auto& targets = result.forwarding[*id];
                for (auto block : membersOf(owner)->blocks) {
                    const auto& en = std::get<EnumDecl>(syntaxOf(block));
                    for (const auto& item : en.body.variants) {
                        const auto* variant = std::get_if<Variant>(&item);
                        if (!variant || !variant->name) continue;
                        auto& target = targets.emplace_back();
                        if (!variant->payload) continue;
                        const auto payload = specializeType(owner, type(block.file, *variant->payload));
                        if (const auto* implementation = this->implementation(payload, impl.identity)) {
                            const auto signature = fn && concreteSignature != deferred && runtimePacks(fn->parameters)
                                ? dispatchSignature(concreteSignature, payload, fn->parameters.items.front().mutableReceiver) : deferred;
                            target = traitMethod(payload, *implementation, requirement, at, args, signature, parameterSlots);
                        }
                    }
                }
            }
            return TraitTarget{ref, *id};
        }

        inline std::optional<DeclarationRef> implementingOperator(DeclarationRef requirement, ID owner, const ImplementedTrait& impl) {
            const auto& op = operatorDecl(requirement);
            const auto name = op.operation.spelling ? interner.text(*op.operation.spelling) : std::string_view{};
            const auto receiver = !op.parameters.items.empty() && op.parameters.items.front().receiver ? 0u : 1u;
            const auto conversion = op.operation.conversion ? conversionTarget(requirement, owner, impl.identity) : deferred;
            return findOperator(impl.operators, name, op.parameters.items.size(), receiver, conversion, owner, impl.identity);
        }

        inline std::optional<GenericFunction> methodPattern(DeclarationRef ref) {
            const auto& params = methodParameters(ref);
            if (!params) return GenericFunction{};
            return parameterPattern({ref.file, ref.declaration.index}, *params);
        }

        inline bool matchingSignature(DeclarationRef requirement, DeclarationRef definition, ID owner, ID trait) {
            if (const auto* expected = std::get_if<FunctionDecl>(&syntaxOf(requirement))) {
                const auto& actual = std::get<FunctionDecl>(syntaxOf(definition));
                if (!std::ranges::equal(expected->parameters.items, actual.parameters.items, {}, &Parameter::pack, &Parameter::pack)) return false;
            }
            const auto& declared = methodParameters(requirement);
            const auto& supplied = methodParameters(definition);
            if (declared.has_value() != supplied.has_value()) return false;
            if (declared && declared->items.size() != supplied->items.size()) return false;
            const auto expected = methodPattern(requirement);
            const auto actual = methodPattern(definition);
            if (!expected || !actual) return true; // Parameter packs are checked when pack expansion is available.
            if (declared) for (std::size_t i = 0; i < declared->items.size(); ++i) {
                const auto& a = declared->items[i];
                const auto& b = supplied->items[i];
                if (a.category != b.category || a.constraint.has_value() != b.constraint.has_value() || a.pack != b.pack) return false;
                if (!a.constraint) continue;
                auto want = type(requirement.file, *a.constraint);
                const auto& shape = result.table[trait];
                if (!shape.parts.empty()) want = substitute(traitParameters.at(*shape.declaration), want, shape.parts);
                const auto got = specializeType(owner, type(definition.file, *b.constraint));
                // Compare dependent constraints after renaming the method parameters by position.
                if (want != substitute(*actual, got, expected->parameters)) return false;
            }
            return traitSignature(requirement, owner, trait, expected->parameters) == traitSignature(definition, owner, trait, expected->parameters);
        }

        inline void validateImplementations(ID owner) {
            if (owner != result.table.valueType(owner)) return;
            const auto* entries = implementationsFor(owner);
            if (!entries) return;
            const auto* concrete = membersOf(owner);
            std::set<ID> seen;
            for (const auto& impl : *entries) {
                if (!impl.forwarded && !implementationEnabled(impl.implementation, owner)) continue;
                if (rejectedTypes.contains(owner) || !permittedComponents(impl.identity, impl.at)) continue;
                // Aliases and generic owners may have substituted previously
                // unknown arguments since the implementation was indexed.
                const auto& params = std::get<TraitDecl>(syntaxOf(impl.trait)).parameters;
                if (params && !requirements(*params, result.table[impl.identity].parts, impl.at)) continue;
                if (!seen.insert(impl.identity).second) {
                    const auto at = impl.forwarded ? std::ranges::find(*entries, impl.identity, &ImplementedTrait::identity)->at : impl.at;
                    fail(at, "type.duplicate-implementation", "This type already implements " + diagnosticCode(result.table.spelling(impl.identity)) + ".");
                    continue;
                }
                const auto& members = traits.at(*result.table[impl.identity].declaration);
                for (auto field : members.fields) {
                    const auto& requirement = std::get<FieldRequirementDecl>(syntaxOf(field));
                    if (!requirement.name) continue;
                    const auto name = requirement.name->symbol;
                    const auto wanted = requirementType(field, owner, impl.identity);
                    if (concrete && !concrete->enumeration) {
                        const auto it = concrete->names.find(name);
                        if (
                            it != concrete->names.end()
                            && it->second.kind == "field"
                            && specializeType(owner, declarationType(*identityOf(it->second))) == wanted
                        ) continue;
                    }
                    fail(
                        impl.at,
                        "type.trait-field",
                        "Expected the field " + diagnosticCode(interner.text(name)) + " with exact type " + diagnosticCode(result.table.spelling(wanted)) + "."
                    );
                }
                if (impl.forwarded) {
                    for (auto ref : concrete->blocks) for (const auto& item : std::get<EnumDecl>(syntaxOf(ref)).body.variants) {
                        const auto* v = std::get_if<Variant>(&item);
                        if (!v || !v->name) continue;
                        if (v->payload) {
                            const auto payload = specializeType(owner, type(ref.file, *v->payload));
                            if (!satisfies(payload, impl.identity))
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
                for (const auto& [name, method] : impl.methods) {
                    const auto declared = members.names.find(name);
                    const auto& fn = std::get<FunctionDecl>(syntaxOf(method));
                    if (declared == members.names.end() || declared->second.kind != "method")
                        fail(fn.name->at.source, "type.trait-member", "The trait does not declare this method.");
                }
                for (const auto& [name, member] : members.names) {
                    if (member.kind != "method") continue;
                    const auto requirement = *identityOf(member);
                    const auto& fn = std::get<FunctionDecl>(syntaxOf(requirement));
                    const auto word = std::string(interner.text(name));
                    const auto def = impl.methods.find(name);
                    if (impl.forwarded) {
                        if (fn.parameters.items.empty() || !fn.parameters.items.front().receiver || mentionsSelf(requirement))
                            fail(impl.at, "type.trait-forward", "Cannot forward " + diagnosticCode(word) + ". It needs a receiver and cannot use `type(self)` elsewhere.");
                        continue;
                    }
                    if (def == impl.methods.end() && !fn.body) {
                        fail(impl.at, "type.trait-required", "The required method " + diagnosticCode(word) + " is missing.");
                        continue;
                    }
                    if (def != impl.methods.end()) {
                        const auto& supplied = std::get<FunctionDecl>(syntaxOf(def->second));
                        if (
                            !matchingSignature(requirement, def->second, owner, impl.identity)
                            || (
                                !fn.parameters.items.empty()
                                && !supplied.parameters.items.empty()
                                && fn.parameters.items.front().receiver != supplied.parameters.items.front().receiver
                            )
                        ) {
                            fail(supplied.name->at.source, "type.trait-signature", "The method signature does not match the trait.");
                            continue;
                        }
                    }
                    if (!fn.comptimeParameters && !runtimePacks(fn.parameters)) traitMethod(owner, impl, requirement, impl.at);
                }
                if (!impl.forwarded) validateTraitOperators(owner, impl, members);
            }
        }

        inline void validateTraitOperators(ID owner, const ImplementedTrait& impl, const NameIndex::TypeMembers& members) {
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
            for (auto ref : members.operators)
                if (!operatorDecl(ref).body && !matching(ref, impl.operators))
                    fail(impl.at, "type.trait-required", "A required operator is missing.");
            for (auto ref : impl.operators) {
                const auto declared = matching(ref, members.operators);
                const auto at = operatorDecl(ref).operation.at.source;
                if (!declared) fail(at, "type.trait-member", "The trait does not declare this operator.");
                else if (!matchingSignature(*declared, ref, owner, impl.identity))
                    fail(at, "type.trait-signature", "The operator signature does not match the trait.");
            }
        }

        inline ID traitMember(TypedExpression& checked, const SpelledName& name, ID owner, ID trait, bool bound, bool dynamic = false) {
            const auto& members = traits.at(*result.table[trait].declaration);
            const auto at = name.at.source;
            const auto it = members.names.find(name.symbol);
            if (it == members.names.end()) return fail(at, "type.unknown-member", "This trait does not declare the requested member.");
            const auto ref = *identityOf(it->second);
            const auto concrete = runtimeType(owner);
            const auto* impl = owner == deferred || owner == trait || validatingDefault() ? nullptr : implementation(concrete, runtimeType(trait));
            if (owner != deferred && owner != trait && !impl && !validatingDefault())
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
                    const auto& layout = dispatchLayout(*result.table[trait].declaration);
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
            if (bound) {
                if (fn.parameters.items.empty() || !fn.parameters.items.front().receiver)
                    return fail(at, "type.static-receiver", "This function needs a declaration path.");
                const auto& self = fn.parameters.items.front();
                checked.receiver = self.transfer ? "~self" : self.mutableReceiver ? "self!" : "self";
            }
            checked.traitDeclaration = ref;
            if (owner == deferred) return deferred;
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
            if (entries) for (const auto& entry : *entries) {
                const auto& members = traits.at(*result.table[entry.identity].declaration).names;
                const auto it = members.find(name.symbol);
                if (it == members.end() || it->second.kind != "method") continue;
                if (!traitVisible(name.at.source, entry.identity)) {
                    hidden = &entry;
                    continue;
                }
                if (!entry.forwarded && !implementationEnabled(entry.implementation, owner)) continue;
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
            if (!concreteType(owner) || (members && !members->completeBody)) return deferred;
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
                if (!help.empty())
                    return fail(name.at.source, "type.unknown-member", "Trait " + diagnosticCode(traitName) + " is outside this file's scope.",
                        std::move(help), {{typeDeclarationSite(trait), "Trait declared here"}});
            }
            return fail(name.at.source, "type.unknown-member", "This type does not declare the requested member.", privateTypeHelp(owner));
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
                if (op.operation.spelling && interner.text(*op.operation.spelling) == name) return ref;
                if (
                    op.operation.conversion
                    && conversion != deferred
                    && (trait == deferred ? type(ref.file, *op.operation.conversion) : conversionTarget(ref, owner, trait)) == conversion
                ) return ref;
            }
            return {};
        }

        inline std::optional<DeclarationRef> ownOperator(ID owner, std::string_view name, std::size_t count = 1, std::size_t receiver = 0, ID conversion = deferred) {
            const auto* members = membersOf(owner);
            return members ? findOperator(members->operators, name, count, receiver, conversion) : std::nullopt;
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

        inline void validateIndex(DeclarationRef ref, ID owner, ID sig) {
            const auto& op = operatorDecl(ref);
            if (!op.operation.spelling || sig.index <= inferred.index) return;
            const auto name = interner.text(*op.operation.spelling);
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
                || parts[2] != parameter
                || !op.parameters.items.front().receiver
                || op.parameters.items.front().mutableReceiver != mut
                || op.parameters.items.front().transfer
            ) {
                fail(at, "type.index-signature", "Expected the appropriate `self` receiver and a " + diagnosticCode(result.table.spelling(parameter)) + " parameter.");
                return;
            }
            const auto& returned = result.table[parts.front()];
            if (
                returned.form != (slice ? TypeForm::Slice : TypeForm::Pointer)
                || (mut && result.table[returned.parts.front()].form != TypeForm::Mutable)
            ) {
                fail(
                    at,
                    "type.index-result",
                    slice ?
                        "A slicing operator must return a slice with the required mutability."
                        : "An indexing operator must return a non-nullable pointer with the required mutability."
                );
                return;
            }
            if (!mut) return;
            if (auto read = ownOperator(owner, slice ? "[..]" : "[]", 2, 0)) {
                const auto readSig = operatorSignature(*read, owner);
                if (readSig.index <= inferred.index) return;
                const auto& other = result.table[result.table[readSig].parts.front()];
                if (other.form == returned.form && result.table.valueType(other.parts.front()) != result.table.valueType(returned.parts.front()))
                    fail(at, "type.index-result", "Read and write operators must agree on the element type.");
            }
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
                if (!impl.forwarded && !implementationEnabled(impl.implementation, owner)) continue;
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
                if (const auto* m = membersOf(owner); m && m->enumeration) return result.table[enumTag(*m)].name != "void";
                return number
                    || t.name == "bool"
                    || t.form == TypeForm::Array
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
            const auto value = evaluateCondition(ref, op.condition->expression, owner, op.comptimeParameters, args);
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
                if ((trait ? impl.identity != *trait : !traitVisible(at, impl.identity)) || (!impl.forwarded && !implementationEnabled(impl.implementation, owner))) continue;
                auto ref = findOperator(impl.operators, op, count, receiver, conversion, owner, impl.identity);
                if (!ref) ref = findOperator(impl.defaults, op, count, receiver, conversion, owner, impl.identity);
                if (ref) {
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
            const ExpansionFrame* operandFrame = nullptr
        ) {
            const auto ref = *match.ref;
            const auto& op = operatorDecl(ref);
            const auto spelling = op.operation.spelling ? interner.text(*op.operation.spelling) : std::string_view{};
            const bool iteration = spelling == "in" || spelling == "in!";
            if (!op.comptimeParameters) {
                if (explicitArgs) return fail(explicitArgs->at.source, "type.argument-count", "This operator has no compile-time parameters.");
                if (op.condition && (iteration || spelling == "==" || spelling == "<" || spelling == ">")
                    && result.table[owner].form != TypeForm::TraitSelf && concreteType(owner)) {
                    const auto sig = traitSignature(ref, owner, match.trait);
                    if (sig.index <= inferred.index) return sig;
                    const auto at = ast(file).exprs[id.index].source;
                    const auto concrete = runtimeType(owner);
                    const std::vector args{concrete};
                    const bool enabled = iteration ? permits(ref, op.condition, {}, {}, args, concrete, at)
                        : permitsComparisonOperator(ref, concrete, args, at, probe);
                    if (!enabled) return error;
                    if (match.trait) {
                        const auto* impl = implementation(concrete, runtimeType(*match.trait));
                        if (!impl) return fail(at, "type.trait-missing", "This type does not implement the requested trait.");
                        const auto& operators = traits.at(*result.table[impl->identity].declaration).operators;
                        const auto requirement = findOperator(operators, spelling, op.parameters.items.size(), receiver, deferred, concrete, impl->identity);
                        if (!requirement) return error;
                        const auto target = traitMethod(concrete, *impl, *requirement, at);
                        if (!target) return error;
                        match.ref = target->declaration;
                        match.instance = target->instance;
                    }
                    else match.instance = functionInstance(at, ref, args, runtimeType(sig), concrete);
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
            if (explicitArgs) {
                if (auto issue = checker().explicitArguments(file, *explicitArgs, params, *pattern, types, deduction.fixed, owner, match.trait, &deduction.pending, &deduction.argumentPatterns))
                    return *issue;
            }
            if (operand) {
                const auto other = result.table.valueType(parts[receiver ? 1 : 2]);
                const auto kind = actual == deferred ? argumentKind(file, *operand) : ArgumentKind::Typed;
                const bool indexed = op.operation.spelling && interner.text(*op.operation.spelling).starts_with('[');
                deduction.inputs.push_back({
                    *operand,
                    other,
                    kind,
                    indexed ? ExpressionUse::Index : ExpressionUse::Value,
                    actual == deferred ? std::nullopt : std::optional{actual},
                    operandFrame
                });
            }
            const auto signature = checker().deduceSignature(file, id, fixedType(deferred), deduction, DeductionMode::Final, {}, owner, match.trait,
                rejected, expectedClosure, rejected ? SignatureUse::OperatorCandidate : SignatureUse::Call);
            if (signature.index <= inferred.index) return signature;
            if (!requirements(params, types, at, owner, match.trait, rejected)) return rejected ? deferred : error;
            if (validatingDefault()) return signature;
            const auto concrete = runtimeType(owner);
            for (auto& arg : types) arg = runtimeType(arg);
            if (match.trait) {
                const auto* impl = implementation(concrete, runtimeType(*match.trait));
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
                match.instance = functionInstance(at, ref, types, runtimeType(signature), concrete);
                if (!match.instance) return error;
            }
            return signature;
        }

        inline std::optional<ID> operatorExpression(FileID file, ExprID id, std::string_view op, ID owner) {
            const auto at = ast(file).exprs[id.index].source;
            if (result.table[owner].form == TypeForm::TraitImplementation)
                return fail(at, "type.operator-operand", "A trait implementation object cannot be an operator operand.");
            auto match = lookupOperator(at, owner, op, 1, 0);
            if (match.ambiguous) return fail(at, "type.ambiguous-operator", "More than one visible trait supplies this operator form.");
            if (!match.ref) return {};
            ArgumentFailure rejected;
            const auto sig = selectOperator(file, id, match, owner, 0, {}, deferred, &rejected);
            if (rejected.parameter) return argumentFailure(at, rejected);
            if (sig == error) return error;
            if (sig.index <= inferred.index) return {};
            record(file, id).target = match.ref;
            record(file, id).instance = match.instance;
            return result.table[sig].parts.front();
        }

        inline std::string_view dispatchRestriction(DeclarationRef ref) const {
            const auto& syntax = syntaxOf(ref);
            if (std::holds_alternative<FieldRequirementDecl>(syntax))
                return mentionsSelf(ref) ? "The field type depends on `type(self)`." : "";
            const auto& fn = std::get<FunctionDecl>(syntax);
            if (fn.parameters.items.empty() || !fn.parameters.items.front().receiver)
                return "A static function has no receiver.";
            if (fn.parameters.items.front().transfer)
                return "A trait pointer cannot transfer ownership of its pointee.";
            if (fn.comptimeParameters) return "The method has compile-time parameters of its own.";
            if (mentionsSelf(ref)) return "The method signature depends on `type(self)`.";
            return {};
        }

        inline const DispatchLayout& dispatchLayout(Site trait) {
            auto [entry, inserted] = dispatchLayouts.try_emplace(trait);
            auto& layout = entry->second;
            if (!inserted) return layout;
            const auto& members = traits.at(trait);
            const auto add = [&](DeclarationRef ref) {
                if (dispatchRestriction(ref).empty()) layout.slots.push_back(ref);
            };
            for (auto ref : members.fields) add(ref);
            layout.fields = layout.slots.size();
            for (const auto& [name, member] : members.names)
                if (member.kind == "method") {
                    const auto ref = *identityOf(member);
                    if (!runtimePacks(std::get<FunctionDecl>(syntaxOf(ref)).parameters)) add(ref);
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
            return dispatchLayout(*result.table[trait].declaration).slots.size() + index;
        }

        // A runtime pack has a different native signature for each distribution.
        // Every implementation of this trait uses the same slot for that signature.
        inline void completePackedDispatch() {
            if (packedDispatch.empty()) return;
            for (auto& [key, table] : result.dispatchTables) {
                const auto [owner, trait] = key;
                const auto entries = packedDispatch.find(trait);
                if (entries == packedDispatch.end() || failedDispatchTables.contains(key)) continue;
                const auto& layout = dispatchLayout(*result.table[trait].declaration);
                const auto first = table.fields.size() + table.methods.size() - layout.slots.size();
                if (first == entries->second.size()) continue;
                const auto* impl = implementation(owner, trait);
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

        inline bool dispatchTable(ID owner, ID trait, SourceRange at) {
            if (result.table[owner].form == TypeForm::TraitSelf) {
                if (validatingDefault()) return true;
                owner = runtimeType(owner);
                trait = runtimeType(trait);
            }
            const auto key = std::pair{owner, trait};
            if (result.dispatchTables.contains(key)) return true;
            const auto* impl = implementation(owner, trait);
            if (!impl) return false;
            const auto& layout = dispatchLayout(*result.table[trait].declaration);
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

        inline ID indexOperatorSignature(FileID file, ExprID id, OperatorMatch& match, ID owner, ExprID index, ID argument) {
            if (!checkingDefinitions || concreteType(owner) || result.table[owner].form == TypeForm::TraitSelf)
                return selectOperator(file, id, match, owner, 0, index, argument);
            const auto& op = operatorDecl(*match.ref);
            if (match.trait || op.condition || op.comptimeParameters || !op.result) return deferred;
            return specializeType(owner, memberSignature(*match.ref, *op.result, op.parameters, owner));
        }

        // An index used as a receiver is typed before we know whether the
        // member needs self!. Propagate the final access through fields and
        // nested indices without checking the index expressions again.
        inline bool projectionAccess(FileID file, ExprID id, bool mut) {
            for (;;) {
                id = ungroup(file, id);
                const auto& node = ast(file).exprs[id.index];
                if (const auto* member = std::get_if<MemberExpr>(&node.syntax)) {
                    if (member->dereference) return true;
                    id = member->operand;
                    continue;
                }
                if (std::holds_alternative<TraitQueryExpr>(node.syntax)) {
                    const auto receiver = record(file, id).traitReceiver;
                    if (!receiver) return true;
                    id = *receiver;
                    continue;
                }
                const auto* index = std::get_if<IndexExpr>(&node.syntax);
                if (!index) return true;
                auto& checked = record(file, id);
                const auto owner = record(file, index->operand).type;
                const auto form = result.table[owner].form;
                if (form == TypeForm::Pointer || form == TypeForm::Slice) mut = false;
                if (checked.target && checked.type.index > inferred.index) {
                    const auto& params = operatorDecl(*checked.target).parameters.items;
                    if (params.empty()) return false;
                    const bool selected = params.front().mutableReceiver;
                    if (checked.rangeType != deferred) mut = selected;
                    else if (mut != selected) {
                        auto match = lookupOperator(node.source, owner, mut ? "[]!" : "[]", 2, 0);
                        if (!match.ref) {
                            if (match.ambiguous) fail(node.source, "type.ambiguous-operator", "More than one visible trait supplies this indexing operator.");
                            else fail(node.source, "type.index", "This value has no matching index operator.");
                            return false;
                        }
                        const auto sig = indexOperatorSignature(file, id, match, owner, index->index, result.table.primitive("usize"));
                        if (sig.index <= inferred.index) return false;
                        checked.target = match.ref;
                        checked.instance = match.instance;
                    }
                    checked.provisionalIndex = false;
                }
                id = index->operand;
            }
        }

        inline bool mutableStorage(FileID file, ExprID id) {
            id = ungroup(file, id);
            const auto& node = ast(file).exprs[id.index];
            if (category(file, id) == ValueCategory::Prvalue) return true;
            if (const auto* fold = std::get_if<FoldExpr>(&node.syntax); fold && record(file, id).foldPatterns.size() == 1) {
                if (const auto* operand = std::get_if<ExprID>(&fold->operand)) {
                    const ExpansionFrame frame{record(file, id).foldPatterns.front()};
                    return inExpansion(frame, [&] { return mutableStorage(file, *operand); });
                }
            }
            if (const auto* member = std::get_if<MemberExpr>(&node.syntax); member && !member->dereference) return mutableStorage(file, member->operand);
            if (const auto* index = std::get_if<IndexExpr>(&node.syntax)) {
                if (const auto selected = record(file, id).packElement) {
                    const auto pack = packBinding(operandName(file, index->operand), true);
                    return result.table[pack].form == TypeForm::Pack && result.table[result.table[pack].parts[*selected]].form == TypeForm::Mutable;
                }
                const auto& container = result.table[record(file, index->operand).type];
                if (container.form == TypeForm::Array) return mutableStorage(file, index->operand);
                if (container.form == TypeForm::Slice || container.form == TypeForm::Pointer) return result.table[container.parts.front()].form == TypeForm::Mutable;
                if (auto target = record(file, id).target) {
                    const auto& params = operatorDecl(*target).parameters.items;
                    return !params.empty() && params.front().mutableReceiver;
                }
            }
            if (const auto* name = use(file, id)) {
                if (selectedPackElement(*name)) return result.table[packBinding(name)].form == TypeForm::Mutable;
                if (const auto* ref = identity(name)) return result.table[declarationType(*ref)].form == TypeForm::Mutable;
                if (name->target.binding) {
                    const auto at = *name->target.binding;
                    auto& bindings = scope(at).bindings;
                    auto it = bindings.find({at.file, at.begin});
                    return it != bindings.end() && result.table[it->second].form == TypeForm::Mutable;
                }
            }
            return false;
        }

        inline ID enumTag(const NameIndex::TypeMembers& members) {
            for (auto ref : members.blocks) {
                const auto& decl = std::get<EnumDecl>(ast(ref.file).decls[ref.declaration.index].syntax);
                if (decl.tagType) return type(ref.file, *decl.tagType);
            }
            return inferred;
        }

        inline ID memberType(FileID file, ExprID id, ID owner, const MemberExpr& member) {
            if (owner == error || result.table[owner].name == "^") return owner;
            if (!member.member.name || owner == deferred) return deferred;
            const auto& name = *member.member.name;
            auto& checked = record(file, id);
            if (member.dereference) {
                if (result.table[owner].form != TypeForm::Pointer) return fail(name.at.source, "type.member-pointer", "The `->` operator requires a non-nullable pointer.");
                owner = result.table.valueType(result.table[owner].parts.front());
            }
            const auto& shape = result.table[owner];
            if (floatingType(owner) && interner.text(name.symbol) == "toBits") {
                checked.receiver = "self";
                checked.builtin = "toBits";
                return callableType({TypeForm::Closure, {}, {floatBitsType(owner)}});
            }
            if (shape.form == TypeForm::TraitImplementation) {
                checked.traitReceiver = record(file, ungroup(file, member.operand)).traitReceiver;
                if (!checked.traitReceiver) return fail(name.at.source, "type.trait-receiver", "A method or field needs an instance.");
                return traitMember(checked, name, shape.parts[0], shape.parts[1], true);
            }
            if (shape.form == TypeForm::Trait) return traitMember(checked, name, owner, owner, true, member.dereference);
            if (shape.form == TypeForm::TraitSelf) return traitMember(checked, name, owner, shape.parts.front(), true);
            if (shape.form == TypeForm::Range || shape.form == TypeForm::InclusiveRange) {
                const auto word = interner.text(name.symbol);
                if (word == "start" || word == "end") {
                    checked.builtin = word;
                    return shape.parts.front();
                }
            }
            if (shape.form == TypeForm::Slice) {
                auto word = interner.text(name.symbol);
                ID value = deferred;
                if (word == "len") value = result.table.primitive("usize");
                else if (word == "ptr") value = result.table.wrap(TypeForm::Pointer, shape.parts.front());
                if (value != deferred) {
                    checked.receiver = "self";
                    checked.builtin = word;
                    return callableType({TypeForm::Closure, {}, {value}});
                }
            }
            const auto* members = membersOf(owner);
            if (!members) return fallbackMethod(checked, name, owner);
            const auto it = members->names.find(name.symbol);
            if (it == members->names.end()) return fallbackMethod(checked, name, owner);
            const auto* ref = identityOf(it->second);
            if (!ref) return deferred;
            checked.target = *ref;
            if (it->second.kind == "variant") {
                if (enumTag(*members) != result.table.primitive("void")) return fail(name.at.source, "type.payload-access", "Only an untagged enum exposes its payload as a member.");
                const auto& decl = std::get<EnumDecl>(ast(ref->file).decls[ref->declaration.index].syntax);
                const auto& item = std::get<Variant>(decl.body.variants[ref->declarator]);
                return item.payload ? specializeType(owner, type(ref->file, *item.payload), item.at.source) : error;
            }
            if (!memberVisible(*members, name.symbol, name.at.source)) return fail(name.at.source, "type.private-field", "This member is private here.");
            if (it->second.kind == "method") {
                const auto& fn = std::get<FunctionDecl>(ast(ref->file).decls[ref->declaration.index].syntax);
                if (fn.parameters.items.empty() || !fn.parameters.items.front().receiver)
                    return fail(name.at.source, "type.static-receiver", "Call a static member through its type path.");
                const auto& self = fn.parameters.items.front();
                checked.receiver = self.transfer ? "~self" : self.mutableReceiver ? "self!" : "self";
            }
            if (it->second.kind == "method" && !shape.parts.empty()) {
                const auto& fn = std::get<FunctionDecl>(ast(ref->file).decls[ref->declaration.index].syntax);
                if (fn.comptimeParameters || runtimePacks(fn.parameters) || (!checkingDefinitions && !concreteType(owner))) return deferred;
                return instantiateMethod(file, id, ast(file).exprs[id.index].source, *ref, fn, owner);
            }
            if (it->second.kind == "field") return specializeType(owner, declarationType(*ref), fieldBinding(*ref).at.source);
            return specializeType(owner, declarationType(*ref));
        }

        inline ID checkDefault(FileID file, ExprID id, Expected context) {
            const auto expected = context.type;
            const auto at = ast(file).exprs[id.index].source;
            const Site site{file, at.begin};
            const auto first = result.diagnostics.size();
            const bool contextual = !concreteType(expected);
            const auto want = contextual ? deferred : expected;
            DefaultEvaluation evaluation{at};
            auto* outer = std::exchange(evaluatingDefault, &evaluation);
            const auto actual = constantExpression(file, id, {want, context.pattern});
            evaluatingDefault = outer;

            const auto inside = [&](const Diagnostic& d) {
                return d.severity == DiagnosticSeverity::Error && file == d.range.file && at.begin <= d.range.begin && d.range.end <= at.end;
            };
            auto begin = result.diagnostics.begin() + first;
            // A generic target may be needed to type the initializer (e.g. T x = {}).
            // Its concrete instance will supply the missing context.
            if (evaluation.pendingCondition || (contextual && (actual == error || (actual == deferred && !checker().runtimeInput(file, id))))) {
                result.diagnostics.erase(std::remove_if(begin, result.diagnostics.end(), inside), result.diagnostics.end());
                return deferred;
            }
            if (actual == error || std::any_of(begin, result.diagnostics.end(), inside)) {
                defaultDiagnostics.erase(site);
                if (!defaultErrors.insert(site).second)
                    result.diagnostics.erase(std::remove_if(begin, result.diagnostics.end(), inside), result.diagnostics.end());
                return error;
            }

            const auto value = knownValue(file, id, want);
            if (value == deferred && checker().pendingConstant(file, id)) return deferred;
            if (value != deferred && !needsRelocation(value)) return value;
            if (std::ranges::any_of(names.at(file).diagnostics, inside)) return error;
            if (value != deferred && !evaluation.address) evaluation.address = at;
            return rejectDefault(at, evaluation.address);
        }

        inline std::optional<DependentExpression> dependentExpression(FileID file, ExprID bound, bool symbolic = false) {
            const auto at = ast(file).exprs[bound.index].source;
            DependentExpression expression{file, bound.index, {}};
            bool dependent = false;
            const auto& uses = parameterUses.at(file);
            auto first = std::ranges::lower_bound(uses, at.begin, {}, [](const NameUse* name) { return name->range.begin; });
            for (; first != uses.end() && (*first)->range.begin < at.end; ++first) {
                const auto& name = **first;
                if (name.range.end > at.end || (constantSlot && name.declarator && constantSlot != name.declarator)) continue;
                const auto where = *name.target.binding;
                if (where.file != file || (at.begin <= where.begin && where.begin < at.end)) continue;
                const auto& bindings = symbolic ? global.bindings : lexicalBindings(name);
                const auto param = bindings.find({file, where.begin});
                if (param == bindings.end()) continue;
                const auto argument = symbolic ? param->second : specializeBinding(param->second, name.range);
                expression.bindings.emplace(where.begin, argument);
                dependent |= !concreteType(argument);
            }
            if (!dependent) return {};
            return expression;
        }

        // A dependent default normally waits for substitution. An unconditional
        // runtime input can already be evaluated without a concrete target type.
        inline void checkGenericDefault(FileID file, ExprID expr, ID expected) {
            if (expected == error) return;
            if (dependsOnParameter(ast(file).exprs[expr.index].source) && !checker().runtimeInput(file, expr)) return;
            checkDefault(file, expr, fixedType(expected));
        }

        inline void checkGenericSignature(FileID file, const FunctionDecl& function) {
            const auto& tree = ast(file);
            if (const auto hole = callableTypeHole(tree, function.result, interner, true)) rejectCallableType(*hole);
            for (const auto& param : function.parameters.items) {
                if (!param.type) continue;
                if (const auto hole = callableTypeHole(tree, *param.type, interner, false)) {
                    rejectCallableType(*hole);
                    continue;
                }
                if (param.defaults.empty()) continue;
                const auto previous = std::exchange(readingPackPattern, param.pack);
                const auto expected = type(file, *param.type);
                readingPackPattern = previous;
                for (auto expr : param.defaults) checkGenericDefault(file, expr, expected);
            }
        }

        inline ID fieldDefault(DeclarationRef ref, ID owner, ID element) {
            const auto& field = fieldBinding(ref);
            if (result.table[element].name == "void") return result.table.valueArgument(element, 0);
            if (!field.initializer || !concreteType(element)) return deferred;
            const auto expr = *field.initializer;
            const auto at = ast(ref.file).exprs[expr.index].source;
            const bool dependent = dependsOnParameter(at) || !concreteType(declarationType(ref));
            if (dependent && !concreteType(owner)) return deferred;
            const auto key = std::tuple{dependent ? owner : deferred, ref.file, expr.index};
            const auto [cached, inserted] = fieldDefaultValues.try_emplace(key, deferred);
            if (!inserted) return cached->second;
            if (!evaluatingDefaults.emplace(at.file, at.begin).second)
                return cached->second = fail(at, "type.declaration-cycle", "This field depends on its own default.");

            checkEvaluation(at);
            // Keep specialized expression records for lowering, including any lambda bodies.
            auto callerScope = std::exchange(local, {});
            constantCallers.push_back({current, currentID, &callerScope});
            current = nullptr;
            if (dependent) {
                currentID = result.instances.size();
                result.fieldDefaultInstances.emplace(key, currentID);
                current = &result.instances.emplace_back(FunctionInstance{at, ref.declaration, result.table[owner].parts, element, {}});
                current->owner = owner;
            }
            cached->second = checkDefault(ref.file, expr, {element, declarationType(ref)});
            current = constantCallers.back().instance;
            currentID = constantCallers.back().id;
            constantCallers.pop_back();
            local = std::move(callerScope);
            evaluatingDefaults.erase({at.file, at.begin});
            return cached->second;
        }

        inline std::optional<LayoutMembers> layoutMembers(ID id) {
            const auto* members = membersOf(id);
            if (!members || !members->completeBody) return {};
            LayoutMembers shape;
            if (members->enumeration) {
                if (!result.enums.contains(id)) for (auto ref : members->blocks)
                    checkEnum(ref, std::get<EnumDecl>(ast(ref.file).decls[ref.declaration.index].syntax), id);
                const auto found = result.enums.find(id);
                if (found == result.enums.end()) return {};
                shape.tag = found->second.tag;
                for (const auto& [site, payload] : found->second.payloadTypes) shape.elements.push_back(payload);
            }
            else for (auto field : members->fields) shape.elements.push_back(specializeType(id, declarationType(field)));
            return shape;
        }

        inline bool namesType(FileID file, ExprID expr) {
            const auto& syntax = ast(file).exprs[expr.index].syntax;
            if (std::holds_alternative<TypeOperandExpr>(syntax)) return true;
            if (const auto* group = std::get_if<GroupExpr>(&syntax)) return namesType(file, group->expression);
            if (const auto* postfix = std::get_if<PostfixExpr>(&syntax); postfix && interner.text(postfix->operation) == "!")
                return namesType(file, postfix->operand);
            if (const auto* call = std::get_if<CallExpr>(&syntax)) return namesType(file, call->callee);
            if (const auto* index = std::get_if<IndexExpr>(&syntax); index && !index->slice) return namesType(file, index->operand);
            const auto* target = use(file, expr);
            if (target && target->target.kind == "reflection" && target->name) {
                const auto item = interner.text(*target->name);
                if (
                    item == "size"
                    || item == "align"
                    || item == "is_array"
                    || item == "is_compound"
                    || item == "len"
                    || item == "index"
                    || item == "tag_of"
                    || item == "dup_auto"
                    || item == "dup_void"
                ) return false;
            }
            return target
                && (
                    target->target.kind == "TypeDecl"
                    || target->target.kind == "EnumDecl"
                    || target->target.kind == "AliasDecl"
                    || target->target.kind == "alias"
                    || target->target.kind == "CKeywordType"
                    || target->target.kind == "TraitDecl"
                    || (target->target.kind == "comptime-parameter" && valueBinding(target) == deferred)
                    || namesTypePack(*target)
                    || target->target.kind == "reflection"
                    || (target->target.status == NameStatus::Builtin && target->name && detail::isPrimitiveTypeName(interner.text(*target->name)))
                );
        }

        inline ID valueFold(FileID file, ExprID id, const FoldExpr& fold, Expected expected, ExpressionUse context) {
            const auto at = ast(file).exprs[id.index].source;
            const auto before = result.diagnostics.size();
            const auto frames = expand(at);
            if (!frames) return result.diagnostics.size() == before ? deferred : error;
            const auto* operand = std::get_if<ExprID>(&fold.operand);
            if (!operand)
                return fail(at, "type.fold-kind", "A value fold requires a value pattern.");
            if (frames->empty()) {
                const auto site = current && current->callSite ? *current->callSite : at;
                return fail(site, "type.pack-fold", "A fold requires at least one pack element.", {},
                    site == at ? std::vector<DiagnosticRelated>{} : std::vector<DiagnosticRelated>{{at, "Empty fold pattern"}});
            }
            auto& paths = record(file, id).foldPatterns;
            paths.clear();
            for (const auto& frame : *frames) paths.push_back(frame.path);
            TypedExpression last;
            ID combined = deferred;
            if (frames->size() == 1) {
                combined = inExpansion(frames->front(), [&] {
                    const auto value = checker().expression(file, *operand, expected, false, context);
                    last = record(file, *operand);
                    record(file, *operand).conversions.clear();
                    return value;
                });
            } else {
                const auto op = interner.text(fold.operation);
                for (std::size_t i = 1; i < frames->size(); ++i) {
                    combined = inExpansion((*frames)[i], [&] {
                        auto& step = record(file, id);
                        step = {};
                        const auto left = i == 1 ? *operand : id;
                        const auto value = checker().binaryType(file, id, left, *operand, op,
                            i == 1 ? std::nullopt : std::optional{combined}, &(*frames)[i - 1]);
                        step.type = value;
                        last = step;
                        return value;
                    });
                    if (combined == error || combined == deferred) return combined;
                }
            }
            auto& checked = record(file, id);
            checked.constantBits = last.constantBits;
            checked.constantValue = last.constantValue;
            checked.unevaluatedConstant = last.unevaluatedConstant;
            return combined;
        }

        inline ID combinationFold(FileID file, ExprID id, const FoldExpr& fold) {
            const auto at = ast(file).exprs[id.index].source;
            const auto before = result.diagnostics.size();
            const auto frames = expand(at);
            if (!frames) return result.diagnostics.size() == before ? deferred : error;
            if (frames->empty())
                return fail(at, "type.pack-fold", "A fold requires at least one pack element.");
            const auto op = interner.text(fold.operation);
            if (op != "|" && op != "&") return fail(at, "type.fold-kind", "A trait fold uses `|` or `&`.");
            ID combined = deferred;
            bool first = true;
            for (const auto& frame : *frames) {
                const auto element = inExpansion(frame, [&] { return typeArgument(file, fold.operand); });
                if (element == error || element == deferred) return element;
                combined = first ? element : combination(op, combined, element);
                first = false;
            }
            return combined;
        }

        inline std::optional<std::size_t> functionInstance(SourceRange site, DeclarationRef ref, const std::vector<ID>& args, ID signature, std::optional<ID> owner,
            const std::vector<std::size_t>& parameterSlots = {}) {
            if ((owner && !permittedComponents(*owner, site)) || !permittedComponents(signature, site)) return {};
            const auto& declaration = syntaxOf(ref);
            if (const auto* fn = std::get_if<FunctionDecl>(&declaration)) {
                if (!permits(ref, fn->condition, fn->name, fn->comptimeParameters, args, owner, site)) return {};
            }
            else if (const auto* op = std::get_if<OperatorDecl>(&declaration); op && op->condition) {
                if (!permits(ref, op->condition, {}, op->comptimeParameters, args, owner, site)) return {};
            }
            auto instanceArguments = args;
            if (const auto* fn = std::get_if<FunctionDecl>(&declaration); fn && runtimePacks(fn->parameters)) {
                const auto& shape = result.table[signature];
                std::vector<std::vector<ID>> groups(fn->parameters.items.size());
                for (std::size_t i = 0; i < parameterSlots.size(); ++i)
                    groups[parameterSlots[i]].push_back(shape.parts[i + 1]);
                for (std::size_t i = 0; i < groups.size(); ++i)
                    if (fn->parameters.items[i].pack) instanceArguments.push_back(result.table.pack(std::move(groups[i])));
            }
            const auto key = std::make_pair(Site{ref.file, ref.declaration.index}, std::move(instanceArguments));
            auto found = instanceIDs.find(key);
            if (found == instanceIDs.end()) {
                std::optional<std::size_t> parent;
                if (current && currentID < result.instances.size() && current == &result.instances[currentID] && current->contains(site)) parent = currentID;
                std::size_t recursiveDepth = 1;
                for (auto ancestor = parent; ancestor; ancestor = result.instances[*ancestor].parent) {
                    const auto& caller = result.instances[*ancestor];
                    if (caller.source.file != ref.file || caller.declaration != ref.declaration) continue;
                    recursiveDepth += caller.recursiveDepth;
                    if (recursiveDepth > maxInstantiationDepth) {
                        fail(depthDiagnostic(site));
                        return {};
                    }
                    break;
                }
                countInstance(site);
                found = instanceIDs.emplace(key, result.instances.size()).first;
                result.instances.push_back({ast(ref.file).decls[ref.declaration.index].source, ref.declaration, args, signature, parent});
                result.instances.back().recursiveDepth = recursiveDepth;
                result.instances.back().parameterSlots = parameterSlots;
                result.instances.back().owner = owner;
                instanceUses.emplace(found->second, site);
            }
            return found->second;
        }

        inline bool validateMemberAlias(ID owner, FileID file, TypeID id) {
            const auto at = ast(file).types[id.index].source;
            if (result.table[owner].parts.empty() || !concreteType(owner) || !usesTypeAlias(at)) return true;
            FunctionInstance evaluation{at, {}, {}, {}, {}};
            evaluation.owner = owner;
            auto* caller = std::exchange(current, &evaluation);
            auto callerScope = std::exchange(local, {});
            constantCallers.push_back({caller, currentID, &callerScope});
            const auto value = type(file, id);
            constantCallers.pop_back();
            local = std::move(callerScope);
            current = caller;
            return value != error;
        }

        inline void checkLayout(ID value, std::set<ID>& inspected, std::set<ID>& visiting) {
            const auto* members = membersOf(value);
            if (!members || !members->completeBody || inspected.contains(value)) return;
            visiting.insert(value);
            const auto inspect = [&](this const auto& self, ID child, SourceRange at) -> void {
                child = result.table.valueType(child);
                const auto& shape = result.table[child];
                if (shape.form == TypeForm::Array) {
                    if (shape.length != 0) self(shape.parts.front(), at);
                    return;
                }
                if (shape.form == TypeForm::Closure) {
                    for (auto capture : shape.captures) self(capture, at);
                    return;
                }
                if (shape.form != TypeForm::Nominal || rejectedTypes.contains(child)) return;
                if (std::ranges::any_of(visiting, [&](ID parent) {
                    return parent == child || (shape.declaration == result.table[parent].declaration && !hasTypeArgument(parent, child));
                })) {
                    fail(at, "type.recursive-layout", "This field, payload or capture would make the value contain itself.");
                    return;
                }
                checkLayout(child, inspected, visiting);
            };
            std::set<std::size_t> fieldNames;
            for (auto field : members->fields) {
                const auto& item = fieldBinding(field);
                if (result.table[value].parts.empty() && item.name && !fieldNames.insert(item.name->symbol.index).second)
                    fail(item.name->at.source, "type.duplicate-field", "This field name is already declared.");
                const auto id = std::get<FieldDecl>(syntaxOf(field)).type;
                if (validateMemberAlias(value, field.file, id))
                    inspect(specializeType(value, declarationType(field), item.at.source), item.at.source);
            }
            if (members->enumeration) for (const auto& [name, target] : members->names) {
                if (target.kind != "variant") continue;
                const auto ref = *identityOf(target);
                const auto& variant = variantItem(ref);
                if (variant.payload && validateMemberAlias(value, ref.file, *variant.payload))
                    inspect(specializeType(value, type(ref.file, *variant.payload), variant.at.source), variant.at.source);
            }
            visiting.erase(value);
            inspected.insert(value);
        }

        inline void checkEnum(DeclarationRef declaration, const EnumDecl& decl, ID enumType) {
            const auto file = declaration.file;
            const auto* members = membersOf(enumType);
            if (!members || !members->completeBody || decl.body.variants.empty() || result.enums.contains(enumType)) return;
            const auto tag = enumTag(*members);
            auto& layout = result.enums[enumType];
            layout.tag = tag;
            const bool untagged = result.table[tag].name == "void";
            if (!untagged && tag != inferred && !result.table[tag].name.starts_with('u')) {
                if (decl.tagType) fail(ast(file).types[decl.tagType->index].source, "type.enum-tag", "An enum tag must be unsigned or `void`.");
                return;
            }
            const unsigned width = tag == inferred || untagged ? 64 : TypeTable::width(result.table[tag].name);
            if (!width) return;
            const auto max = IntegerValue{width, false}.mask();
            std::set<std::uint64_t> used;
            std::optional<std::uint64_t> next{0};
            bool overflow = false;
            std::optional<SourceRange> second;
            std::size_t successes = 0;
            bool failing = false;
            for (std::size_t i = 0; i < decl.body.variants.size(); ++i) {
                const auto& entry = decl.body.variants[i];
                const auto* item = std::get_if<Variant>(&entry);
                if (!item) {
                    failing = true;
                    if (successes != 1) fail(second.value_or(std::get<FailureSection>(entry).at.source), "type.enum-success", "A failure section requires exactly one success variant.");
                    continue;
                }
                if (!failing && ++successes == 2) second = item->at.source;
                if (item->payload) layout.payloadTypes[{file, item->payload->index}] = specializeType(enumType, type(file, *item->payload), item->at.source);
                if (untagged) {
                    if (!item->payload || item->tag || failing) fail(item->at.source, "type.untagged-variant", "An untagged variant requires a payload and cannot have a discriminant or be a failure.");
                    continue;
                }
                if (item->tag) {
                    overflow = false;
                    next.reset();
                    const auto t = checker().expression(file, *item->tag, fixedType(tag == inferred ? deferred : tag));
                    if (t == error || t == deferred) { next.reset(); continue; }
                    if (!result.table[t].name.starts_with('u')) { fail(item->at.source, "type.enum-tag", "A discriminant must be unsigned."); continue; }
                    next = record(file, *item->tag).constantBits;
                    if (!next) { fail(item->at.source, "type.enum-constant", "A discriminant must be compile-time known."); continue; }
                }
                if (!next) {
                    if (overflow) fail(item->at.source, "type.enum-overflow", "The discriminant exceeds the tag range.");
                    continue;
                }
                if (!used.insert(*next).second) fail(item->at.source, "type.enum-discriminant", "Another variant has the same discriminant.");
                layout.discriminants.emplace_back(DeclarationRef{file, declaration.declaration, i}, *next);
                overflow = *next == max;
                if (overflow) next.reset();
                else ++*next;
            }
            if (tag == inferred && !used.empty()) {
                const auto largest = *used.rbegin();
                for (const auto bits : {8u, 16u, 32u, 64u}) {
                    if (largest > IntegerValue{bits, false}.mask()) continue;
                    layout.tag = result.table.primitive("u" + std::to_string(bits));
                    break;
                }
            }
        }

        inline ID leastVisibleType(ID type, std::map<ID, ID>& visited) {
            const auto [memo, fresh] = visited.emplace(type, type);
            if (!fresh || typeVisibility(type) == Visibility::Private) return memo->second;
            const auto& shape = result.table[type];
            if (shape.form == TypeForm::AliasDeclaration) {
                const auto ref = declarationOf(type);
                const auto& alias = std::get<AliasDecl>(syntaxOf(ref));
                auto& definition = typeAlias(ref, *alias.parameters);
                if (definition.parameters) {
                    const auto at = ast(ref.file).types[alias.target.index].source;
                    return memo->second = leastVisibleType(aliasTarget(ref, alias, definition, definition.parameters->parameters, at), visited);
                }
            }
            auto least = type;
            auto check = [&](ID part) {
                const auto candidate = leastVisibleType(part, visited);
                if (typeVisibility(candidate) < typeVisibility(least)) least = candidate;
            };
            for (auto part : shape.parts) check(part);
            for (auto capture : shape.captures) check(capture);
            return memo->second = least;
        }

        inline void interfaceType(Visibility visibility, ID type, SourceRange at, std::string_view owner = "This declaration") {
            std::map<ID, ID> visited;
            const auto least = leastVisibleType(type, visited);
            const auto level = typeVisibility(least);
            if (level >= visibility) return;
            const auto declaration = declarationOf(least);
            const auto& uses = names.at(at.file).uses;
            if (const auto use = std::ranges::find_if(uses, [&](const NameUse& use) {
                const auto* ref = identityOf(use.target);
                return at.begin <= use.range.begin && use.range.end <= at.end && ref && *ref == declaration;
            }); use != uses.end()) at = use->range;
            if (!reportedInterfaces.insert(at).second) return;
            const auto name = result.table[least].name;
            fail(at, "type.interface-visibility", std::string(owner) + " is " + std::string(visibilityName(visibility))
                + ", but " + diagnosticCode(name) + " is " + std::string(visibilityName(level)) + ".",
                "Increase the visibility of " + diagnosticCode(name) + " or lower the visibility of the declaration.",
                {{typeDeclarationSite(declaration), "Type or trait declared here"}});
        }

        inline void writtenInterfaceType(FileID file, Visibility visibility, std::optional<TypeID> written, bool pack = false) {
            if (!written) return;
            const auto previous = std::exchange(readingPackPattern, pack);
            const auto resolved = type(file, *written);
            readingPackPattern = previous;
            interfaceType(visibility, resolved, ast(file).types[written->index].source);
        }

        inline void interfaceParameters(FileID file, Visibility visibility, const std::optional<ComptimeParameterList>& parameters) {
            if (!parameters) return;
            for (const auto& parameter : parameters->items) {
                writtenInterfaceType(file, visibility, parameter.constraint);
                if (!parameter.category) continue;
                const auto category = interner.text(*parameter.category);
                if (category != "type" && category != "enum" && category != "trait") continue;
                for (const auto& operand : parameter.defaults) {
                    const auto at = std::visit([&](auto id) {
                        if constexpr (std::is_same_v<decltype(id), TypeID>) return ast(file).types[id.index].source;
                        else return ast(file).exprs[id.index].source;
                    }, operand);
                    interfaceType(visibility, category == "trait" ? traitOperand(file, operand) : typeArgument(file, operand), at);
                }
            }
        }

        inline void memberInterfaces(FileID file, Visibility visibility, const std::vector<DeclID>& members, bool defaultPublic) {
            bool section = defaultPublic;
            for (auto id : members) {
                bool shared = section;
                if (const auto* wrapper = std::get_if<MemberDecl>(&ast(file).decls[id.index].syntax)) {
                    if (wrapper->visibility) shared = interner.text(*wrapper->visibility) == "public";
                    id = wrapper->declaration;
                }
                const auto& syntax = ast(file).decls[id.index].syntax;
                if (const auto* specifier = std::get_if<VisibilityDecl>(&syntax)) {
                    section = specifier->visibility && interner.text(*specifier->visibility) == "public";
                }
                else if (shared || std::holds_alternative<OperatorDecl>(syntax)) checkInterface({file, id}, visibility);
            }
        }

        inline void checkInterface(DeclarationRef ref, Visibility visibility) {
            if (visibility == Visibility::Private || index.cImports.translatedFiles.contains(ref.file)) return;
            const auto file = ref.file;
            const auto& syntax = syntaxOf(ref);
            if (const auto* fn = std::get_if<FunctionDecl>(&syntax)) {
                interfaceParameters(file, visibility, fn->comptimeParameters);
                writtenInterfaceType(file, visibility, fn->result);
                for (const auto& param : fn->parameters.items) writtenInterfaceType(file, visibility, param.type, param.pack);
            }
            else if (const auto* op = std::get_if<OperatorDecl>(&syntax)) {
                if (op->comptimeParameters) parameterPattern({file, ref.declaration.index}, *op->comptimeParameters);
                interfaceParameters(file, visibility, op->comptimeParameters);
                writtenInterfaceType(file, visibility, op->result ? op->result : op->operation.conversion);
                for (const auto& param : op->parameters.items) writtenInterfaceType(file, visibility, param.type, param.pack);
            }
            else if (const auto* vars = std::get_if<VariableDecl>(&syntax)) {
                for (std::size_t i = 0; i < vars->declarators.size(); ++i) {
                    const auto& item = vars->declarators[i];
                    if (item.comptimeParameters) parameterPattern({file, ref.declaration.index}, *item.comptimeParameters);
                    interfaceParameters(file, visibility, item.comptimeParameters);
                    const auto written = type(file, vars->type);
                    if (result.table.valueType(written) == inferred && item.name) {
                        if (!item.comptimeParameters) interfaceType(visibility, declarationType({file, ref.declaration, i}), item.name->at.source);
                        else checkInferredConstantInterface({file, ref.declaration, i}, item, visibility);
                    }
                    else writtenInterfaceType(file, visibility, vars->type);
                }
            }
            else if (const auto* field = std::get_if<FieldDecl>(&syntax)) {
                writtenInterfaceType(file, visibility, field->type);
            }
            else if (const auto* field = std::get_if<FieldRequirementDecl>(&syntax)) {
                writtenInterfaceType(file, visibility, field->type);
            }
            else if (const auto* alias = std::get_if<AliasDecl>(&syntax)) {
                interfaceParameters(file, visibility, alias->parameters);
                if (alias->parameters && !alias->trait) {
                    auto& definition = typeAlias(ref, *alias->parameters);
                    if (definition.parameters) {
                        const auto at = ast(file).types[alias->target.index].source;
                        interfaceType(visibility, aliasTarget(ref, *alias, definition, definition.parameters->parameters, at), at);
                    }
                }
                else if (alias->parameters) writtenInterfaceType(file, visibility, alias->target);
                else interfaceType(visibility, declarationType(ref), ast(file).types[alias->target.index].source);
            }
            else if (const auto* record = std::get_if<TypeDecl>(&syntax)) {
                interfaceParameters(file, visibility, record->parameters);
                memberInterfaces(file, visibility, record->body.members, false);
            }
            else if (const auto* enumeration = std::get_if<EnumDecl>(&syntax)) {
                interfaceParameters(file, visibility, enumeration->parameters);
                writtenInterfaceType(file, visibility, enumeration->trait);
                writtenInterfaceType(file, visibility, enumeration->tagType);
                for (const auto& item : enumeration->body.variants)
                    if (const auto* variant = std::get_if<Variant>(&item)) writtenInterfaceType(file, visibility, variant->payload);
                memberInterfaces(file, visibility, enumeration->body.members, true);
            }
            else if (const auto* trait = std::get_if<TraitDecl>(&syntax)) {
                interfaceParameters(file, visibility, trait->parameters);
                memberInterfaces(file, visibility, trait->body.members, true);
            }
        }

        inline void checkInferredConstantInterface(DeclarationRef ref, const Declarator& item, Visibility visibility) {
            const auto at = item.name->at.source;
            // Infer the definition's type with symbolic comptime parameters. The
            // caller's actual arguments never participate in this interface check.
            auto diagnostic = checker().checkingTrial([&](Derived& trial) -> std::optional<Diagnostic> {
                trial.constantSlot = ref.declarator;
                const auto inferredType = trial.constantExpression(ref.file, item.initializer, fixedType(inferred));
                const auto before = trial.result.diagnostics.size();
                trial.interfaceType(visibility, inferredType, at);
                if (trial.result.diagnostics.size() == before) return {};
                return trial.result.diagnostics.back();
            });
            if (diagnostic && reportedInterfaces.insert(at).second) fail(std::move(*diagnostic));
        }

        inline void checkGenericImplementationInterface(DeclarationRef ref, ID owner) {
            if (typeVisibility(owner) == Visibility::Private) return;
            const auto& impl = std::get<TraitImplementationDecl>(syntaxOf(ref));
            if (impl.trait.empty() || !impl.trait.back().name) return;
            const auto& segment = impl.trait.back();
            const auto& uses = names.at(ref.file).uses;
            const auto use = std::ranges::find(uses, segment.name->at.source, &NameUse::range);
            if (use == uses.end()) return;
            const auto* trait = identityOf(use->target);
            if (!trait) return;
            const auto& syntax = syntaxOf(*trait);
            if (!std::holds_alternative<TraitDecl>(syntax) && !std::holds_alternative<AliasDecl>(syntax)) return;
            const auto identity = segment.arguments ? traitApplication(ref.file, *trait, *segment.arguments) : declarationType(*trait);
            checkImplementationInterface(segment, owner, identity);
        }

        inline void checkInterfaces() {
            for (const auto& [site, visibility] : index.graph.visibility)
                checkInterface({site.first, DeclID{site.second}}, visibility);
            for (const auto& [site, members] : index.members) {
                if (!typeParameters.contains(site)) continue;
                const DeclarationRef type{site.first, DeclID{site.second}};
                const auto& syntax = syntaxOf(type);
                const auto* record = std::get_if<TypeDecl>(&syntax);
                const auto& name = record ? record->name : std::get<EnumDecl>(syntax).name;
                if (!name) continue;
                const auto owner = nominal(type, *name);
                for (auto impl : members.implementations) checkGenericImplementationInterface(impl, owner);
                if (auto found = genericImplementations.find(site); found != genericImplementations.end())
                    for (auto impl : found->second) checkGenericImplementationInterface(impl, owner);
            }
            for (const auto& [site, refs] : aliasedImplementations)
                for (const auto& impl : refs) checkGenericImplementationInterface(impl.implementation, impl.pattern.signature);
        }

        inline void checkImplementationInterface(const PathSegment& segment, ID owner, ID identity) {
            const auto visibility = std::min(typeVisibility(owner), typeVisibility(identity));
            if (visibility == Visibility::Private) return;
            const auto& parts = result.table[identity].parts;
            for (std::size_t i = 0; i < parts.size(); ++i) {
                auto at = segment.name->at.source;
                if (segment.arguments) {
                    const auto& arguments = segment.arguments->items;
                    at = i < arguments.size()
                        ? std::visit([](const auto& item) { return item.at.source; }, arguments[i])
                        : segment.arguments->at.source;
                }
                interfaceType(visibility, parts[i], at, "This trait implementation's interface");
            }
        }

        inline void declaration(FileID file, DeclID id, bool body) {
            const auto& syntax = ast(file).decls[id.index].syntax;
            const DeclarationRef ref{file, id};
            if (const auto* exported = std::get_if<ExportDecl>(&syntax)) {
                const DeclarationRef target{file, exported->declaration};
                const auto* fn = std::get_if<FunctionDecl>(&ast(file).decls[target.declaration.index].syntax);
                if (body && exported->cLinkage && fn && fn->name) {
                    const auto sig = declarationType(target);
                    if (fn->comptimeParameters || !cCompatible(sig))
                        fail(fn->name->at.source, "type.c-export-signature", "A C export requires a non-generic C-compatible closure signature.");
                    else if (!result.cExports.emplace(fn->name->symbol, target).second)
                        fail(fn->name->at.source, "type.c-export-duplicate", "Another function exports this C symbol.");
                }
                declaration(file, exported->declaration, body);
            }
            else if (const auto* visibility = std::get_if<TopLevelVisibilityDecl>(&syntax)) declaration(file, visibility->declaration, body);
            else if (const auto* member = std::get_if<MemberDecl>(&syntax)) declaration(file, member->declaration, body);
            else if (const auto* alias = std::get_if<AliasDecl>(&syntax)) {
                if (alias->parameters && !alias->trait) {
                    auto& definition = typeAlias(ref, *alias->parameters);
                    if (definition.parameters)
                        aliasTarget(ref, *alias, definition, definition.parameters->parameters, ast(file).decls[id.index].source);
                }
                else {
                    const auto actual = declarationType(ref);
                    bind(alias->name, {actual, writtenPattern(file, alias->target, actual)});
                }
            }
            else if (const auto* record = std::get_if<TypeDecl>(&syntax)) {
                bind(record->name, fixedType(declarationType(ref)));
                if (!record->parameters && (!body || permittedType(declarationType(ref), record->condition ? record->condition->at.source : ast(file).decls[id.index].source)))
                    for (auto child : record->body.members) declaration(file, child, body);
                if (body && record->parameters && record->name) {
                    const auto* members = membersOf(nominal(ref, *record->name));
                    if (members && members->blocks.front() == ref) for (auto field : members->fields) {
                        const auto init = fieldBinding(field).initializer;
                        if (!init) continue;
                        const auto element = declarationType(field);
                        if (!concreteType(element) || dependsOnParameter(ast(field.file).exprs[init->index].source))
                            checkGenericDefault(field.file, *init, element);
                        else fieldDefault(field, deferred, element);
                    }
                }
            }
            else if (const auto* enumeration = std::get_if<EnumDecl>(&syntax)) {
                bind(enumeration->name, fixedType(declarationType(ref)));
                if (!enumeration->parameters && (!body || permittedType(declarationType(ref), enumeration->condition ? enumeration->condition->at.source : ast(file).decls[id.index].source))) {
                    if (body) checkEnum(ref, *enumeration, declarationType(ref));
                    for (auto child : enumeration->body.members) declaration(file, child, body);
                }
            }
            else if (const auto* d = std::get_if<DestructorDecl>(&syntax); d && body) {
                auto owner = ownerType(file, id);
                bind(d->receiver, bindingType({owner, ownerPattern(owner)}, d->mutableReceiver));
                const auto saved = std::exchange(returnType, result.table.primitive("void"));
                checker().statement(file, d->body, returnType);
                returnType = saved;
            }
            else if (const auto* d = std::get_if<DupDecl>(&syntax); d && body && d->condition)
                checker().expression(file, d->condition->expression, fixedType(result.table.primitive("bool")));
            else if (const auto* impl = std::get_if<TraitImplementationDecl>(&syntax)) {
                const auto it = implementationOwners.find({file, id.index});
                if (!impl->condition || (it != implementationOwners.end() && implementationEnabled(ref, it->second)))
                    for (auto child : impl->body.members)
                        if (std::holds_alternative<OperatorDecl>(ast(file).decls[child.index].syntax)) declaration(file, child, body);
            }
            else if (const auto* op = std::get_if<OperatorDecl>(&syntax); op && body) {
                const auto owner = ownerType(file, id);
                if (owner == deferred || index.files.at(file)->hasError(op->parameters.at.source)) return;
                const auto name = op->operation.spelling ? interner.text(*op->operation.spelling) : std::string_view{};
                const auto at = op->operation.at.source;
                if (std::ranges::none_of(op->parameters.items, [](const Parameter& p) { return p.receiver; }))
                    fail(at, "type.operator-receiver", "An operator function needs a `self` receiver.");
                const auto sig = declarationType(ref);
                const auto returns = op->result ? type(file, *op->result) : deferred;
                if ((name == "++" || name == "--") && returns != result.table.primitive("void"))
                    fail(at, "type.operator-result", "Increment and decrement must return `void`.");
                if ((name == "==" || name == "<" || name == ">") && returns != result.table.primitive("bool"))
                    fail(at, "type.operator-result", "A comparison operator must return `bool`.");
                if (
                    name == "if"
                    && op->result
                    && !std::holds_alternative<BuiltinType>(ast(file).types[op->result->index].syntax)
                    && returns != deferred
                    && returns != error
                    && returns != result.table.primitive("bool")
                )
                    fail(at, "type.condition-result", "`op if` must return `bool`.");
                if (sig == deferred || sig == error) return;
                const auto& parts = result.table[sig].parts;
                result.operatorSignatures[{file, id.index}] = sig;
                validateIndex(ref, owner, sig);
                if (
                    op->parameters.items.size() == 2
                    && op->parameters.items.back().receiver
                    && parts[1] == owner
                    && !implementationOwners.contains({file, id.index})
                ) {
                    if (const auto left = ownOperator(owner, name, 2, 0)) {
                        const auto& other = result.table[declarationType(*left)].parts;
                        if (other.size() == 3 && result.table.accepts(other[2], owner, false))
                            result.diagnostics.push_back({"type.unused-right-operator", "The left form is always chosen for these operand types.", at, {}, DiagnosticSeverity::Warning});
                    }
                }
                if (op->body) checker().callableBody(file, *op, parts);
            }
            else if (const auto* fn = std::get_if<FunctionDecl>(&syntax)) {
                const auto callable = declarationType(ref);
                bind(fn->name, fixedType(callable));
                const bool entryPoint = fn->name && interner.text(fn->name->symbol) == "main" && !ast(file).module && !owners.contains({file, id.index});
                if (body && entryPoint) {
                    if (fn->comptimeParameters) fail(fn->comptimeParameters->at.source, "type.entry-parameters", "The entry point cannot have compile-time parameters.");
                    const auto returns = type(file, fn->result);
                    const auto at = ast(file).types[fn->result.index].source;
                    if (
                        returns != error
                        && returns != deferred
                        && returns != inferred
                        && result.table[returns].name != "i32"
                        && !std::ranges::any_of(names.at(file).diagnostics, [&](const Diagnostic& d) { return d.code == "resolve.entry-result" && d.range.begin == at.begin; })
                    )
                        fail(at, "type.entry-result", "The entry point must return `i32`.");
                }
                if (body && type(file, fn->result) == inferred) {
                    const auto at = ast(file).types[fn->result.index].source;
                    if (invalidCallableTypes.insert(at).second) fail(at, "type.return-type", "Write the return type of a named function.");
                }
                if (body && fn->body && (fn->comptimeParameters || runtimePacks(fn->parameters))) {
                    const auto returns = type(file, fn->result);
                    if (result.table[returns].form == TypeForm::Iterator && hasSourceYield(ast(file), *fn->body))
                        generatorParameters(fn->parameters);
                }
                if (index.cImports.external(ref) || !body || fn->comptimeParameters || runtimePacks(fn->parameters) || (callable == deferred && type(file, fn->result) == deferred)) return;
                if (!permits(ref, fn->condition, fn->name, {}, {}, {}, fn->condition ? fn->condition->at.source : ast(file).decls[id.index].source)) {
                    if (fn->body) markBranch(ast(file).stmts[fn->body->index].source, false);
                    return;
                }
                checker().functionBody(file, *fn, callable, entryPoint);
            }
            else if (const auto* vars = std::get_if<VariableDecl>(&syntax)) {
                for (std::size_t i = 0; i < vars->declarators.size(); ++i) {
                    const auto& item = vars->declarators[i];
                    if (item.comptimeParameters) {
                        if (body) {
                            if (writtenMutableType(file, vars->type))
                                fail(item.at.source, "type.constant-mutable", "A parametric constant must be immutable.");
                            const auto& expr = ast(file).exprs[item.initializer.index];
                            if (
                                const auto* binary = std::get_if<BinaryExpr>(&expr.syntax);
                                binary
                                && (interner.text(binary->operation) == "|" || interner.text(binary->operation) == "&")
                                && (namesType(file, binary->left) || namesType(file, binary->right))
                            )
                                fail(expr.source, "type.trait-operand", "The trait expression needs grouping for the `in` query.", "Enclose the trait expression in parentheses.");
                            if (checker().runtimeInput(file, item.initializer))
                                invalidConstantInitializer(ast(file).exprs[item.initializer.index].source);
                        }
                        continue;
                    }
                    auto declaredType = declarationType({file, id, i});
                    // declarationType already checked the initializer of an inferred binding.
                    const bool deduced = current && body && result.table.valueType(type(file, vars->type)) == inferred;
                    const auto pattern = deduced ? expressionPattern(file, item.initializer) : writtenPattern(file, vars->type, declaredType);
                    bind(item.name, bindingType({declaredType, pattern}, writtenMutableType(file, vars->type)));
                    if (index.cImports.external(ref)) continue;
                    if (body && scope(ast(file).decls[id.index].source).initialized.insert({file, id.index, i}).second && declaredType != deferred)
                        constantExpression(file, item.initializer, {declaredType, pattern});
                    if (body && item.name && result.table[declaredType].form != TypeForm::Mutable) {
                        const Site site{file, item.name->at.source.begin};
                        const auto value = knownValue(file, item.initializer, declaredType);
                        if (value != deferred && !needsRelocation(value)) constantsByBinding[{current, site}] = value;
                    }
                }
            }
            else if (const auto* fields = std::get_if<FieldDecl>(&syntax)) {
                for (std::size_t i = 0; i < fields->fields.size(); ++i) {
                    const auto& field = fields->fields[i];
                    auto fieldType = declarationType(ref);
                    bind(field.name, fixedType(fieldType));
                    if (body && result.table.inferredArray(fieldType)) fail(field.at.source, "type.array-length", "A field needs a fixed array length.");
                    if (body && result.table[fieldType].form == TypeForm::Mutable) fail(field.at.source, "type.field-mutability", "A field takes its mutability from its containing place.");
                    if (body && field.initializer) fieldDefault({file, id, i}, deferred, fieldType);
                }
            }
        }
    };
} // namespace AOO::Frontend