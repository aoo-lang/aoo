#pragma once

#include "TypeCheckingContext.hpp"

namespace AOO::Frontend {
    struct TypeChecker;

    // The base of each layer is concrete so names from earlier layers are
    // visible. Calls into later layers use the complete checker at instantiation.
    template<typename Derived>
    struct PackChecker : TypeCheckingContext {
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

        static inline bool containsExposure(SourceRange outer, SourceRange inner) {
            return outer.file == inner.file && outer.begin <= inner.begin && inner.end <= outer.end;
        }

        inline bool mutuallyExclusive(SourceRange left, SourceRange right) const {
            if (left.file != right.file) return false;
            if (const auto matches = matchArmRanges.find(left.file); matches != matchArmRanges.end())
                for (const auto& arms : matches->second) {
                    const auto a = std::ranges::find_if(arms, [&](auto arm) { return containsExposure(arm, left); });
                    const auto b = std::ranges::find_if(arms, [&](auto arm) { return containsExposure(arm, right); });
                    if (a != arms.end() && b != arms.end() && a != b) return true;
                }
            const auto branches = guards.find(left.file);
            if (branches == guards.end()) return false;
            for (const auto& a : branches->second) if (containsExposure(a.arm, left))
                for (const auto& b : branches->second)
                    if (a.statement == b.statement && a.yes != b.yes && containsExposure(b.arm, right)) return true;
            return false;
        }

        inline bool stopsBeforeUse(SourceRange at, SourceRange use, std::optional<StmtID> repeat) {
            const auto prior = blockStatements.find(use.file);
            if (prior == blockStatements.end()) return false;
            for (const auto& [block, id] : prior->second) {
                const auto exit = ast(use.file).stmts[id.index].source;
                if (!containsExposure(block, at) || exit.end > use.begin) continue;
                const auto* typed = observedStatement(use.file, id);
                if (!typed || !typed->reachable || result.table[typed->type].name != "^") continue;
                if (exit.end <= at.begin) return true;
                // A jump can prevent this statement from ending the path
                // only when it lands between the statement and the use.
                const auto jumps = jumpStatements.find(use.file);
                if (jumps == jumpStatements.end()) return true;
                const bool bypassed = std::ranges::any_of(jumps->second, [&](StmtID jump) {
                    const auto source = ast(use.file).stmts[jump.index].source;
                    if (source.end < at.end || source.end > exit.end || mutuallyExclusive(at, source)) return false;
                    const auto* checked = observedStatement(use.file, jump);
                    if (!checked || !checked->reachable || !checked->target) return false;
                    if (repeat && checked->target->node == ControlTarget{*repeat}.node)
                        return std::holds_alternative<ContinueStmt>(ast(use.file).stmts[jump.index].syntax);
                    const auto target = bodyRange(use.file, checked->target->node);
                    return exit.end <= target.end && target.end <= use.begin;
                });
                if (!bypassed) return true;
            }
            return false;
        }

        inline bool activeExposure(SourceRange at) {
            auto* frame = environment(at).instance;
            if (!frame && expansionPath.empty() && result.discarded(at)) return false;
            if (const auto matches = matchArmRanges.find(at.file); matches != matchArmRanges.end())
                for (const auto& arms : matches->second) for (const auto& arm : arms) {
                    if (!containsExposure(arm, at)) continue;
                    const auto range = std::pair{arm.begin, arm.end};
                    if (const auto* typed = observedExpansion(at.file, frame, &TypedExpansion::checkedBranches, range)) {
                        if (!*typed) return false;
                    } else if (frame) {
                        const auto it = frame->checkedBranches.find(range);
                        if (it != frame->checkedBranches.end() && !it->second) return false;
                    }
                }
            std::optional<std::size_t> runtimeTail;
            for (const auto& guard : guards[at.file]) {
                if (!containsExposure(guard.arm, at)) continue;
                const auto range = std::pair{guard.arm.begin, guard.arm.end};
                if (const auto* typed = observedExpansion(at.file, frame, &TypedExpansion::checkedBranches, range)) {
                    if (!*typed) return false;
                    continue;
                }
                if (frame && expansionPath.empty()) {
                    const auto it = frame->checkedBranches.find(range);
                    if (it != frame->checkedBranches.end() && !it->second) return false;
                }
                const auto known = runtimeTail == guard.statement.begin ? std::nullopt : exposureGuard(guard, frame);
                if (known && *known != guard.yes) return false;
                runtimeTail = !known && !guard.yes ? std::optional{guard.arm.begin} : std::nullopt;
            }
            if (const auto blocks = blockStatements.find(at.file); blocks != blockStatements.end()) {
                for (const auto& [block, id] : blocks->second) {
                    if (!containsExposure(ast(at.file).stmts[id.index].source, at)) continue;
                    if (const auto* typed = observedStatement(at.file, id); typed && typed->type != deferred && !typed->reachable)
                        return false;
                }
            }
            return true;
        }

