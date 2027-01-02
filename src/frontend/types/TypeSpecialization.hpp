#pragma once

#include "PackChecker.hpp"

namespace AOO::Frontend {
    template<typename Derived>
    struct TypeSpecialization : PackChecker<TypeChecker> {
        using PackChecker<TypeChecker>::PackChecker;

    protected:
        inline Derived& checker() { return static_cast<Derived&>(*this); }

        inline ID runtimeParameterType(FileID file, const Parameter& parameter) {
            struct RestorePackReading {
                bool& flag;
                bool previous;
                ~RestorePackReading() { flag = previous; }
            } reading{readingPackPattern, std::exchange(readingPackPattern, false)};
            if (!parameter.pack) return checker().type(file, *parameter.type);
            const auto* name = bareRuntimePackName(ast(file), interner, *parameter.type);
            const auto bare = name ? std::optional{name->at.source} : std::nullopt;
            struct Restore {
                std::optional<SourceRange>& site;
                std::optional<SourceRange> previous;
                ~Restore() { site = previous; }
            } boundary{runtimePackPattern, std::exchange(runtimePackPattern, parameter.at.source)},
                legacy{bareRuntimePack, std::exchange(bareRuntimePack, bare)};
            return checker().type(file, *parameter.type);
        }

        inline ID nominal(DeclarationRef ref, const SpelledName& name) {
            if (
                auto record = index.cImports.recordIdentity.find({ref.file, ref.declaration.index});
                record != index.cImports.recordIdentity.end()
                && record->second != ref
            ) return checker().declarationType(record->second);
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
            struct SignatureScope {
                std::vector<std::map<Site, ID>>& bindings;
                ~SignatureScope() { bindings.pop_back(); }
            };
            signatureBindings.emplace_back();
            const SignatureScope pending{signatureBindings};
            if (receiverType != deferred) for (const auto& p : params.items)
                    if (p.receiver) bind(p.name, bindingType({receiverType, selfPattern(receiverType)}, p.mutableReceiver));
            SemanticType shape{form, {}, {checker().type(file, returns)}};
            if (source != SignatureSource::Lambda && requireWrittenCallableType(file, returns, shape.parts.front(), true) == error) return error;
            const bool writtenType = source == SignatureSource::WrittenType;
            if (valueTypeAt(shape.parts.front(), ast(file).types[returns.index].source) == error) return error;
            if (result.table.inferredArray(shape.parts.front())) return fail(ast(file).types[returns.index].source, "type.array-length", "A return type needs a fixed array length.");
            const auto append = [&](const Parameter& param) -> std::optional<ID> {
                if (!param.type && !param.receiver) return deferred;
                const auto parameter = param.receiver ? receiverType : runtimeParameterType(file, param);
                if (param.receiver && parameter == deferred) return deferred;
                if (param.type && requireWrittenCallableType(file, *param.type, parameter, false) == error) return error;
                if (param.type) checker().checkVoidStorage(file, *param.type, parameter, "parameter");
                if (result.table.inferredArray(parameter)) return fail(param.at.source, "type.array-length", "A runtime parameter needs a fixed array length.");
                if (!param.receiver && valueTypeAt(parameter, param.at.source) == error) return error;
                const bool mut = writtenType && param.type ? callableMutableType(file, *param.type) : mutableParameter(file, param);
                if (writtenType && param.transfer && mut)
                    return fail(param.at.source, "type.callable-transfer-mutability", "A transfer parameter type cannot have a top-level !.");
                const auto binding = bindingType(parameter, !param.transfer && mut);
                shape.parts.push_back(binding);
                shape.transfers.push_back(param.transfer);
                if (param.name && !param.receiver && !param.pack)
                    signatureBindings.back().emplace(Site{file, param.name->at.source.begin}, binding);
                return {};
            };
            for (const auto& param : params.items) {
                if (!param.expansion) {
                    if (const auto failure = append(param)) return *failure;
                    continue;
                }
                const auto first = result.diagnostics.size();
                const auto frames = expand(param.at.source);
                if (!frames) return first == result.diagnostics.size() ? deferred : error;
                for (const auto& frame : *frames) {
                    if (const auto failure = inExpansion(frame, [&] { return append(param); })) return *failure;
                }
            }
            return callableType(std::move(shape));
        }

        inline ID ownerType(FileID file, DeclID id) {
            if (const auto impl = implementationOwners.find({file, id.index}); impl != implementationOwners.end()) return impl->second;
            const auto it = owners.find({file, id.index});
            return it == owners.end() ? deferred : checker().declarationType({it->second.first, DeclID{it->second.second}});
        }