        inline bool addressExposed(Site site, std::optional<SourceRange> use = {}) {
            const auto found = exposures.find(site);
            if (found == exposures.end()) return false;
            const auto query = std::pair{site, use};
            if (!queryingExposure.insert(query).second) return true;
            const auto usePath = expansionContext().path;
            const bool exposed = std::ranges::any_of(found->second, [&](SourceRange at) {
                using Loop = std::pair<SourceRange, StmtID>;
                std::vector<Loop> containing;
                if (const auto loops = loopRanges.find(at.file); loops != loopRanges.end())
                    for (const auto& loop : loops->second)
                        if (containsExposure(loop.first, at)) containing.push_back(loop);

                const auto reaches = [&](this const auto& scan, std::size_t depth, std::optional<SourceRange> next,
                                         std::optional<StmtID> repeat) -> bool {
                    if (depth == containing.size()) {
                        if (next) {
                            if (at.file == next->file && at.end > next->begin) return false;
                            if (mutuallyExclusive(at, *next) || stopsBeforeUse(at, *next, repeat)) return false;
                        }
                        return activeExposure(at);
                    }
                    const auto [loop, id] = containing[depth];
                    const auto* typed = observedStatement(at.file, id);
                    const auto count = typed ? typed->packIterations : std::nullopt;
                    const auto iteration = std::ranges::find(usePath, loop.begin, &ExpansionPath::value_type::first);
                    const bool useInLoop = next && containsExposure(loop, *next);
                    if (!count) {
                        // An ordinary loop can reach this use on its next pass.
                        if (useInLoop && site.first == at.file && site.second < loop.begin)
                            return true;
                        return scan(depth + 1, next, repeat);
                    }
                    const bool bindingInLoop = site.first == at.file && loop.begin <= site.second && site.second < loop.end;
                    const std::size_t limit = useInLoop && iteration != usePath.end() ? iteration->second + 1 : *count;
                    for (std::size_t i = 0; i < limit; ++i) {
                        if (bindingInLoop && iteration != usePath.end() && iteration->second != i) continue;
                        auto frame = expansionContext();
                        frame.path.emplace_back(loop.begin, i);
                        const bool earlier = useInLoop && iteration != usePath.end() && i < iteration->second;
                        if (inExpansion(frame, [&] {
                            return earlier ? scan(depth + 1, SourceRange{loop.file, loop.end, loop.end}, id) : scan(depth + 1, next, repeat);
                        })) return true;
                    }
                    return false;
                };
                return inExpansion({}, [&] { return reaches(0, use, {}); });
            });
            queryingExposure.erase(query);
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
            bool valid = !m->enumeration || result.table[checker().enumTag(*m)].name != "void";
            for (auto ref : m->fields) valid &= valueParameterType(checker().concreteField(id, ref), visiting);
            if (m->enumeration) for (const auto& [name, target] : m->names) {
                const auto* ref = identityOf(target);
                if (ref && target.kind == "variant" && variantItem(*ref).payload)
                    valid &= valueParameterType(checker().specializeType(id, checker().type(ref->file, *variantItem(*ref).payload)), visiting);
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

        std::set<SourceRange> invalidValueParameters;
        std::set<SourceRange> invalidParameterLists;

        inline bool invalidParameters(const std::optional<ComptimeParameterList>& list) const {
            if (!list || !invalidParameterLists.contains(list->at.source)) return false;
            explainFailure();
            return true;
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
                    if (checker().openTypeDeclaration(owner.first, *param.constraint)) {
                        invalidParameterLists.insert(list.at.source);
                        if (invalidValueParameters.insert(param.at.source).second) {
                            const auto at = operandRange(owner.first, *param.constraint);
                            fail(at, "type.deduction-missing", "A parameter kind needs concrete compile-time arguments.",
                                "Write a condition such as `if Map in T` to leave arguments open.");
                        }
                        return {};
                    }
                    const auto t = checker().type(owner.first, *param.constraint);
                    if (t.index <= inferred.index) return {};
                    const auto& kind = result.table[t];
                    if (kind.form == TypeForm::Trait || kind.form == TypeForm::TraitCombination || traitKindParameters.contains(t)) {
                        append(*param.name, std::move(shape));
                        continue;
                    }
                    if (kind.form == TypeForm::Slice || kind.form == TypeForm::Function || kind.form == TypeForm::Iterator) {
                        invalidParameterLists.insert(list.at.source);
                        if (invalidValueParameters.insert(param.at.source).second)
                            fail(param.at.source, "type.comptime-parameter", "This type cannot be used for a compile-time value parameter.");
                        return {};
                    }
                    if (concreteType(t) && !checker().hasCompoundHole(t) && !valueParameterType(t)) {
                        invalidParameterLists.insert(list.at.source);
                        if (
                            kind.form == TypeForm::Nominal
                            || kind.form == TypeForm::Array
                            || kind.form == TypeForm::Pointer
                            || kind.form == TypeForm::Closure
                            || kind.form == TypeForm::Nullable
                            || kind.form == TypeForm::Primitive
                        )
                            if (invalidValueParameters.insert(param.at.source).second)
                                fail(param.at.source, "type.comptime-parameter", "This type cannot be used for a compile-time value parameter.");
                        return {};
                    }
                    shape.form = TypeForm::ValueParameter;
                    shape.parts.push_back(t);
                    for (const auto& operand : param.defaults) if (const auto* expr = std::get_if<ExprID>(&operand)) {
                        const auto& node = ast(owner.first).exprs[ungroup(owner.first, *expr).index];
                        if (const auto* literal = std::get_if<LiteralExpr>(&node.syntax); literal && literal->tokenKind == TokenKind::String
                            && interner.text(literal->spelling).starts_with('c'))
                            if (literalComptimeDefaults.insert(node.source).second)
                                fail(node.source, "type.comptime-value", "A text literal's address cannot be used as a compile-time argument.");
                    }
                }
                else if (!param.category) return {};
                append(*param.name, std::move(shape));
                if (param.category && interner.text(*param.category) == "trait") traitKindParameters.insert(generic.parameters.back());
                if (param.category && interner.text(*param.category) == "type") unconstrainedTypeParameters.insert(generic.parameters.back());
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
                value = checker().specializeType(*owner, value);
            }
            if (trait && !result.table[*trait].parts.empty())
                value = checker().substitute(traitParameters.at(*result.table[*trait].declaration), value, result.table[*trait].parts);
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
            if (!whole) {
                if (result.table[value].form == TypeForm::Pack)
                    if (const auto selected = selectedPackElement(*use); selected && *selected < result.table[value].parts.size())
                        return result.table[value].parts[*selected];
                if (use->expansion && (use->expansion == runtimePackPattern
                    || std::ranges::any_of(listPackPatterns, [&](SourceRange at) { return at == *use->expansion; }))) {
                    const auto symbolic = global.bindings.find({at.file, at.begin});
                    const bool runtime = use->expansion == runtimePackPattern;
                    const auto source = runtime || result.table[value].form == TypeForm::Pack
                        ? symbolic == global.bindings.end() ? found->second : symbolic->second : value;
                    auto element = result.table[source];
                    if (element.form == TypeForm::Pack) {
                        element = {TypeForm::Parameter, std::string(interner.text(*use->name))};
                        const auto& pack = result.table[value];
                        if (!pack.parts.empty()) {
                            const auto& first = result.table[pack.parts.front()];
                            if (first.form == TypeForm::ValueArgument)
                                element = {TypeForm::ValueParameter, element.name, {first.parts.front()}};
                        }
                    }
                    element.runtimePackSource = value;
                    if (!runtime) element.packSite = use->expansion;
                    const auto selected = result.table.intern(std::move(element));
                    if (traitKindParameters.contains(source)) traitKindParameters.insert(selected);
                    return selected;
                }
            }
            return value;
        }

        inline bool possibleFieldPack(const NameUse* name) const {
            return name && name->target.kind == "member" && name->name && index.fieldPackNames.contains(*name->name);
        }

        inline ID memberPack(FileID file, ExprID id) {
            const auto& node = ast(file).exprs[id.index];
            const auto* member = std::get_if<MemberExpr>(&node.syntax);
            if (!member || !member->member.name) return deferred;
            auto owner = checker().expression(file, member->operand, fixedType(deferred), false,
                member->dereference ? ExpressionUse::Value : ExpressionUse::Projection);
            if (owner == error) return error;
            if (member->dereference) {
                if (result.table[owner].form != TypeForm::Pointer) return deferred;
                owner = result.table.valueType(result.table[owner].parts.front());
            }
            const auto& selector = *member->member.name;
            const auto pack = checker().fieldPackType(owner, selector.symbol);
            if (result.table[pack].form != TypeForm::Pack) return deferred;
            const auto& members = *membersOf(owner);
            if (!memberVisible(members, selector.symbol, selector.at.source))
                return fail(selector.at.source, "type.private-field", "This field pack is private here.");
            auto& checked = this->record(file, id);
            checked.target = *identityOf(members.names.at(selector.symbol));
            checked.type = pack;
            return pack;
        }

        inline std::optional<std::vector<ExpansionFrame>> expand(SourceRange at) {
            if (!current) fileExpansionEnds[{at.file, at.begin}] = at.end;
            const auto& bindings = names.at(at.file);
            const auto participating = bindings.expansionUses.find(at.begin);
            if (participating == bindings.expansionUses.end()) {
                fail(at, "type.pack-expansion", "This expansion must select at least one pack element.");
                return {};
            }
            const auto outer = expansionContext();
            std::optional<std::size_t> length;
            std::set<SourceRange> counted;
            std::optional<SourceRange> selection;
            for (const auto i : participating->second) {
                const auto& name = bindings.uses[i];
                if (!counted.insert(name.target.binding.value_or(name.range)).second) {
                    selection = name.range;
                    continue;
                }
                std::size_t size = 0;
                if (possibleFieldPack(&name)) {
                    const auto* id = std::get_if<ExprID>(&name.node);
                    if (!id) continue;
                    // Uses are visited operand first. In ...xs.items the receiver
                    // may itself need this expansion before its member can be read.
                    const auto receiver = ast(at.file).exprs[id->index].source;
                    if (selection && receiver.begin <= selection->begin && selection->end <= receiver.end) continue;
                    const auto pack = memberPack(at.file, *id);
                    if (pack == error) return {};
                    if (result.table[pack].form != TypeForm::Pack) continue;
                    size = result.table[pack].parts.size();
                } else if (name.target.kind == "reflection-pack") {
                    const auto pack = checker().reflectionPack(at.file, name);
                    if (!pack || pack->owner.index <= inferred.index) return {};
                    size = pack->length;
                } else {
                    const auto pack = packBinding(&name, true);
                    const auto known = result.table.knownPackLength(pack);
                    if (!known) return {};
                    size = *known;
                }
                selection = name.range;
                if (length && *length != size) {
                    const auto site = current && current->callSite ? *current->callSite : at;
                    fail(site, "type.pack-length", "Packs in a synchronized expansion must have the same length.", {},
                        site == at ? std::vector<DiagnosticRelated>{} : std::vector<DiagnosticRelated>{{at, "Synchronized expansion"}});
                    return {};
                }
                length = size;
            }
            if (!length) {
                if (!checkingDefinitions) fail(at, "type.pack-expansion", "This expansion must select at least one pack element.");
                return {};
            }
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
            const auto length = result.table.knownPackLength(pack);
            if (!length) return deferred;
            const auto usize = result.table.primitive("usize");
            if (checked) {
                checked->builtin = "pack-length";
                // Definition signatures omit runtime pack elements. Their size
                // is unresolved even though the placeholder has no elements.
                const Site binding{name->target.binding->file, name->target.binding->begin};
                if (!checkingDefinitions || !runtimePackBindings.contains(binding))
                    checked->constantBits = *length;
            }
            return usize;
        }