        inline ID rejectNoreturnConstruct(SourceRange at, std::optional<SourceRange> related = {}, const char* relation = "Type construct") {
            if (std::ranges::any_of(result.diagnostics, [&](const Diagnostic& issue) {
                if (issue.range != at || issue.code != "type.noreturn-attribute") return false;
                const auto* origin = issue.related.empty() ? nullptr : std::get_if<SourceRange>(&issue.related.front().location);
                return related ? origin && *origin == *related : !origin;
            })) {
                explainFailure();
                return error;
            }
            return fail(at, "type.noreturn-attribute", "A postfix type construct cannot be applied to `^`.", {},
                related ? std::vector<DiagnosticRelated>{{*related, relation}} : std::vector<DiagnosticRelated>{});
        }

        inline ID rejectWrittenNoreturnConstruct(SourceRange at) {
            return rejectNoreturnConstruct(at, memberAliasUse, "Instantiated here");
        }

        inline ID substituteListExpansion(const GenericFunction& generic, ID pattern, const std::vector<ID>& arguments,
            const TypeExpansion* expansion) {
            auto& table = result.table;
            const auto& original = table[pattern];
            auto shape = original;
            auto& operand = *shape.dependentExpression;
            const auto at = operand.elementSite;
            const auto update = [&](ID& bound) {
                bound = substitute(generic, bound, arguments, expansion, true);
                return bound != error;
            };
            for (auto& [site, bound] : operand.bindings) if (!update(bound)) return error;
            if (operand.owner && !update(*operand.owner)) return error;
            if (operand.trait && !update(*operand.trait)) return error;
            const bool value = operand.kind == DependentExpression::Kind::Value;
            if (value && !update(shape.parts.back())) return error;
            const auto pending = [&] { return shape == original ? pattern : table.intern(std::move(shape)); };
            const auto& resolved = names.at(at.file);
            const auto& uses = resolved.expansionUses.at(at.begin);
            std::vector<ID> sources;
            std::optional<std::size_t> length;
            bool mismatch = false;
            for (const auto used : uses) {
                const auto& site = *resolved.uses[used].target.binding;
                const auto pack = operand.bindings.at({site.file, site.begin});
                const auto size = table.knownPackLength(pack);
                if (!size) return pending();
                mismatch |= length && size != length;
                length = size;
                if (std::ranges::find(sources, pack) == sources.end()) sources.push_back(pack);
            }
            auto use = dependentUse;
            if (!use && expansion) {
                const auto owner = instantiationSites.find(expansion->owner);
                use = owner == instantiationSites.end() ? expansion->site : owner->second;
            }
            if (!use && current) use = current->callSite;
            if (mismatch) {
                if (!failedListExpansions.emplace(at, std::move(sources)).second) {
                    explainFailure();
                    return error;
                }
                std::vector<DiagnosticRelated> related;
                if (use && *use != at) related.push_back({*use, "Instantiated here"});
                return fail(at, "type.pack-length", "Packs in a synchronized expansion must have the same length.", {}, std::move(related));
            }
            if (*length == 0) return table.pack({});
            const auto want = value ? shape.parts.back() : deferred;
            if (value && !concreteType(want)) return pending();
            if (operand.expansion.size() >= maxInstantiationDepth) throw InstantiationLimit{depthDiagnostic(at)};
            if (*length > InstantiationLimits::count || expandedInstances > InstantiationLimits::count - *length)
                throw InstantiationLimit{{"type.instantiation-count", "Pack expansion exceeds 65,536 instantiated items.", at}};
            expandedInstances += *length;
            struct RestoreUse {
                std::optional<SourceRange>& site;
                std::optional<SourceRange> previous;
                ~RestoreUse() { site = previous; }
            } restore{dependentUse, std::exchange(dependentUse, use)};
            std::vector<ID> elements;
            elements.reserve(*length);
            operand.expansion.emplace_back(at.begin, 0);
            for (std::size_t i = 0; i < *length; ++i) {
                operand.expansion.back().second = i;
                const auto item = checker().evaluateDependent(operand, want);
                if (item.index <= inferred.index) return item;
                elements.push_back(item);
            }
            return table.pack(std::move(elements));
        }