        inline ID packElementPattern(FileID file, ID pack, ExprID bound) {
            const auto array = checker().arrayType(file, pack, bound);
            if (array.index <= inferred.index) return array;
            auto shape = result.table[array];
            shape.form = TypeForm::PackElement;
            shape.packSite = ast(file).exprs[bound.index].source;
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
                rejectPackIndex(at, pack, *bits, dependentUse);
                return {};
            }
            return static_cast<std::size_t>(*bits);
        }

        inline ID rejectPackIndex(SourceRange at, ID pack, std::uint64_t index, std::optional<SourceRange> use) {
            if (use) {
                const auto [failure, fresh] = failedPackIndices.try_emplace(std::tuple{at, pack, index}, *use);
                if (!fresh) {
                    const auto first = failure->second;
                    if (std::ranges::any_of(result.diagnostics, [&](const Diagnostic& issue) {
                        return issue.range == at && issue.code == "type.pack-index" && (at == first || std::ranges::any_of(issue.related, [&](const auto& note) {
                            const auto* site = std::get_if<SourceRange>(&note.location);
                            return site && *site == first;
                        }));
                    })) {
                        explainFailure();
                        return error;
                    }
                    failure->second = *use;
                }
            }
            std::vector<DiagnosticRelated> related;
            if (use && *use != at) related.push_back({*use, "Instantiated here"});
            return fail(at, "type.pack-index", "The index is outside this parameter pack.", {}, std::move(related));
        }