        inline ID substitute(const GenericFunction& generic, ID pattern, const std::vector<ID>& arguments,
            const TypeExpansion* expansion = nullptr, bool keepUnbound = false) {
            auto& table = result.table;
            const auto& parameters = generic.parameters;
            const auto found = std::ranges::find(parameters, pattern);
            if (found != parameters.end()) {
                const auto argument = arguments[found - parameters.begin()];
                return keepUnbound && (argument == deferred || argument == inferred) ? pattern : argument;
            }
            const auto& original = table[pattern];
            if (original.form == TypeForm::Pack && original.dependentExpression)
                return substituteListExpansion(generic, pattern, arguments, expansion);
            if (original.runtimePackSource) {
                const auto source = substitute(generic, *original.runtimePackSource, arguments, expansion, true);
                if (source == *original.runtimePackSource) return pattern;
                auto selected = original;
                selected.runtimePackSource = source;
                return table.intern(std::move(selected));
            }
            // The identity of self is bound as a whole. Unknown arguments of
            // its trait do not make the receiver itself an unknown value.
            if (original.form == TypeForm::TraitSelf || (original.parts.empty() && original.captures.empty() && !original.dependentExpression)) return pattern;
            auto shape = original;
            if (shape.packPatternParameter) {
                const auto parameter = *shape.packPatternParameter;
                const auto pack = substitute(generic, parameter, arguments, expansion, true);
                if (table.knownPackLength(pack)) {
                    if (table.identityPackExpansion(pattern)) return pack;
                    GenericFunction projection{deferred, {parameter}};
                    std::vector<ID> mapped;
                    for (const auto item : table[pack].parts)
                        mapped.push_back(substitute(projection, shape.parts.front(), {item}, expansion));
                    return table.pack(std::move(mapped));
                }
                shape.packPatternParameter = pack;
            }
            if (shape.form == TypeForm::DependentType) {
                auto& expression = *shape.dependentExpression;
                if (expression.kind == DependentExpression::Kind::BranchType) return pattern;
                if (expression.kind == DependentExpression::Kind::Element) {
                    auto& subject = shape.parts.front();
                    subject = substitute(generic, subject, arguments, expansion, true);
                    if (subject == error || concreteType(subject)) return checker().elementType(subject, expression.elementSite);
                }
                else {
                    bool complete = true;
                    const auto update = [&](ID& argument) {
                        argument = substitute(generic, argument, arguments, expansion, true);
                        complete &= concreteType(argument);
                        return argument != error;
                    };
                    if (expression.reflectionSpace || expression.callableForm)
                        for (auto& part : shape.parts) if (!update(part)) return error;
                    if (expression.callableForm) {
                        for (auto& part : expression.callableExpansions) for (auto& pack : part.packs)
                            pack = substitute(generic, pack, arguments, expansion, true);
                    }
                    for (auto& [site, argument] : expression.bindings) if (!update(argument)) return error;
                    if (expression.owner && !update(*expression.owner)) return error;
                    if (expression.trait && !update(*expression.trait)) return error;
                    if (complete) return checker().evaluateDependent(expression);
                }
                return shape == original ? pattern : table.intern(std::move(shape));
            }
            if (shape.lengthParameter) {
                const auto bound = substitute(generic, *shape.lengthParameter, arguments, expansion, keepUnbound);
                if (bound == TypeTable::deferred || bound == TypeTable::error) return bound;
                if (table[bound].bits) {
                    shape.length = table[bound].bits;
                    shape.lengthParameter.reset();
                }
                else shape.lengthParameter = bound;
            }
            if (shape.dependentExpression) {
                auto& expression = *shape.dependentExpression;
                if (expression.runtimeBoundary) {
                    const auto boundary = expression.runtimeBoundary->begin;
                    if (projectedRuntimeElement && projectedRuntimeElement->first == *expression.runtimeBoundary
                        && std::ranges::find(expression.expansion, boundary, &ExpansionPath::value_type::first) == expression.expansion.end())
                        expression.expansion.emplace_back(boundary, projectedRuntimeElement->second);
                    for (auto& selection : expression.runtimeSelections)
                        selection = substitute(generic, selection, arguments, expansion, true);
                }
                bool concrete = true;
                for (auto& [site, argument] : expression.bindings) {
                    argument = substitute(generic, argument, arguments, expansion, keepUnbound);
                    if (argument.index <= inferred.index) return argument;
                    concrete &= concreteType(argument);
                }
                if (expression.runtimeBoundary)
                    concrete &= std::ranges::find(expression.expansion, expression.runtimeBoundary->begin,
                        &ExpansionPath::value_type::first) != expression.expansion.end();
                if (shape.form == TypeForm::ValueExpression) {
                    auto& want = shape.parts.front();
                    want = substitute(generic, want, arguments, expansion, keepUnbound);
                    if (want.index <= inferred.index) return want;
                    if (concrete && concreteType(want)) return checker().evaluateDependent(*shape.dependentExpression, want);
                    return shape == original ? pattern : table.intern(std::move(shape));
                }
                if (concrete) {
                    const auto bound = checker().evaluateDependent(*shape.dependentExpression);
                    if (bound.index <= inferred.index) return bound;
                    shape.length = table[bound].bits;
                    shape.dependentExpression.reset();
                }
            }
            const bool callable = shape.form == TypeForm::Closure || shape.form == TypeForm::Function;
            std::vector<ID> expandedPack;
            bool spreadPack = false;
            for (std::size_t i = 0; i < shape.parts.size(); ++i) {
                auto& part = shape.parts[i];
                part = substitute(generic, part, arguments, expansion, keepUnbound);
                if (part == TypeTable::deferred || part == TypeTable::error) return part;
                // The signature already records which parameters were declared mutable.
                if (callable && i != 0 && table[original.parts[i]].form != TypeForm::Mutable) part = table.valueType(part);
                if (shape.form == TypeForm::Pack && table.packExpansion(original.parts[i])
                    && table[part].form == TypeForm::Pack && !table.packExpansion(part)) {
                    if (!spreadPack) expandedPack.assign(shape.parts.begin(), shape.parts.begin() + i);
                    const auto& items = table[part].parts;
                    expandedPack.insert(expandedPack.end(), items.begin(), items.end());
                    spreadPack = true;
                } else if (spreadPack) expandedPack.push_back(part);
            }
            if (spreadPack) shape.parts = std::move(expandedPack);
            for (std::size_t i = 0; i < shape.captures.size(); ++i) {
                auto& capture = shape.captures[i];
                capture = substitute(generic, capture, arguments, expansion, keepUnbound);
                if (capture == TypeTable::deferred || capture == TypeTable::error) return capture;
                if (table[original.captures[i]].form != TypeForm::Mutable) capture = table.valueType(capture);
            }
            if (shape.form == TypeForm::PackElement && table.knownPackLength(shape.parts.front()) && shape.length) {
                const auto& elements = table[shape.parts.front()].parts;
                if (*shape.length < elements.size()) return elements[*shape.length];
                auto use = dependentUse;
                if (!use && expansion) {
                    const auto owner = instantiationSites.find(expansion->owner);
                    use = owner == instantiationSites.end() ? expansion->site : owner->second;
                }
                return rejectPackIndex(*shape.packSite, shape.parts.front(), *shape.length, use);
            }
            if (!shape.parts.empty() && (shape.form == TypeForm::Pointer || shape.form == TypeForm::Array
                || shape.form == TypeForm::Slice || shape.form == TypeForm::Mutable || shape.form == TypeForm::Nullable)
                && table[shape.parts.front()].name == "^") {
                if (expansion) {
                    if (const auto field = expansion->field) {
                        const auto id = std::get<FieldDecl>(syntaxOf(*field)).type;
                        // Re-reading the field can identify the exact postfix in the alias target.
                        if (!checker().validateMemberAlias(expansion->owner, field->file, id)) {
                            explainFailure();
                            return error;
                        }
                    }
                    const auto it = instantiationSites.find(expansion->owner);
                    if (it != instantiationSites.end()) return rejectNoreturnConstruct(it->second, expansion->site);
                    return rejectNoreturnConstruct(expansion->site);
                }
                if (dependentUse) return rejectNoreturnConstruct(*dependentUse);
                return error;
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

        inline ID specializeType(ID owner, ID pattern, std::optional<SourceRange> site = {}, std::optional<DeclarationRef> field = {}) {
            const auto& shape = result.table[owner];
            if (shape.parts.empty() || !shape.declaration || !typeParameters.contains(*shape.declaration)) return pattern;
            const auto& generic = typeParameters.at(*shape.declaration);
            const auto instantiated = instantiationSites.find(owner);
            auto use = dependentUse;
            if (!use && (field || site) && instantiated != instantiationSites.end()) use = instantiated->second;
            struct RestoreUse {
                std::optional<SourceRange>& site;
                std::optional<SourceRange> previous;
                std::optional<ID>& owner;
                std::optional<ID> previousOwner;
                ~RestoreUse() {
                    site = previous;
                    owner = previousOwner;
                }
            } restore{dependentUse, std::exchange(dependentUse, use), specializingType, std::exchange(specializingType, owner)};
            if (!site) return substitute(generic, pattern, shape.parts);
            const TypeExpansion expansion{owner, *site, field};
            return substitute(generic, pattern, shape.parts, &expansion);
        }

        inline ID fieldPackType(ID owner, Symbol name) const {
            const auto* members = membersOf(owner);
            if (!members) return deferred;
            const auto slot = members->fieldPacks.find(name);
            const auto& parts = result.table[owner].parts;
            if (slot == members->fieldPacks.end() || slot->second >= parts.size()) return deferred;
            return parts[slot->second];
        }

        inline bool hasValueLayoutHole(ID id, std::set<ID>& visiting) {
            id = result.table.valueType(id);
            if (hasCompoundHole(id)) return true;
            const auto& shape = result.table[id];
            if (shape.declaration && std::ranges::any_of(visiting, [&](ID seen) {
                return result.table[seen].declaration == shape.declaration && !hasTypeArgument(seen, id);
            })) return false;
            if (!visiting.insert(id).second) return false;
            bool found = false;
            if (shape.form == TypeForm::Array) found = hasValueLayoutHole(shape.parts.front(), visiting);
            else if (const auto* members = membersOf(id)) {
                for (auto field : members->fields) {
                    const auto element = concreteField(id, field);
                    if (hasValueLayoutHole(element, visiting)) { found = true; break; }
                }
            }
            visiting.erase(id);
            return found;
        }

        inline bool hasValueLayoutHole(ID id) {
            std::set<ID> visiting;
            return hasValueLayoutHole(id, visiting);
        }

        inline ID concreteField(ID owner, DeclarationRef field, std::optional<SourceRange> site = {}) {
            if (!field.fieldElement) return specializeType(owner, checker().declarationType(field), site, field);
            const auto& pack = result.table[fieldPackType(owner, fieldBinding(field).name->symbol)];
            if (pack.form != TypeForm::Pack || *field.fieldElement >= pack.parts.size()) return deferred;
            return pack.parts[*field.fieldElement];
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
                        return checker().arrayType(file, item, *array->length, true);
                    shape.parts.front() = item;
                    return result.table.intern(std::move(shape));
                }
                if (const auto* s = std::get_if<SliceType>(&node.syntax)) element = s->element;
                if (const auto* n = std::get_if<NamedType>(&node.syntax); n && n->arguments) args = &*n->arguments;
                if (const auto* p = std::get_if<PathType>(&node.syntax); p && p->segment.arguments) args = &*p->segment.arguments;
                if (const auto* of = std::get_if<TypeOf>(&node.syntax)) {
                    // In a trait signature type(self) is resolved without
                    // checking a separate expression for the receiver.
                    const auto* literal = std::get_if<LiteralExpr>(&ast(file).exprs[of->expression.index].syntax);
                    if (literal && interner.text(literal->spelling) == "self" && current->trait) return selfPattern(actual);
                    return expressionPattern(file, of->expression);
                }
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

        inline bool voidType(ID type) const {
            return result.table[result.table.valueType(type)].name == "void";
        }

        struct StorageDependencies {
            std::set<Site> aliases;
            std::set<SourceRange> ranges;
            std::vector<SourceRange> fixedParameters;
        };

        inline bool storageAliasDependsOn(
            DeclarationRef ref, const AliasDecl& alias, FileID file, const ComptimeArgumentList* arguments, StorageDependencies& state
        ) {
            const auto fixed = alias.parameters && arguments && std::ranges::none_of(arguments->items, [&](const auto& item) {
                const auto* argument = std::get_if<ComptimeArgument>(&item);
                return !argument || (argument->value && storageDependsOn(file, *argument->value, state));
            });
            const Site site{ref.file, ref.declaration.index};
            if (!state.aliases.insert(site).second) return true;
            const auto outerParameters = state.fixedParameters.size();
            if (fixed) {
                for (const auto& param : alias.parameters->items)
                    if (param.name) state.fixedParameters.push_back(param.name->at.source);
                if (std::ranges::any_of(alias.parameters->items, [&](const auto& param) {
                    return std::ranges::any_of(param.defaults, [&](auto value) { return storageDependsOn(ref.file, value, state); });
                })) state.fixedParameters.resize(outerParameters);
            }
            const auto dependent = storageDependsOn(ref.file, alias.target, state);
            state.fixedParameters.resize(outerParameters);
            state.aliases.erase(site);
            return dependent;
        }

        inline bool storageRangeDependsOn(SourceRange at, StorageDependencies& state) {
            if (!state.ranges.insert(at).second) return true;
            const auto& uses = typedUses.at(at.file);
            auto use = std::ranges::lower_bound(uses, at.begin, {}, [](const NameUse* name) { return name->range.begin; });
            const auto dependent = std::ranges::any_of(std::ranges::subrange(use, uses.end())
                | std::views::take_while([&](const NameUse* name) { return name->range.begin < at.end; }), [&](const NameUse* name) {
                const auto binding = *name->target.binding;
                if (std::ranges::any_of(state.fixedParameters, [&](SourceRange fixed) { return fixed == binding; })) return false;
                if (name->target.kind == "comptime-parameter" || name->target.kind == "pack") return true;
                const auto& handles = names.at(binding.file).reflectionBindings;
                if (const auto handle = handles.find(binding.begin); handle != handles.end())
                    return storageRangeDependsOn(handle->second.pack, state);
                if (const auto* ref = identity(name)) {
                    const auto* alias = std::get_if<AliasDecl>(&syntaxOf(*ref));
                    if (alias && !alias->trait && !alias->parameters)
                        return storageAliasDependsOn(*ref, *alias, at.file, nullptr, state);
                }
                const auto pattern = bindingPattern(name, inferred);
                if (pattern != inferred && pattern != error && !concreteType(pattern)) return true;
                const auto environment = this->environment(binding);
                const Site site{binding.file, binding.begin};
                const auto& sources = environment.bindings->storageBindingSources;
                if (const auto source = sources.find(site); source != sources.end())
                    return storageDependsOn(binding.file, source->second, state);
                // Other local bindings can get their types from a pattern or
                // capture. An instantiation alone does not prove independence.
                const auto* instance = environment.instance;
                return instance && environment.bindings->bindings.contains(site)
                    && (!instance->arguments.empty() || (instance->owner && !result.table[*instance->owner].parts.empty())
                        || (instance->trait && !result.table[*instance->trait].parts.empty()));
            });
            state.ranges.erase(at);
            return dependent;
        }

        inline bool storageDependsOn(FileID file, TypeOrExpr written, StorageDependencies& state) {
            if (const auto* id = std::get_if<TypeID>(&written)) {
                const auto& syntax = ast(file).types[id->index].syntax;
                if (const auto* group = std::get_if<GroupType>(&syntax)) return storageDependsOn(file, group->type, state);
                if (const auto* qualifier = std::get_if<QualifierType>(&syntax);
                    qualifier && interner.text(qualifier->qualifier) == "!")
                    return storageDependsOn(file, qualifier->type, state);
                if (const auto* of = std::get_if<TypeOf>(&syntax)) {
                    const auto pattern = expressionPattern(file, of->expression);
                    if (pattern.index > inferred.index && !concreteType(pattern)) return true;
                }
            } else {
                const auto expr = ungroup(file, std::get<ExprID>(written));
                const auto& syntax = ast(file).exprs[expr.index].syntax;
                if (const auto* operand = std::get_if<TypeOperandExpr>(&syntax)) return storageDependsOn(file, operand->type, state);
                if (const auto* postfix = std::get_if<PostfixExpr>(&syntax); postfix && interner.text(postfix->operation) == "!")
                    return storageDependsOn(file, postfix->operand, state);
                written = expr;
            }
            if (const auto* ref = identity(operandName(file, written))) {
                const auto* alias = std::get_if<AliasDecl>(&syntaxOf(*ref));
                if (alias && !alias->trait) return storageAliasDependsOn(*ref, *alias, file, checker().typeArguments(file, written), state);
            }
            return storageRangeDependsOn(operandRange(file, written), state);
        }

        // Concrete void alone is not proof: a use of an enclosing parameter can
        // become void in just this instance, including through a reflection handle.
        inline bool storageDependsOn(FileID file, TypeOrExpr written) {
            StorageDependencies state;
            return storageDependsOn(file, written, state);
        }

        inline void reportVoidStorage(SourceRange at, std::string_view role, bool iteration = false, std::string_view help = {}) {
            const auto code = iteration ? "type.iteration-type" : "type.void-storage";
            if (std::ranges::any_of(result.diagnostics, [&](const Diagnostic& item) {
                return item.code == code && item.range == at;
            })) return;
            if (iteration) fail(at, code, "A loop binding cannot be declared with the type void.");
            else fail(at, code, "This type is always `void`, so the " + std::string(role) + " would hold nothing.", std::string(help));
        }

        inline bool checkVoidStorage(
            FileID file, TypeOrExpr written, ID actual, std::string_view role, bool iteration = false, std::string_view help = {}
        ) {
            if (!voidType(actual) || index.cImports.translatedFiles.contains(file) || storageDependsOn(file, written))
                return false;
            reportVoidStorage(operandRange(file, written), role, iteration, help);
            return true;
        }

        inline std::string_view aliasedVoidStorage(ID type, bool arrays = true) const {
            std::set<ID> checked;
            const auto visit = [&](this const auto& visit, ID part) -> std::string_view {
                const auto& shape = result.table[part];
                switch (shape.form) {
                    case TypeForm::Function: case TypeForm::Closure:
                        if (std::ranges::any_of(shape.parts | std::views::drop(1), [&](ID parameter) { return voidType(parameter); }))
                            return "parameter";
                        break;
                    case TypeForm::Array:
                        if (arrays && voidType(shape.parts.front())) return "array element";
                        break;
                    case TypeForm::Mutable: case TypeForm::Pointer: case TypeForm::Nullable: case TypeForm::Slice:
                    case TypeForm::Iterator:
                    case TypeForm::Nominal: case TypeForm::Trait:
                        break;
                    default: return {};
                }
                if (!checked.insert(part).second) return {};
                for (auto child : shape.parts) if (const auto role = visit(child); !role.empty()) return role;
                for (auto capture : shape.captures) if (const auto role = visit(capture); !role.empty()) return role;
                return {};
            };
            return visit(type);
        }

        // Keep the arguments written on an implementation. Specializing its
        // concrete identity again cannot distinguish Into<T> from Into<E>.
        inline ID traitPattern(ID concrete, ID owner, ID trait) {
            if (owner == concrete || result.table[trait].parts.empty()) return trait;
            const auto found = implementations.find(concrete);
            if (found == implementations.end()) return trait;
            for (const auto& impl : found->second)
                if (impl.identity == trait && impl.writtenTrait) return specializeType(owner, *impl.writtenTrait);
            return trait;
        }

        enum struct PatternUse { Context, RedundantCast };

        inline ID operatorResultPattern(FileID file, const TypedExpression& checked, ExprID self, PatternUse purpose, std::size_t receiver = 0) {
            const auto owner = expressionPattern(file, self, purpose);
            if (owner.index <= inferred.index || dependentReceiverType(owner)) return deferred;
            const auto sig = checker().operatorSignaturePattern(*checked.target, record(file, self).type, owner, checked.trait, receiver);
            const auto& parts = result.table[sig].parts;
            return parts.empty() ? deferred : parts.front();
        }

        inline ID expressionPattern(FileID file, ExprID id, PatternUse purpose = PatternUse::Context) {
            const auto original = id;
            id = ungroup(file, id);
            const auto& checked = record(file, id);
            const auto actual = checked.type;
            if (!current || actual == error) return actual;
            const auto site = patternSite(file, id.index);
            if (purpose == PatternUse::RedundantCast && local.variantOnlyExpressions.contains(site)) return deferred;
            // A grouped variant handle is constructed by checking the group,
            // while the written enum is recorded on its inner designator.
            const bool groupedResult = actual == deferred && original != id && record(file, original).type.index > inferred.index;
            if (actual.index > inferred.index || groupedResult || (checkingDefinitions && actual == deferred)) {
                if (const auto it = local.expressionPatterns.find(site); it != local.expressionPatterns.end()) return it->second;
            }
            if (actual.index <= inferred.index && !(checkingDefinitions && actual == deferred)) return actual;
            if (actual == deferred) return checker().deferredBranchUse(file, id);
            const auto& syntax = ast(file).exprs[id.index].syntax;
            if (const auto* member = std::get_if<MemberExpr>(&syntax)) {
                const auto receiver = checked.traitReceiver.value_or(member->operand);
                auto owner = expressionPattern(file, receiver, purpose);
                auto concrete = record(file, receiver).type;
                if (member->dereference) {
                    owner = elementPattern(owner);
                    concrete = elementPattern(concrete);
                }
                if (checked.traitReceiver && checked.traitDeclaration && checked.trait)
                    return checker().traitSignature(*checked.traitDeclaration, owner, checked.trait);
                if (result.table[owner].form != result.table[concrete].form
                    || result.table[owner].declaration != result.table[concrete].declaration) return deferred;
                if (checked.traitDeclaration && checked.trait && !dependentReceiverType(owner))
                    return checker().traitSignature(*checked.traitDeclaration, owner, traitPattern(concrete, owner, *checked.trait));
                if (checked.target && checked.receiver.empty()) {
                    if (const auto* field = std::get_if<FieldDecl>(&syntaxOf(*checked.target))) {
                        if (field->pack) {
                            const auto pack = fieldPackType(owner, fieldBinding(*checked.target).name->symbol);
                            if (!checked.target->fieldElement) return pack;
                            const auto& types = result.table[pack];
                            const auto i = *checked.target->fieldElement;
                            if (types.form != TypeForm::Pack || i >= types.parts.size()) return deferred;
                            return result.table.valueType(types.parts[i]);
                        }
                        return specializeType(owner, checker().type(checked.target->file, field->type));
                    }
                    if (std::holds_alternative<EnumDecl>(syntaxOf(*checked.target))) {
                        const auto& payload = variantItem(*checked.target).payload;
                        if (payload) return specializeType(owner, checker().type(checked.target->file, *payload));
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
                if (checked.packElement) {
                    const auto pack = bindingPattern(operandName(file, index->operand), actual);
                    if (result.table[pack].form == TypeForm::ValueParameter)
                        return result.table.valueType(result.table[pack].parts.front());
                }
                auto owner = expressionPattern(file, index->operand, purpose);
                if (checked.builtin == "field-element") return owner;
                if (checked.target && std::holds_alternative<OperatorDecl>(syntaxOf(*checked.target))) {
                    const auto ret = operatorResultPattern(file, checked, index->operand, purpose);
                    return index->slice || checked.rangeType != deferred ? ret : elementPattern(ret);
                }
                const auto key = expressionPattern(file, index->index, purpose);
                if (!index->slice && (key == deferred || result.table[key].form == TypeForm::Parameter)) return deferred;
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
                if (checked.target && std::holds_alternative<OperatorDecl>(syntaxOf(*checked.target)))
                    return operatorResultPattern(file, checked, post->operand, purpose);
                const auto operand = expressionPattern(file, post->operand, purpose);
                const auto op = interner.text(post->operation);
                if (op == "??") return elementPattern(operand);
                if (op == "!") return operand;
                return operand == record(file, post->operand).type ? actual : deferred;
            }
            if (const auto* pre = std::get_if<PrefixExpr>(&syntax)) {
                if (checked.target && std::holds_alternative<OperatorDecl>(syntaxOf(*checked.target)))
                    return operatorResultPattern(file, checked, pre->operand, purpose);
                const auto op = interner.text(pre->operation);
                if (op == "*") return elementPattern(expressionPattern(file, pre->operand, purpose));
                if (op == "&" && result.table[actual].form == TypeForm::Pointer) {
                    auto element = expressionPattern(file, pre->operand, purpose);
                    const auto* access = std::get_if<PostfixExpr>(&ast(file).exprs[ungroup(file, pre->operand).index].syntax);
                    if (access && interner.text(access->operation) == "!") element = result.table.wrap(TypeForm::Mutable, element);
                    return result.table.wrap(TypeForm::Pointer, element);
                }
                const auto operand = expressionPattern(file, pre->operand, purpose);
                if (op == "dup") return operand;
                return operand == record(file, pre->operand).type ? actual : deferred;
            }
            if (const auto* binary = std::get_if<BinaryExpr>(&syntax)) {
                const auto op = interner.text(binary->operation);
                if (op == "&&" || op == "||") return actual;
                if (checked.target && std::holds_alternative<OperatorDecl>(syntaxOf(*checked.target))) {
                    const auto& parameters = operatorDecl(*checked.target).parameters.items;
                    const bool left = parameters.front().receiver;
                    return operatorResultPattern(file, checked, left ? binary->left : binary->right, purpose, left ? 0 : 1);
                }
                // Built-in arithmetic can change with the concrete operand type.
                if (expressionPattern(file, binary->left, purpose) != record(file, binary->left).type
                    || expressionPattern(file, binary->right, purpose) != record(file, binary->right).type) return deferred;
                return actual;
            }
            if (const auto* ctor = std::get_if<ConstructionExpr>(&syntax)) return writtenPattern(file, ctor->constructor, actual);
            const auto* entry = use(file, id);
            if (purpose == PatternUse::RedundantCast && entry && entry->target.binding) {
                const auto at = *entry->target.binding;
                if (scope(at).variantOnlyBindings.contains({at.file, at.begin})) return deferred;
            }
            const auto pattern = bindingPattern(entry, actual);
            // A value parameter denotes its declared type in an expression.
            // Type arguments and array bounds still need the parameter itself.
            const auto& written = result.table[pattern];
            return result.table.valueType(written.form == TypeForm::ValueParameter ? written.parts.front() : pattern);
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
            const auto concrete = checker().runtimeType(owner);
            checked.instance = checker().functionInstance(at, ref, result.table[concrete].parts, checker().runtimeType(method), concrete);
            return checked.instance ? method : error;
        }
    };
} // namespace AOO::Frontend