        inline ID valueBinding(const NameUse* use) {
            if (use && use->target.kind == "pack") {
                const auto value = packBinding(use);
                const auto& shape = result.table[value];
                return shape.form == TypeForm::ValueArgument || (shape.form == TypeForm::ValueParameter && shape.runtimePackSource)
                    ? value : deferred;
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

        inline ID declaredComptimePack(const NameUse* name) const {
            if (!name || name->target.kind != "pack" || !name->target.binding) return deferred;
            const Site site{name->target.binding->file, name->target.binding->begin};
            if (runtimePackBindings.contains(site)) return deferred;
            const auto found = global.bindings.find(site);
            return found == global.bindings.end() ? deferred : found->second;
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
                const auto type = traitKindParameters.contains(generic.parameters[slot]) ? checker().traitOperand(file, operand) : checker().typeArgument(file, operand);
                if (expanded && !checkingDefinitions && type.index > inferred.index)
                    if (auto* frame = activeExpansion(at)) frame->comptimeTypes.insert_or_assign(at.begin, type);
                return type;
            }
            const auto want = specializeMember(checker().substitute(generic, pattern.parts.front(), arguments), owner, trait);
            if (want != pattern.parts.front() && concreteType(want) && !valueParameterType(want))
                return fail(at, "type.comptime-parameter", "This type cannot be used for a compile-time value parameter.");
            if (want == error || want == deferred) return want;
            if (!expr) return fail(at, "type.comptime-value", "Supply a compile-time value here.");
            const auto actual = constantExpression(file, *expr, {want, pattern.parts.front()}, true);
            if (actual == error) return error;
            if (checker().hasCompoundHole(want)) { explainFailure(); return error; }
            if (const auto value = knownValue(file, *expr, want); value != deferred) {
                if (ownsLiteralStorage(value)) {
                    if (literalComptimeDefaults.contains(at)) return error;
                    return fail(at, "type.comptime-value", "A text literal's address cannot be used as a compile-time argument.");
                }
                return value;
            }
            const auto binding = valueBinding(use(file, ungroup(file, *expr)));
            if (binding != deferred && result.table[binding].parts.front() == want) return binding;
            if (validatingDefault() && checker().pendingConstant(file, *expr)) return deferred;
            // Preserve dependent arguments of type applications in the signature.
            // A bare deferred ID would discard the entire callable pattern.
            if (typeValueParameter(generic.parameters[slot])) {
                if (auto expression = checker().dependentExpression(file, *expr)) {
                    SemanticType value{TypeForm::ValueExpression, {}, {want}};
                    value.dependentExpression = std::move(expression);
                    return result.table.intern(std::move(value));
                }
            }
            return failConstant(file, *expr, {"type.comptime-value", "The argument must be known at compile time.", ast(file).exprs[expr->index].source});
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
            if (const auto* vars = std::get_if<VariableDecl>(&syntax))
                for (const auto& item : vars->declarators)
                    if (item.comptimeParameters) parameterPattern({file, id.index}, *item.comptimeParameters);
            if (const auto* trait = std::get_if<TraitDecl>(&syntax))
                for (auto child : trait->body.members) {
                    if (const auto* wrapper = std::get_if<MemberDecl>(&ast(file).decls[child.index].syntax)) child = wrapper->declaration;
                    collectGeneric(file, child);
                    if (const auto* op = std::get_if<OperatorDecl>(&ast(file).decls[child.index].syntax); op && op->comptimeParameters)
                        parameterPattern({file, child.index}, *op->comptimeParameters);
                }
            const auto* fn = std::get_if<FunctionDecl>(&syntax);
            if (!fn || !fn->name) return;
            if (fn->comptimeParameters) collectParameters({file, id.index}, *fn->comptimeParameters, generics);
            else if (runtimePacks(fn->parameters)) generics.try_emplace(Site{file, id.index});
        }

        inline void checkInstance(std::size_t instanceID) {
            if (checker().checkpoint) checker().checkpoint();
            if (result.forwarding.contains(instanceID) || result.pointerForwarding.contains(instanceID)) return;
            auto& instance = result.instances[instanceID];
            if (!checksBody({instance.source.file, instance.declaration})) return;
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
                checker().defaultBody({file, instance.declaration}, arguments);
                if (!validatingDefault()) checker().specializeDefault(instance);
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
                        if (op->comptimeParameters || op->condition) checker().validateIndex({file, instance.declaration}, *instance.owner, instance.signature);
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

        inline void collectDefinitionDiagnostics(const DefinitionDependencies& dependencies, const FunctionInstance& frame,
            SourceRange body, std::size_t first, std::vector<Diagnostic>& independent) {
            const auto file = body.file;
            const auto& tree = ast(file);
            const auto overlaps = [&](const auto& ranges, SourceRange at) {
                const auto found = ranges.find(file);
                return found != ranges.end() && std::ranges::any_of(found->second, [&](SourceRange arm) {
                    return arm.begin < at.end && at.begin < arm.end;
                });
            };
            const auto relevantType = [&](this const auto& dependent, ID type) -> bool {
                if (type.index <= inferred.index) return false;
                const auto& shape = result.table[type];
                return !concreteType(type) || shape.form == TypeForm::TraitSelf
                    || std::ranges::any_of(shape.parts, dependent) || std::ranges::any_of(shape.captures, dependent);
            };
            for (const auto& diagnostic : result.diagnostics | std::views::drop(first)) {
                if (diagnostic.severity != DiagnosticSeverity::Error
                    || (!diagnostic.code.starts_with("type.") && !diagnostic.code.starts_with("resolve.") && !diagnostic.code.starts_with("own."))
                    || !containsExposure(body, diagnostic.range)) continue;
                const auto operation = diagnostic.definitionOperation.value_or(body);
                if (overlaps(dependencies.guarded, operation)) continue;
                const bool argumentShape = diagnostic.code == "type.argument-count" || diagnostic.code == "type.argument-name"
                    || diagnostic.code == "type.duplicate-argument";
                const bool shortName = diagnostic.code == "type.unknown-name" && dependentShortNames.contains(diagnostic.range);
                if (argumentShape || shortName) {
                    const bool pendingCall = argumentShape && std::ranges::any_of(tree.exprs, [&](const auto& node) {
                        const auto* call = std::get_if<CallExpr>(&node.syntax);
                        if (!call || !containsExposure(operation, node.source) || !containsExposure(node.source, diagnostic.range)) return false;
                        const auto callee = ungroup(file, call->callee);
                        const auto selected = frame.expressions.find(callee.index);
                        const auto* declaration = selected != frame.expressions.end() && selected->second.target
                            ? &*selected->second.target : identity(use(file, callee));
                        if (declaration) {
                            const auto* fn = std::get_if<FunctionDecl>(&syntaxOf(*declaration));
                            if (fn && fn->condition
                                && dependsOnParameter(ast(declaration->file).exprs[fn->condition->expression.index].source)) return true;
                        }
                        if (diagnostic.code == "type.argument-name") return false;
                        const auto* list = checker().typeArguments(file, callee);
                        const bool runtimePack = std::ranges::any_of(call->arguments.items, &Argument::expansion);
                        const auto expanded = [](const auto& item) {
                            const auto* arg = std::get_if<ComptimeArgument>(&item);
                            return arg && arg->expansion;
                        };
                        const bool comptimePack = list && std::ranges::any_of(list->items, expanded);
                        if (!runtimePack && !comptimePack) return false;
                        if (diagnostic.code == "type.argument-count") return true;
                        const auto repeated = [&](const auto& items, auto argument) {
                            std::set<std::size_t> seen;
                            for (const auto& item : items) {
                                const auto* arg = argument(item);
                                if (!arg || !arg->name) continue;
                                if (!seen.insert(arg->name->symbol.index).second
                                    && containsExposure(arg->at.source, diagnostic.range)) return true;
                            }
                            return false;
                        };
                        if (repeated(call->arguments.items, [](const Argument& item) { return &item; })) return false;
                        return !list || !repeated(list->items, [](const auto& item) { return std::get_if<ComptimeArgument>(&item); });
                    });
                    if (pendingCall) continue;
                    auto proved = diagnostic;
                    proved.context.clear();
                    proved.definitionOperation.reset();
                    std::erase_if(proved.related, [](const DiagnosticRelated& note) { return note.message == "Instantiated here"; });
                    independent.push_back(std::move(proved));
                    continue;
                }
                // A known projection can have a fixed type even when the
                // enclosing record is symbolic. Its direct storage operand
                // supplies the place, and does not participate in conversion
                // or operator lookup for the projected value.
                std::set<std::size_t> projectedPlaces;
                std::set<std::size_t> selectedTraitCallees;
                bool fixedTraitResult = false;
                const auto place = [&](this const auto& descend, ExprID id) -> void {
                    projectedPlaces.insert(id.index);
                    const auto& syntax = tree.exprs[id.index].syntax;
                    if (const auto* group = std::get_if<GroupExpr>(&syntax)) return descend(group->expression);
                    if (const auto* member = std::get_if<MemberExpr>(&syntax); member && !member->handle) {
                        const auto checked = frame.expressions.find(id.index);
                        if (checked != frame.expressions.end() && checked->second.target
                            && (std::holds_alternative<FieldDecl>(syntaxOf(*checked->second.target))
                                || std::holds_alternative<FieldRequirementDecl>(syntaxOf(*checked->second.target)))) descend(member->operand);
                    }
                    if (const auto* item = std::get_if<IndexExpr>(&syntax); item && !item->slice) {
                        const auto checked = frame.expressions.find(item->operand.index);
                        if (checked != frame.expressions.end()) {
                            const auto form = result.table[checked->second.type].form;
                            if (form == TypeForm::Array || form == TypeForm::Slice || form == TypeForm::Pointer) descend(item->operand);
                        }
                    }
                };
                for (const auto& [id, checked] : frame.expressions) {
                    const auto& expression = tree.exprs[id];
                    if (!containsExposure(operation, expression.source)) continue;
                    const bool fixed = checked.definitionType && checked.definitionType->index > inferred.index && !relevantType(*checked.definitionType);
                    if (const auto* call = std::get_if<CallExpr>(&expression.syntax)) {
                        const auto callee = ungroup(file, call->callee);
                        const auto* method = std::get_if<MemberExpr>(&tree.exprs[callee.index].syntax);
                        const auto selected = frame.expressions.find(callee.index);
                        const auto* declaration = selected != frame.expressions.end() && selected->second.traitDeclaration
                            ? std::get_if<FunctionDecl>(&syntaxOf(*selected->second.traitDeclaration)) : nullptr;
                        if (declaration && !declaration->condition) {
                            fixedTraitResult |= diagnostic.code == "type.mismatch" && expression.source == diagnostic.range
                                && fixed && checked.expected.index > inferred.index && !relevantType(checked.expected);
                            selectedTraitCallees.insert(call->callee.index);
                            projectedPlaces.insert(callee.index);
                            projectedPlaces.insert(call->callee.index);
                            if (method && !method->handle) place(method->operand);
                            else if (!declaration->parameters.items.empty() && declaration->parameters.items.front().receiver
                                && !call->arguments.items.empty() && call->arguments.items.front().value)
                                place(*call->arguments.items.front().value);
                        }
                        if ((fixed || frame.defaultMethod) && method && !method->handle && selected != frame.expressions.end() && selected->second.target
                            && std::holds_alternative<FunctionDecl>(syntaxOf(*selected->second.target))) {
                            projectedPlaces.insert(callee.index);
                            projectedPlaces.insert(call->callee.index);
                            place(method->operand);
                        }
                    }
                    const auto* member = std::get_if<MemberExpr>(&expression.syntax);
                    if (!member || member->handle) continue;
                    const bool field = fixed && checked.target && (std::holds_alternative<FieldDecl>(syntaxOf(*checked.target))
                        || std::holds_alternative<FieldRequirementDecl>(syntaxOf(*checked.target)));
                    const bool missing = diagnostic.code == "type.unknown-member" && member->member.name
                        && member->member.name->at.source == diagnostic.range;
                    if (field || missing) place(member->operand);
                }
                if (fixedTraitResult) {
                    auto proved = diagnostic;
                    proved.context.clear();
                    proved.definitionOperation.reset();
                    std::erase_if(proved.related, [](const DiagnosticRelated& note) { return note.message == "Instantiated here"; });
                    independent.push_back(std::move(proved));
                    continue;
                }
                if (dependsOnParameter(operation) && std::ranges::any_of(parameterUses.at(file), [&](const NameUse* use) {
                    return containsExposure(operation, use->range) && std::ranges::none_of(selectedTraitCallees, [&](std::size_t id) {
                        return containsExposure(tree.exprs[id].source, use->range);
                    });
                })) continue;
                if (std::ranges::any_of(names.at(file).uses, [&](const NameUse& use) {
                    const auto& binding = use.target.binding;
                    if (!containsExposure(operation, use.range) || !binding || !dependencies.bindings.contains({binding->file, binding->begin})) return false;
                    if (std::ranges::any_of(projectedPlaces, [&](std::size_t id) { return containsExposure(tree.exprs[id].source, use.range); })) return false;
                    // The initializer of a binding can depend on a parameter
                    // even when the value has a known, fixed type.
                    if (diagnostic.code == "type.mismatch" && std::ranges::any_of(frame.expressions, [&](const auto& entry) {
                        const auto& [id, value] = entry;
                        return tree.exprs[id].source == use.range && value.definitionType
                            && value.definitionType->index > inferred.index && !relevantType(*value.definitionType);
                    })) return false;
                    return true;
                })) continue;
                // A pending branch or pack expansion can take a constant
                // binding's address. The symbolic pass cannot tell whether
                // such a path reaches this use of the binding.
                if (diagnostic.code == "type.comptime-value" && std::ranges::any_of(names.at(file).uses, [&](const NameUse& use) {
                    if (!use.target.binding || !containsExposure(operation, use.range)) return false;
                    const auto exposed = exposures.find({use.target.binding->file, use.target.binding->begin});
                    return exposed != exposures.end() && std::ranges::any_of(exposed->second, [&](SourceRange at) {
                        return overlaps(dependencies.guarded, at) || overlaps(dependencies.packBodies, at);
                    });
                })) continue;
                if (std::ranges::any_of(frame.expressions, [&](const auto& entry) {
                    const auto& [id, value] = entry;
                    return !projectedPlaces.contains(id) && containsExposure(operation, tree.exprs[id].source)
                        && (relevantType(value.definitionType.value_or(value.type)) || relevantType(value.expected));
                })) continue;
                auto proved = diagnostic;
                proved.context.clear();
                proved.definitionOperation.reset();
                std::erase_if(proved.related, [](const DiagnosticRelated& note) { return note.message == "Instantiated here"; });
                independent.push_back(std::move(proved));
            }
        }

        inline void checkConstantDefinitions(FileID file, DeclID id, const VariableDecl& vars,
            const DefinitionDependencies& dependencies, std::vector<Diagnostic>& independent) {
            for (const auto& item : vars.declarators) {
                if (!item.comptimeParameters || !item.name) continue;
                const auto& params = *item.comptimeParameters;
                const auto pattern = parameterPattern({file, id.index}, params);
                if (!pattern || checker().invalidAtConstantDefinition(file, vars.type, item.initializer)) continue;
                const auto& tree = ast(file);
                currentID = result.instances.size();
                auto& frame = result.instances.emplace_back(FunctionInstance{tree.decls[id.index].source, id, pattern->parameters, {}, {}});
                current = &frame;
                for (std::size_t i = 0; i < params.items.size(); ++i) bind(params.items[i].name, fixedType(frame.arguments[i]));
                const auto first = result.diagnostics.size();
                const auto want = checker().valueTypeAt(checker().type(file, vars.type), tree.types[vars.type.index].source);
                constantExpression(file, item.initializer, {want, checker().writtenPattern(file, vars.type, want)});
                collectDefinitionDiagnostics(dependencies, frame, tree.exprs[item.initializer.index].source, first, independent);
                current = nullptr;
                local = {};
            }
        }

        inline GenericDefinitions::OwnershipScope ownershipScope(const DefinitionDependencies& dependencies, const FunctionInstance& frame, SourceRange body) {
            GenericDefinitions::OwnershipScope scope{body.end};
            const auto pending = dependencies.pendingControl.find(body.file);
            if (pending == dependencies.pendingControl.end()) return scope;
            const auto& tree = ast(body.file);
            const auto callCanExit = [&](const auto& expression, const CallExpr& call) {
                const auto id = static_cast<std::size_t>(&expression - tree.exprs.data());
                if (const auto found = frame.expressions.find(id); found != frame.expressions.end()) {
                    const auto type = found->second.type;
                    if (type.index > inferred.index && concreteType(type)) return result.table[type].name == "^";
                }
                const auto* ref = identity(use(body.file, ungroup(body.file, call.callee)));
                if (!ref) return true;
                const auto& node = syntaxOf(*ref);
                const auto* fn = std::get_if<FunctionDecl>(&node);
                if (!fn) return true;
                const auto& written = ast(ref->file).types[fn->result.index].syntax;
                if (const auto* builtin = std::get_if<BuiltinType>(&written)) return interner.text(builtin->spelling) == "^";
                const auto* resolved = use(ref->file, fn->result);
                return !resolved || resolved->target.status != NameStatus::Builtin;
            };
            for (auto at : pending->second) {
                if (!containsExposure(body, at)) continue;
                scope.pending.push_back(at);
                auto first = at.begin;
                if (const auto loops = loopRanges.find(body.file); loops != loopRanges.end())
                    for (const auto& item : loops->second)
                        if (containsExposure(item.first, at)) first = std::min(first, item.first.begin);
                for (const auto& use : names.at(body.file).uses) {
                    if (!use.target.binding || !containsExposure(at, use.range)) continue;
                    const auto [found, added] = scope.uses.emplace(*use.target.binding, first);
                    if (!added) found->second = std::min(found->second, first);
                }
                // A skipped arm that can leave the current path affects the
                // set of incoming states even for bindings it never mentions.
                const bool canLeave = std::ranges::any_of(tree.stmts, [&](const auto& stmt) {
                    return containsExposure(at, stmt.source) && (std::holds_alternative<ReturnStmt>(stmt.syntax)
                        || std::holds_alternative<BreakStmt>(stmt.syntax) || std::holds_alternative<ContinueStmt>(stmt.syntax)
                        || std::holds_alternative<ForStmt>(stmt.syntax) || std::holds_alternative<YieldStmt>(stmt.syntax));
                }) || std::ranges::any_of(tree.exprs, [&](const auto& expr) {
                    if (!containsExposure(at, expr.source)) return false;
                    if (const auto* call = std::get_if<CallExpr>(&expr.syntax)) return callCanExit(expr, *call);
                    return std::holds_alternative<UnwrapExpr>(expr.syntax);
                });
                if (canLeave) scope.before = std::min(scope.before, first);
            }
            return scope;
        }

        // Check definitions with symbolic parameters in a private copy.
        // Only proved independent diagnostics are returned to compilation.
        inline void checkDefinitions(GenericDefinitions* definitions, const DefinitionDependencies& dependencies,
            std::vector<Diagnostic>& independent, std::optional<std::pair<ID, ID>> implementation = {}) try {
            checkingDefinitions = true;
            recordingDefinitionBranches = definitions && !definitions->ownershipOnly;
            definitionPendingMatches = dependencies.pendingMatches;
            std::erase_if(result.duplication, [&](const auto& item) { return !concreteType(item.first); });
            for (auto& [file, types] : result.files) types.aliasApplications.clear();
            result.checkedBranches.clear();
            for (const auto& [file, input] : index.files) {
                for (std::size_t i = 0; i < input->ast.decls.size(); ++i) {
                    if (checker().checkpoint && i % 64 == 0) checker().checkpoint();
                    if (!checksBody({file, DeclID{i}})) continue;
                    const auto& node = input->ast.decls[i];
                    if (const auto* vars = std::get_if<VariableDecl>(&node.syntax)) {
                        checkConstantDefinitions(file, DeclID{i}, *vars, dependencies, independent);
                        continue;
                    }
                    const auto* fn = std::get_if<FunctionDecl>(&node.syntax);
                    const auto* op = std::get_if<OperatorDecl>(&node.syntax);
                    const auto* destructor = cursorBody ? std::get_if<DestructorDecl>(&node.syntax) : nullptr;
                    if (!cursorBody && fn && definitions && !definitions->ownershipOnly && !input->compilerProvided) {
                        // An uninstantiated body may bind the pack with zero elements.
                        // Keep its written element type for the unused-name check.
                        for (const auto& parameter : fn->parameters.items) {
                            if (!parameter.pack || parameter.expansion || !parameter.transfer || !parameter.name || !parameter.type) continue;
                            const auto first = result.diagnostics.size();
                            const auto element = checker().runtimeParameterType(file, parameter);
                            result.diagnostics.resize(first);
                            definitions->ownedPackElements.emplace(parameter.name->at.source, element);
                        }
                    }
                    if ((!fn || !fn->name || !fn->body) && (!op || !op->result || !op->body) && !destructor) continue;
                    const bool publish = dependencies.bodies.contains({file, i});
                    if ((!definitions || definitions->ownershipOnly) && !publish) continue;
                    const auto* params = fn && fn->comptimeParameters ? &*fn->comptimeParameters
                        : op && op->comptimeParameters ? &*op->comptimeParameters : nullptr;
                    const auto enclosing = owners.find({file, i});
                    const auto defaultTrait = checker().defaultTraits.find({file, i});
                    const bool isDefault = defaultTrait != checker().defaultTraits.end();
                    std::optional<ID> owner;
                    if (isDefault) owner = checker().traitSelf(defaultTrait->second);
                    else if (implementation) owner = implementation->first;
                    else if (enclosing != owners.end()) {
                        const auto site = enclosing->second;
                        const auto args = typeParameters.find(site);
                        if (args != typeParameters.end()) {
                            const auto& declaration = ast(site.first).decls[site.second].syntax;
                            const auto* record = std::get_if<TypeDecl>(&declaration);
                            const auto& name = record ? record->name : std::get<EnumDecl>(declaration).name;
                            if (!name) continue;
                            auto pattern = result.table[checker().nominal({site.first, DeclID{site.second}}, *name)];
                            pattern.parts = args->second.parameters;
                            owner = result.table.intern(std::move(pattern));
                        }
                        else if (params || (cursorBody && fn && runtimePacks(fn->parameters))) owner = checker().ownerType(file, DeclID{i});
                        else continue;
                    }
                    else if (!params && !(cursorBody && fn && runtimePacks(fn->parameters))) continue;

                    auto arguments = isDefault ? std::vector<ID>{*owner, defaultTrait->second}
                        : owner ? result.table[*owner].parts : std::vector<ID>{};
                    if (params) {
                        const auto ownArguments = generics.find({file, i});
                        if (ownArguments != generics.end()) arguments.append_range(ownArguments->second.parameters);
                        else if (op || isDefault) {
                            const auto pattern = checker().methodPattern({file, DeclID{i}});
                            if (!pattern) continue;
                            arguments.append_range(pattern->parameters);
                        }
                        else continue;
                    }
                    const auto slot = result.instances.size();
                    auto& frame = result.instances.emplace_back(FunctionInstance{node.source, DeclID{i}, std::move(arguments), {}, {}});
                    frame.owner = owner;
                    if (isDefault) {
                        frame.trait = defaultTrait->second;
                        frame.defaultMethod = true;
                    }
                    else if (implementation) frame.trait = implementation->second;

                    try {
                        current = &frame;
                        currentID = slot;
                        frame.signature = destructor ? result.table.primitive("void") :
                            isDefault ? checker().traitSignature({file, DeclID{i}}, *owner, frame.trait,
                            std::vector<ID>(frame.arguments.begin() + 2, frame.arguments.end()))
                            : implementation ? checker().traitSignature({file, DeclID{i}}, *owner, frame.trait,
                                params ? std::vector<ID>(frame.arguments.end() - params->items.size(), frame.arguments.end()) : std::vector<ID>{})
                            : checker().signature(file, fn ? fn->result : *op->result, fn ? fn->parameters : op->parameters,
                                TypeForm::Closure, owner.value_or(deferred));
                        if (frame.signature.index > inferred.index) {
                            const auto first = result.diagnostics.size();
                            checkInstance(slot);
                            if (publish)
                                collectDefinitionDiagnostics(dependencies, frame, ast(file).stmts[(fn ? *fn->body : *op->body).index].source,
                                    first, independent);
                            if (definitions) {
                                if (!definitions->ownershipOnly) definitions->bodies.push_back(slot);
                                if (publish) {
                                    definitions->ownershipBodies.push_back(slot);
                                    definitions->ownershipScopes.emplace(slot, ownershipScope(dependencies, frame, node.source));
                                }
                            }
                        }
                        current = nullptr;
                        local = {};
                        checker().editorBranchSources.clear();
                    } catch (const InstantiationLimit&) {
                        // A speculative check must not stop ordinary editor analysis.
                        if (definitions) definitions->types = std::move(result);
                        return;
                    }
                }
            }
            if (!definitions) return;
            if (cursorBody) {
                checker().recordCursorMethods();
                definitions->types = std::move(result);
                return;
            }
            // A field can name another specialization without needing its layout.
            // Inspect checked types, leaving field discovery to the recursive duplication query.
            const auto checkedTypes = result.table.size();
            for (std::size_t i = 0; i < checkedTypes; ++i) {
                const ID id{i};
                checker().duplication(id);
                if (definitions->ownershipOnly) continue;
                const auto* members = membersOf(id);
                if (!members || result.table[id].parts.empty()) continue;
                if (members->enumeration && concreteType(id) && !result.enums.contains(id))
                    for (auto ref : members->blocks) checker().checkEnum(ref, std::get<EnumDecl>(ast(ref.file).decls[ref.declaration.index].syntax), id);
            }
            definitions->types = std::move(result);
        } catch (const InstantiationLimit&) {
            if (definitions) {
                definitions->bodies.clear();
                definitions->ownershipBodies.clear();
                definitions->ownershipScopes.clear();
                definitions->ownedPackElements.clear();
            }
        }
    };
} // namespace AOO::Frontend