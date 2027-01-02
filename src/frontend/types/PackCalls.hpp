#pragma once

#include "ArgumentDeduction.hpp"

namespace AOO::Frontend {
    template<typename Derived>
    struct PackCalls : ArgumentDeduction<TypeChecker> {
        using ArgumentDeduction<TypeChecker>::ArgumentDeduction;

    protected:
        inline Derived& checker() { return static_cast<Derived&>(*this); }

        struct PackSource {
            ID selection;
            bool sequence = false;
            std::optional<std::size_t> binding;
            std::vector<ID> fixed;
            std::size_t prefix = 0;
            std::optional<ID> remainder;

            inline std::optional<std::size_t> length(const TypeTable& table, const Deduction& deduction) const {
                if (remainder) return {};
                if (binding) {
                    if (const auto length = table.knownPackLength(deduction.types[*binding])) return fixed.size() + *length;
                    return {};
                }
                if (sequence) return fixed.size();
                return {};
            }

            inline std::optional<std::size_t> deducedElement(std::size_t element, std::size_t count) const {
                if (binding && element >= prefix && element < count - (fixed.size() - prefix))
                    return element - prefix;
                return {};
            }

            inline ID fixedElement(std::size_t element, std::size_t count, ID uniform) const {
                if (!sequence) return uniform;
                return fixed[element < prefix ? element : element - (count - fixed.size())];
            }
        };

        struct RuntimePack {
            std::vector<PackSource> sources;
            std::optional<SourceRange> calculationBoundary;

            inline std::optional<std::size_t> length(const TypeTable& table, const Deduction& deduction) const {
                for (const auto& source : sources)
                    if (const auto length = source.length(table, deduction)) return length;
                return {};
            }
        };

        inline PackSource runtimePackSource(ID selection, ID written, const GenericFunction& generic, bool preserveUnbound) {
            const auto& table = result.table;
            const auto binding = [&](ID parameter) -> std::optional<std::size_t> {
                const auto found = std::ranges::find(generic.parameters, parameter);
                if (found == generic.parameters.end() || !packParameters.contains(parameter)) return {};
                return found - generic.parameters.begin();
            };
            const auto& shape = table[written];
            const auto unbound = [&](ID parameter) -> PackSource {
                const auto slot = binding(parameter);
                return {.selection = selection, .binding = slot,
                    .remainder = preserveUnbound && !slot ? std::optional{parameter} : std::nullopt};
            };
            if (shape.form != TypeForm::Pack) return unbound(written);
            if (const auto parameter = table.identityPackExpansion(written)) return unbound(*parameter);
            if (preserveUnbound && table.packExpansion(written)) return {.selection = selection, .remainder = written};
            PackSource pack{selection, true};
            for (const auto part : shape.parts) {
                const auto parameter = table.identityPackExpansion(part);
                const auto slot = parameter ? binding(*parameter) : std::nullopt;
                if (slot) {
                    pack.binding = slot;
                    pack.prefix = pack.fixed.size();
                } else if (preserveUnbound && table.packExpansion(part)) {
                    if (!parameter || pack.remainder) return {.selection = selection, .remainder = written};
                    pack.remainder = parameter;
                    pack.prefix = pack.fixed.size();
                } else pack.fixed.push_back(table.valueType(part));
            }
            return pack;
        }

        inline RuntimePack runtimePack(ID written, const GenericFunction& generic, bool preserveUnbound = false) {
            RuntimePack result;
            const auto& table = this->result.table;
            if (table[written].form == TypeForm::Pack || packParameters.contains(written)) {
                result.sources.push_back(runtimePackSource(written, written, generic, preserveUnbound));
                return result;
            }
            const auto visit = [&](this const auto& visit, ID id) -> void {
                const auto& shape = table[id];
                if (shape.form == TypeForm::Pack && shape.dependentExpression) return;
                if (shape.runtimePackSource) {
                    if (std::ranges::find(result.sources, id, &PackSource::selection) == result.sources.end())
                        result.sources.push_back(runtimePackSource(id, *shape.runtimePackSource, generic, preserveUnbound));
                    return;
                }
                for (auto part : shape.parts) visit(part);
                for (auto capture : shape.captures) visit(capture);
                if (shape.lengthParameter) visit(*shape.lengthParameter);
                if (shape.dependentExpression && shape.dependentExpression->runtimeBoundary) {
                    result.calculationBoundary = shape.dependentExpression->runtimeBoundary;
                    for (auto selection : shape.dependentExpression->runtimeSelections) visit(selection);
                }
            };
            visit(written);
            return result;
        }

        template<typename Element>
        inline ID projectRuntimePack(const RuntimePack& pack, ID pattern, Element element, std::optional<std::size_t> index = {}) {
            if (pack.sources.empty()) return pattern;
            if (pack.sources.size() == 1 && pack.sources.front().selection == pattern) return element(pack.sources.front());
            GenericFunction projection;
            std::vector<ID> arguments;
            for (const auto& source : pack.sources) {
                const auto actual = element(source);
                if (actual == source.selection) continue;
                projection.parameters.push_back(source.selection);
                arguments.push_back(actual);
            }
            const auto selected = index && pack.calculationBoundary ? std::optional{std::pair{*pack.calculationBoundary, *index}} : std::nullopt;
            if (arguments.empty() && !selected) return pattern;
            struct RestoreElement {
                std::optional<std::pair<SourceRange, std::size_t>>& index;
                std::optional<std::pair<SourceRange, std::size_t>> previous;
                ~RestoreElement() { index = previous; }
            } restore{projectedRuntimeElement, std::exchange(projectedRuntimeElement, selected)};
            return substitute(projection, pattern, arguments, nullptr, true);
        }

        inline bool checkPackLengths(const RuntimePack& pack, const Deduction& deduction, SourceRange at) {
            const auto length = pack.length(result.table, deduction);
            if (!length) return true;
            for (const auto& source : pack.sources)
                if (const auto other = source.length(result.table, deduction); other && other != length) {
                    fail(at, "type.pack-length", "Packs selected by this parameter must have the same length.");
                    return false;
                }
            return true;
        }

        struct DistributionSlot {
            std::size_t parameter;
            std::optional<std::size_t> fixed;
            bool fromEnd = false;
            bool expansion = false;
        };

        inline void addRuntimeSlots(std::vector<ArgumentSlot>& available, std::vector<DistributionSlot>& slots,
            std::size_t parameter, bool pack, bool optional, const RuntimePack& pattern, const Deduction& deduction) {
            const auto length = pattern.length(result.table, deduction);
            std::size_t prefix = 0, suffix = 0;
            if (!length) for (const auto& source : pattern.sources) {
                prefix = std::max(prefix, source.prefix);
                suffix = std::max(suffix, source.fixed.size() - source.prefix);
            }
            if (prefix || suffix) {
                const auto first = available.size();
                for (std::size_t i = 0; i < prefix; ++i) {
                    available.push_back({false, false});
                    slots.push_back({parameter, i});
                }
                available.push_back({true, false});
                slots.push_back({.parameter = parameter, .expansion = true});
                for (auto i = suffix; i > 0; --i) {
                    available.push_back({false, false});
                    slots.push_back({parameter, i, true});
                }
                if (optional) {
                    available[first].optional = true;
                    available[first].defaultSpan = available.size() - first;
                }
            } else {
                available.push_back({pack, optional, length});
                slots.push_back({parameter});
            }
        }

        inline ID runtimeParameterPattern(const RuntimePack& pack, const DistributionSlot& slot, std::size_t element,
            const Deduction& deduction, ID uniform) {
            const auto& table = result.table;
            const auto length = pack.length(table, deduction);
            if (length && (element >= *length || std::ranges::any_of(pack.sources, [&](const auto& source) {
                return *length < source.fixed.size();
            }))) return error;
            return projectRuntimePack(pack, uniform, [&](const PackSource& source) {
                const auto unknown = source.binding && table[source.selection].form == TypeForm::Pack
                    ? deduction.generic.parameters[*source.binding] : source.selection;
                if (slot.fixed) {
                    if (!slot.fromEnd && *slot.fixed < source.prefix) return source.fixed[*slot.fixed];
                    if (slot.fromEnd && *slot.fixed <= source.fixed.size() - source.prefix)
                        return source.fixed[source.fixed.size() - *slot.fixed];
                    return unknown;
                }
                if (!length || slot.expansion) return unknown;
                if (const auto index = source.deducedElement(element, *length)) {
                    const auto& bound = table[deduction.types[*source.binding]];
                    return bound.form == TypeForm::Pack ? bound.parts[*index] : unknown;
                }
                return source.fixedElement(element, *length, source.selection);
            }, length ? std::optional{element} : std::nullopt);
        }

        inline GenericFunction runtimeMatcher(const GenericFunction& generic, const RuntimePack& pack) {
            auto matcher = generic;
            for (const auto& source : pack.sources)
                if (std::ranges::find(matcher.parameters, source.selection) == matcher.parameters.end())
                    matcher.parameters.push_back(source.selection);
            return matcher;
        }

        using RuntimeElements = std::vector<std::optional<std::vector<ID>>>;

        inline bool allocateRuntimeElements(const PackSource& source, std::size_t count, const Deduction& deduction,
            RuntimeElements& elements, SourceRange at, auto mismatchSite) {
            if (count < source.fixed.size() || (source.sequence && !source.binding && count != source.fixed.size())) {
                fail(at, "type.argument-distribution", "These arguments cannot be assigned to the parameters.");
                return false;
            }
            if (!source.binding) return true;
            const auto binding = *source.binding;
            const auto length = count - source.fixed.size();
            auto& types = elements[binding];
            if (!types) {
                const auto& pack = result.table[deduction.types[binding]];
                types = pack.form == TypeForm::Pack ? pack.parts : std::vector<ID>(length, deferred);
            }
            if (types->size() == length) return true;
            fail(mismatchSite(types->size()), "type.pack-length", "The number of arguments must equal the number of types in the parameter pack.");
            return false;
        }

        inline bool deduceRuntimeElement(const RuntimePack& pack, ID pattern, std::size_t element, std::size_t count,
            ID actual, const Deduction& deduction, RuntimeElements& elements, SourceRange at) {
            if (actual == error) return false;
            if (actual.index <= inferred.index || result.table[actual].name == "^") return true;
            if (pack.sources.size() == 1 && pack.sources.front().selection == pattern) {
                const auto& source = pack.sources.front();
                if (const auto position = source.deducedElement(element, count)) {
                    auto& value = (*elements[*source.binding])[*position];
                    actual = result.table.valueType(actual);
                    if (value == deferred) value = actual;
                    if (result.table.accepts(value, actual, true)) return true;
                    fail(at, deduction.fixed[*source.binding] ? "type.mismatch" : "type.deduction-conflict",
                        typeMismatch(result.table.spelling(value), result.table.spelling(actual)));
                    return false;
                }
            }
            auto matcher = runtimeMatcher(deduction.generic, pack);
            auto types = deduction.types;
            types.resize(matcher.parameters.size(), deferred);
            std::vector<bool> fixed(types.size(), true);
            std::map<ID, ID> replacements;
            for (const auto& source : pack.sources) {
                ID selected;
                if (const auto index = source.deducedElement(element, count)) {
                    const auto slot = std::ranges::find(matcher.parameters, source.selection) - matcher.parameters.begin();
                    const auto binding = *source.binding;
                    selected = (*elements[binding])[*index];
                    types[slot] = selected;
                    fixed[slot] = deduction.fixed[binding] && selected != deferred;
                    if (!fixed[slot]) selected = source.selection;
                } else selected = source.fixedElement(element, count, source.selection);
                if (selected != source.selection) replacements.emplace(source.selection, selected);
            }
            const auto projected = projectRuntimePack(pack, pattern, [&](const PackSource& source) {
                const auto found = replacements.find(source.selection);
                return found == replacements.end() ? source.selection : found->second;
            });
            const auto matched = matcher.match(result.table, result.table.valueType(projected), result.table.valueType(actual), types, fixed);
            if (matched != GenericFunction::Match::Success) {
                if (matched == GenericFunction::Match::Conflict)
                    fail(at, "type.deduction-conflict", "The arguments deduce different types for the same pack element.");
                else mismatch(at, projected, actual);
                return false;
            }
            for (const auto& source : pack.sources) {
                if (const auto index = source.deducedElement(element, count)) {
                    const auto slot = std::ranges::find(matcher.parameters, source.selection) - matcher.parameters.begin();
                    auto& previous = (*elements[*source.binding])[*index];
                    if (previous != deferred && previous != types[slot]) {
                        fail(at, "type.deduction-conflict", "The arguments deduce different types for the same pack element.");
                        return false;
                    }
                    previous = types[slot];
                }
            }
            return true;
        }

        inline ID instantiatedRuntimeElement(const RuntimePack& pack, ID pattern, std::size_t element, std::size_t count,
            const RuntimeElements& elements) {
            return projectRuntimePack(pack, pattern, [&](const PackSource& source) {
                if (const auto position = source.deducedElement(element, count)) return (*elements[*source.binding])[*position];
                return source.fixedElement(element, count, source.selection);
            }, element);
        }

        inline ID packedCallable(const Parameters& params, SourceRange at, Deduction& deduction, ID expected, std::vector<std::size_t>& slots) {
            const auto& generic = deduction.generic;
            auto& table = result.table;
            const auto pattern = table[generic.signature];
            const auto context = table[expected];
            std::vector<ArgumentSlot> available;
            std::vector<DistributionSlot> distribution;
            std::vector<RuntimePack> packs(params.items.size());
            for (std::size_t i = 0; i < params.items.size(); ++i) {
                const auto written = table.valueType(pattern.parts[i + 1]);
                if (params.items[i].pack) packs[i] = runtimePack(written, generic);
                if (!checkPackLengths(packs[i], deduction, at)) return error;
                addRuntimeSlots(available, distribution, i, params.items[i].pack, false, packs[i], deduction);
            }
            if (expected == deferred) {
                for (std::size_t i = 0; i < available.size(); ++i) {
                    const auto& slot = available[i];
                    if (slot.pack && !slot.length)
                        return fail(at, "type.callable-signature", "Supply an expected closure type to determine the runtime pack length.");
                    slots.insert(slots.end(), slot.length.value_or(1), distribution[i].parameter);
                }
            } else {
                const auto count = context.parts.size() - 1;
                const auto plan = distributePrefix(available, count, std::vector<bool>(count),
                    [&](std::size_t slot, std::size_t parameter, std::size_t element, bool) {
                        const auto& distributed = distribution[slot];
                        slot = distributed.parameter;
                        if (pattern.transfers[slot] != context.transfers[parameter]) return false;
                        const auto& pack = packs[slot];
                        const auto written = runtimeParameterPattern(pack, distributed, element, deduction, table.valueType(pattern.parts[slot + 1]));
                        const auto actual = table.valueType(context.parts[parameter + 1]);
                        if ((table[pattern.parts[slot + 1]].form == TypeForm::Mutable) != (table[context.parts[parameter + 1]].form == TypeForm::Mutable)) return false;
                        if (written == error) return false;
                        const auto matcher = runtimeMatcher(generic, pack);
                        auto trial = deduction.types;
                        auto fixed = deduction.fixed;
                        trial.resize(matcher.parameters.size(), deferred);
                        fixed.resize(matcher.parameters.size());
                        return matcher.match(table, written, actual, trial, fixed) == GenericFunction::Match::Success;
                    });
                if (plan.result != ArgumentDistribution::Unique)
                    return fail(at, "type.callable-signature", plan.result == ArgumentDistribution::Ambiguous
                        ? "The closure parameters have more than one distribution among the runtime packs."
                        : "The closure parameters cannot be distributed among the function's parameters.");
                for (const auto slot : plan.slots) slots.push_back(distribution[slot].parameter);
            }
            auto shape = pattern;
            shape.parts.resize(1);
            shape.transfers.clear();
            RuntimeElements elements(deduction.types.size());
            std::size_t index = 0;
            for (std::size_t i = 0; i < params.items.size(); ++i) {
                const auto end = std::ranges::upper_bound(slots, i) - slots.begin();
                const auto count = static_cast<std::size_t>(end) - index;
                const auto& pack = packs[i];
                const auto written = table.valueType(pattern.parts[i + 1]);
                for (const auto& source : pack.sources)
                    if (!allocateRuntimeElements(source, count, deduction, elements, at, [&](std::size_t) { return at; })) return error;
                if (expected != deferred && !pack.sources.empty())
                    for (std::size_t j = 0; j < count; ++j)
                        if (!deduceRuntimeElement(pack, written, j, count, table.valueType(context.parts[index + j + 1]), deduction, elements, at))
                            return error;
                index += count;
            }
            for (std::size_t i = 0; i < elements.size(); ++i) if (elements[i]) {
                if (std::ranges::find(*elements[i], deferred) != elements[i]->end())
                    return fail(at, "type.deduction-missing", "The type of a closure parameter pack element cannot be deduced.");
                deduction.types[i] = table.pack(*elements[i]);
                deduction.fixed[i] = true;
            }
            for (std::size_t i = 0; i < params.items.size(); ++i) {
                const auto count = static_cast<std::size_t>(std::ranges::count(slots, i));
                const auto written = table.valueType(pattern.parts[i + 1]);
                const bool writable = table[pattern.parts[i + 1]].form == TypeForm::Mutable;
                for (std::size_t j = 0; j < count; ++j)
                    shape.parts.push_back(bindingType(instantiatedRuntimeElement(packs[i], written, j, count, elements), writable));
                shape.transfers.insert(shape.transfers.end(), count, pattern.transfers[i]);
            }
            // A return such as Ts[0] can be resolved once the closure
            // parameters have fixed Ts. Leave other parameters deducible.
            auto known = generic.parameters;
            for (std::size_t i = 0; i < known.size(); ++i)
                if (deduction.types[i] != deferred) known[i] = deduction.types[i];
            shape.parts.front() = substitute(generic, shape.parts.front(), known);
            if (shape.parts.front().index <= inferred.index) return shape.parts.front();
            return table.intern(std::move(shape));
        }

        inline std::vector<ID> memberInstanceArguments(const std::vector<ID>& deduced,
            ID owner, std::size_t aliasParameters) const {
            auto arguments = result.table[owner].parts;
            arguments.insert(arguments.end(), deduced.begin() + aliasParameters, deduced.end());
            return arguments;
        }

        inline ID genericValue(FileID file, TypeOrExpr id, DeclarationRef ref, const FunctionDecl& fn,
            const ComptimeParameterList& params, const GenericFunction& generic, ID expected,
            std::optional<ID> ownerPattern = {}, ID explicitOwner = deferred, std::optional<std::size_t> aliasParameters = {}) {
            if (generic.signature.index <= inferred.index) {
                if (generic.signature == error) explainFailure();
                return generic.signature;
            }
            auto shaped = generic;
            Deduction deduction{params, shaped};
            deduction.spellings.resize(deduction.types.size());
            const auto* expr = std::get_if<ExprID>(&id);
            auto* checked = expr ? &record(file, *expr) : nullptr;
            const auto traitOwner = checked ? checked->traitOwner : std::nullopt;
            const auto trait = checked ? checked->trait : std::nullopt;
            if (explicitOwner != deferred) {
                if (explicitOwner == error) return error;
                const auto& bound = result.table[explicitOwner].parts;
                if (bound.size() > deduction.types.size()) return deferred;
                std::copy(bound.begin(), bound.end(), deduction.types.begin());
                std::fill_n(deduction.fixed.begin(), bound.size(), true);
            }
            ComptimeDefaultSites defaults;
            if (const auto* list = typeArguments(file, id)) {
                if (!fn.comptimeParameters) return fail(list->at.source, "type.argument-count", "This member takes no compile-time arguments.");
                if (auto issue = explicitArguments(file, *list, *fn.comptimeParameters, generic, deduction.types, deduction.fixed, defaults,
                    explicitOwner == deferred ? traitOwner : std::optional{explicitOwner}, trait,
                    &deduction.pending, &deduction.argumentPatterns, {}, &deduction.spellings)) return *issue;
            }
            const auto at = operandRange(file, id);
            const auto context = expectedClosureType(expected);
            std::vector<std::size_t> slots;
            if (runtimePacks(fn.parameters)) {
                shaped.signature = packedCallable(fn.parameters, at, deduction, context, slots);
                if (shaped.signature.index <= inferred.index) return shaped.signature;
            }
            const auto sig = deduceSignature(file, id, fixedType(deferred), deduction, DeductionMode::Final,
                ownerPattern, traitOwner, trait, nullptr, context);
            if (sig.index <= inferred.index) return sig;
            std::optional<ID> owner;
            if (ownerPattern) owner = runtimeType(substitute(generic, *ownerPattern, deduction.types));
            if (!requirements(params, deduction.types, at, owner ? owner : traitOwner, trait)) return error;
            recordComptimeDefaults(defaults, deduction.types);
            if (!checked) return sig;
            const auto firstNewInstance = result.instances.size();
            if (traitOwner && trait) {
                if (validatingDefault()) return deferred;
                const auto concrete = runtimeType(*traitOwner);
                const auto query = implementation(concrete, runtimeType(*trait), at);
                if (query.failed) return error;
                const auto* impl = query.value;
                if (!impl) return deferred;
                for (auto& argument : deduction.types) argument = runtimeType(argument);
                const auto target = traitMethod(concrete, *impl, ref, at, deduction.types,
                    runtimePacks(fn.parameters) ? runtimeType(sig) : deferred, slots);
                if (!target) return error;
                checked->target = target->declaration;
                checked->instance = target->instance;
            }
            else {
                checked->target = ref;
                const auto canonical = aliasParameters ? std::optional{memberInstanceArguments(deduction.types, *owner, *aliasParameters)} : std::nullopt;
                checked->instance = functionInstance(at, ref, canonical ? *canonical : deduction.types, runtimeType(sig), owner, slots);
            }
            if (!checked->instance) return error;
            if (!aliasParameters && *checked->instance >= firstNewInstance) result.instances[*checked->instance].callSpelling = deduction.spellings;
            checked->comptimeSpelling = std::move(deduction.spellings);
            return sig;
        }

        inline bool compatibleContextualPattern(FileID file, ExprID expr, ID want) {
            auto& table = result.table;
            const auto& shape = table[want];
            if (want.index <= inferred.index || shape.form == TypeForm::Parameter || shape.form == TypeForm::PackElement
                || shape.form == TypeForm::TraitSelf || shape.form == TypeForm::DependentType) return true;
            expr = ungroup(file, expr);
            if (literals(file).matches(expr)) return literals(file).fits(expr, want);
            const auto& syntax = ast(file).exprs[expr.index].syntax;
            if (const auto* literal = std::get_if<LiteralExpr>(&syntax)) {
                const auto token = interner.text(literal->spelling);
                if (token == "void") return shape.form == TypeForm::Nullable;
                if (literal->tokenKind == TokenKind::String) {
                    if (shape.form != TypeForm::Array && shape.form != TypeForm::Slice
                        && shape.form != TypeForm::Pointer && shape.form != TypeForm::Nullable) return false;
                    if (shape.form == TypeForm::Array && concreteType(shape.parts.front()))
                        return compatibleQuote(token, false, want, false);
                } else if (literal->tokenKind == TokenKind::Character) return false;
            }
            const auto* members = membersOf(want);
            if (const auto* initializer = std::get_if<InitializerExpr>(&syntax)) {
                if (shape.form == TypeForm::Array) {
                    if (initializer->named) return false;
                    if (!shape.length || initializer->hole) return true;
                    if (std::ranges::any_of(initializer->items, [](const InitializerItem& item) { return item.expansion || item.spread; }))
                        return true;
                    if (std::ranges::none_of(initializer->items, [](const InitializerItem& item) { return item.repeat.has_value(); }))
                        return initializer->items.size() == *shape.length;
                    const auto fits = [&]() -> std::optional<bool> {
                        auto remaining = *shape.length;
                        for (const auto& item : initializer->items) {
                            const auto count = item.repeat ? literalRepeatCount(file, *item.repeat) : std::optional<std::uint64_t>{1};
                            if (!count) return {};
                            if (!*count || *count > remaining) return false;
                            remaining -= *count;
                        }
                        return remaining == 0;
                    }();
                    if (fits) return *fits;
                    return argumentTrial([&](Derived& trial) {
                        auto remaining = *shape.length;
                        const auto usize = trial.result.table.primitive("usize");
                        for (const auto& item : initializer->items) {
                            std::uint64_t count = 1;
                            if (item.repeat) {
                                if (trial.expression(file, *item.repeat, fixedType(usize)) == error) return error;
                                const auto bits = trial.record(file, *item.repeat).constantBits;
                                if (!bits || !*bits) return error;
                                count = *bits;
                            }
                            if (count > remaining) return error;
                            remaining -= count;
                        }
                        return remaining == 0 ? want : error;
                    });
                }
                if (!members) return false;
                if (members->enumeration) return initializer->named && initializer->items.empty();
                if (!initializer->named) return members->positional;
                return std::ranges::all_of(initializer->items, [&](const InitializerItem& item) {
                    return !item.field || members->names.contains(item.field->symbol);
                });
            }
            const NameExpr* name = std::get_if<NameExpr>(&syntax);
            if (const auto* call = std::get_if<CallExpr>(&syntax))
                name = std::get_if<NameExpr>(&ast(file).exprs[ungroup(file, call->callee).index].syntax);
            if (name && name->name)
                return members && members->enumeration && members->names.contains(name->name->symbol);
            return true;
        }

        inline RuntimeDistribution packCall(
            FileID file, DeclarationRef ref, const FunctionDecl& fn, const NormalizedCall& call,
            Deduction& deduction, DeductionMode mode, bool receiver, Expected expected,
            std::optional<ID> owner, std::optional<ID> trait
        ) {
            RuntimeDistribution result;
            struct RestoreUse {
                std::optional<SourceRange>& site;
                std::optional<SourceRange> previous;
                ~RestoreUse() { site = previous; }
            } restore{dependentUse, std::exchange(dependentUse, call.arguments.at.source)};
            const auto& params = fn.parameters;
            const auto& arguments = call.arguments.items;
            const auto& generic = deduction.generic;
            const auto& pattern = this->result.table[generic.signature];
            auto& table = this->result.table;
            result.slots.resize(arguments.size());
            result.actual.resize(arguments.size());
            std::vector<bool> fixed(params.items.size());
            if (receiver) fixed.front() = true;
            const auto limit = namedSuffix(arguments, params, result.slots, fixed);
            if (!limit) return result;

            const auto count = static_cast<std::size_t>(std::ranges::find_if(arguments, [](const Argument& a) { return a.name.has_value(); }) - arguments.begin());
            const auto first = static_cast<std::size_t>(receiver);
            std::vector<RuntimePack> packs(params.items.size());
            for (std::size_t slot = first; slot < params.items.size(); ++slot) {
                if (!params.items[slot].pack) continue;
                packs[slot] = runtimePack(table.valueType(pattern.parts[slot + 1]), generic);
            }
            for (std::size_t i = count; i < arguments.size(); ++i) {
                if (arguments[i].useDefault && params.items[result.slots[i]].defaults.empty()) {
                    fail(arguments[i].at.source, "type.argument-default", "This parameter has no default value.");
                    return result;
                }
            }
            // Explicit auto fixes the pack to its defaults before distribution.
            // Leave an unbound pack available as a pattern for runtime deduction.
            const auto offset = deduction.types.size() - deduction.params.items.size();
            for (std::size_t slot = offset; slot < deduction.types.size(); ++slot) {
                if (!deduction.fixed[slot] || deduction.types[slot] != deferred || !deduction.params.items[slot - offset].pack) continue;
                deduction.types[slot] = defaultArgument(deduction.params, generic, deduction.types, slot, owner, trait);
                if (deduction.types[slot] == error) return result;
            }
            std::vector<ArgumentSlot> available;
            std::vector<DistributionSlot> distribution;
            for (const auto& pack : packs)
                if (!checkPackLengths(pack, deduction, call.arguments.at.source)) return result;
            for (std::size_t slot = first; slot < *limit; ++slot) {
                const auto& param = params.items[slot];
                addRuntimeSlots(available, distribution, slot, param.pack, !param.defaults.empty(), packs[slot], deduction);
            }
            std::vector<bool> defaults;
            std::vector<ArgumentKind> kinds(arguments.size(), ArgumentKind::Contextual);
            for (std::size_t i = 0; i < arguments.size(); ++i) {
                const auto& arg = arguments[i];
                defaults.push_back(arg.useDefault);
                if (!arg.value) continue;
                if (auto actual = call.checked(i)) {
                    result.actual[i] = actual;
                    kinds[i] = ArgumentKind::Typed;
                    continue;
                }
                const auto expressionID = *arg.value;
                kinds[i] = argumentKind(file, expressionID);
                if (kinds[i] != ArgumentKind::Typed) continue;
                const auto* prefix = std::get_if<PrefixExpr>(&ast(file).exprs[ungroup(file, expressionID).index].syntax);
                const auto use = prefix && interner.text(prefix->operation) == "~" ? ExpressionUse::Consuming : ExpressionUse::Value;
                result.actual[i] = inExpansion(call.frames[i], [&] { return expression(file, expressionID, fixedType(deferred), false, use); });
                if (*result.actual[i] == error) return result;
            }
            auto known = deduction.types;
            for (std::size_t i = 0; i < known.size(); ++i)
                if (known[i] == deferred) known[i] = generic.parameters[i];
            std::vector<ID> patterns;
            std::vector<ID> knownPatterns;
            std::vector<GenericFunction> matchers;
            patterns.reserve(params.items.size());
            for (std::size_t slot = 0; slot < params.items.size(); ++slot) {
                patterns.push_back(table.valueType(pattern.parts[slot + 1]));
                knownPatterns.push_back(substitute(generic, patterns.back(), known));
                if (knownPatterns.back() == error) return result;
                matchers.push_back(runtimeMatcher(generic, packs[slot]));
            }
            std::map<std::pair<std::size_t, ID>, bool> compatibility;
            bool invalidPattern = false;
            const auto accept = [&](std::size_t index, std::size_t argument, std::size_t element, bool started) {
                const auto& distributed = distribution[index];
                const auto slot = distributed.parameter;
                const auto& arg = arguments[argument];
                const auto& param = params.items[slot];
                if (arg.useDefault) return !started && available[index].optional;
                const auto& pack = packs[slot];
                auto want = pack.sources.empty() ? knownPatterns[slot]
                    : runtimeParameterPattern(pack, distributed, element, deduction, patterns[slot]);
                if (want == error) return false;
                want = substitute(generic, want, known);
                if (want == error) {
                    invalidPattern = true;
                    return false;
                }
                const auto& matcher = matchers[slot];
                auto match = [&](TypeTable& typesTable, ID actual) {
                    auto inferredTypes = deduction.types;
                    auto fixed = deduction.fixed;
                    inferredTypes.resize(matcher.parameters.size(), deferred);
                    fixed.resize(matcher.parameters.size());
                    const auto fit = matcher.match(typesTable, want, actual, inferredTypes, fixed);
                    return fit == GenericFunction::Match::Success
                        || (!pack.sources.empty() && fit == GenericFunction::Match::Conflict);
                };
                if (!result.actual[argument]) {
                    if (!arg.value) return false;
                    const auto known = concreteType(want);
                    if (known) {
                        if (const auto compatible = compatibleLiteral(file, *arg.value, want, false)) return *compatible;
                    }
                    const auto [entry, fresh] = compatibility.try_emplace({argument, want});
                    if (!fresh) return entry->second;
                    if (!known && kinds[argument] != ArgumentKind::GenericCall)
                        return entry->second = inExpansion(call.frames[argument], [&] { return compatibleContextualPattern(file, *arg.value, want); });
                    if (!known && table[want].form == TypeForm::Parameter) return entry->second = true;
                    entry->second = argumentTrial([&](Derived& trial) {
                        return trial.inExpansion(call.frames[argument], [&] {
                            if (known) return trial.expression(file, *arg.value, fixedType(want), true,
                                param.transfer ? ExpressionUse::Consuming : ExpressionUse::Value);
                            const auto actual = trial.nestedCallType(file, *arg.value, DeductionMode::Independent);
                            if (actual == error) return error;
                            if (trial.result.table[actual].name == "^") return want;
                            return match(trial.result.table, actual) ? want : error;
                        });
                    });
                    return entry->second;
                }
                const auto actual = *result.actual[argument];
                if (table[actual].name == "^") return true;
                if (concreteType(want)) return table.accepts(want, actual, true);
                if (pack.sources.size() == 1) {
                    const auto& source = pack.sources.front();
                    if (source.binding && (want == source.selection || want == generic.parameters[*source.binding])) return true;
                }
                return match(table, actual);
            };
            const auto plan = distributePrefix(available, count, defaults, accept);
            if (invalidPattern) return result;
            if (plan.result != ArgumentDistribution::Unique) {
                const auto at = count ? arguments[plan.conflict].at.source : call.arguments.at.source;
                if (plan.result == ArgumentDistribution::None && count && defaults[plan.conflict]
                    && std::ranges::none_of(available, &ArgumentSlot::optional)) {
                    fail(at, "type.argument-default", "This parameter has no default value.");
                    return result;
                }
                fail(at, plan.result == ArgumentDistribution::None ? "type.argument-distribution" : "type.argument-ambiguity",
                    plan.result == ArgumentDistribution::None ? "These arguments cannot be assigned to the parameters."
                    : "These arguments can be assigned to more than one parameter. Use a type suffix, a cast or a named argument.");
                return result;
            }
            std::vector<std::vector<std::size_t>> received(params.items.size());
            for (std::size_t i = 0; i < arguments.size(); ++i) {
                if (i < count) result.slots[i] = distribution[plan.slots[i]].parameter;
                received[result.slots[i]].push_back(i);
            }
            const auto useDefaults = [&](std::size_t slot) {
                const auto& incoming = received[slot];
                return (incoming.empty() || arguments[incoming.front()].useDefault) && !params.items[slot].defaults.empty();
            };
            const auto countOf = [&](std::size_t slot) {
                return useDefaults(slot) ? params.items[slot].defaults.size() : received[slot].size();
            };
            const auto atElement = [&](std::size_t slot, std::size_t element) {
                const auto& incoming = received[slot];
                if (incoming.empty()) return call.arguments.at.source;
                return arguments[incoming[useDefaults(slot) ? 0 : element]].at.source;
            };
            // Only the lengths are shared at first. Accumulate all sources of
            // each element's type before supplying context or taking defaults.
            RuntimeElements elements(deduction.types.size());
            for (std::size_t slot = first; slot < params.items.size(); ++slot) {
                for (const auto& source : packs[slot].sources)
                    if (!allocateRuntimeElements(source, countOf(slot), deduction, elements, call.arguments.at.source, [&](std::size_t size) {
                        return countOf(slot) ? atElement(slot, std::min(countOf(slot) - 1, size)) : call.arguments.at.source;
                    })) return result;
            }
            std::set<std::pair<std::size_t, std::size_t>> divergingElements;
            std::map<std::pair<std::size_t, std::size_t>, SourceRange> elementSites;
            const bool jointDeduction = std::ranges::any_of(elements, [](const auto& values) { return values.has_value(); });
            const auto collectOrdinary = [&](std::size_t slot, std::size_t arg) {
                if (!result.actual[arg]) return true;
                auto arguments = deduction.types;
                std::vector<bool> fixed(arguments.size(), true);
                for (std::size_t i = 0; i < elements.size(); ++i) if (elements[i] && !deduction.fixed[i]) {
                    arguments[i] = deferred;
                    fixed[i] = false;
                }
                if (generic.match(table, patterns[slot], *result.actual[arg], arguments, fixed) != GenericFunction::Match::Success) return true;
                for (std::size_t i = 0; i < elements.size(); ++i) {
                    if (!elements[i] || fixed[i] || table[arguments[i]].form != TypeForm::Pack) continue;
                    const auto& types = table[arguments[i]].parts;
                    auto& values = *elements[i];
                    if (types.size() == values.size()) {
                        bool conflict = false;
                        for (std::size_t j = 0; j < types.size(); ++j) {
                            if (values[j] == deferred) values[j] = types[j];
                            else conflict |= values[j] != types[j];
                        }
                        if (!conflict) continue;
                    }
                    fail(call.arguments.items[arg].at.source,
                        "type.deduction-conflict", "The arguments deduce different types for the same parameter pack.");
                    return false;
                }
                return true;
            };
            const auto defaultElement = [&](ExprID expr, DeductionMode mode) {
                // Defaults are written in the callee's declaration scope.
                FunctionInstance evaluation{ast(ref.file).decls[ref.declaration.index].source, ref.declaration, {}, {}, {}};
                evaluation.owner = owner;
                evaluation.trait = trait;
                auto* caller = std::exchange(current, &evaluation);
                auto callerScope = std::exchange(local, {});
                constantCallers.push_back({caller, currentID, &callerScope});
                for (std::size_t i = offset; i < deduction.types.size(); ++i)
                    bind(deduction.params.items[i - offset].name, fixedType(deduction.types[i]));
                const auto kind = argumentKind(ref.file, expr);
                ID actual = deferred;
                if (kind == ArgumentKind::GenericCall) actual = nestedCallType(ref.file, expr, mode);
                else if (kind == ArgumentKind::Typed || (mode != DeductionMode::Independent && kind == ArgumentKind::Quoted))
                    actual = constantExpression(ref.file, expr, fixedType(deferred), true);
                local = std::move(callerScope);
                current = caller;
                constantCallers.pop_back();
                return actual;
            };
            const auto collect = [&](bool contextual) {
                for (std::size_t slot = first; slot < params.items.size(); ++slot) {
                    const auto& pack = packs[slot];
                    if (pack.sources.empty()) {
                        if (jointDeduction && !contextual && !params.items[slot].pack && !received[slot].empty()
                            && !collectOrdinary(slot, received[slot].front())) return false;
                        continue;
                    }
                    const auto count = countOf(slot);
                    for (std::size_t i = 0; i < count; ++i) {
                        bool missing = false, selected = false;
                        for (const auto& source : pack.sources) if (const auto position = source.deducedElement(i, count)) {
                            selected = true;
                            missing |= (*elements[*source.binding])[*position] == deferred;
                            elementSites.try_emplace(std::pair{*source.binding, *position}, atElement(slot, i));
                        }
                        if (!selected || (contextual && !missing)) continue;
                        const auto nestedMode = contextual ? DeductionMode::WithDefaults : DeductionMode::Independent;
                        if (useDefaults(slot)) {
                            if (missing && !deduceRuntimeElement(pack, patterns[slot], i, count,
                                defaultElement(params.items[slot].defaults[i], nestedMode), deduction, elements,
                                ast(ref.file).exprs[params.items[slot].defaults[i].index].source)) return false;
                            continue;
                        }
                        const auto arg = received[slot][i];
                        if (contextual && result.actual[arg]) continue;
                        auto actual = result.actual[arg].value_or(deferred);
                        if (!result.actual[arg]) {
                            const auto expr = *arguments[arg].value;
                            if (kinds[arg] == ArgumentKind::GenericCall)
                                actual = inExpansion(call.frames[arg], [&] { return nestedCallType(file, expr, nestedMode); });
                            else if (contextual && kinds[arg] == ArgumentKind::Quoted) {
                                const auto projected = instantiatedRuntimeElement(pack, patterns[slot], i, count, elements);
                                const auto& shape = table[projected];
                                const auto encoding = shape.form == TypeForm::Array
                                    ? table.wrap(TypeForm::Array, concreteType(shape.parts.front()) ? shape.parts.front() : table.primitive("u8"))
                                    : deferred;
                                actual = inExpansion(call.frames[arg], [&] { return expression(file, expr, fixedType(encoding)); });
                            }
                        }
                        if (table[actual].name == "^" && pack.sources.size() == 1 && pack.sources.front().selection == patterns[slot]) {
                            const auto& source = pack.sources.front();
                            if (const auto position = source.deducedElement(i, count)) divergingElements.emplace(*source.binding, *position);
                        }
                        if (!deduceRuntimeElement(pack, patterns[slot], i, count, actual, deduction, elements,
                            ast(file).exprs[arguments[arg].value->index].source)) return false;
                        if (actual.index > inferred.index) result.actual[arg] = actual;
                    }
                }
                return true;
            };
            if (!collect(false)) return result;
            if (expected.type != deferred && expected.type != inferred && mode != DeductionMode::Independent) {
                auto contextual = deduction.types;
                if (generic.match(table, table.valueType(pattern.parts.front()), expected.type, contextual, deduction.fixed, true)
                    == GenericFunction::Match::Success) {
                    for (std::size_t binding = 0; binding < elements.size(); ++binding) {
                        auto& types = elements[binding];
                        const auto& value = table[contextual[binding]];
                        if (!types || deduction.fixed[binding] || value.form != TypeForm::Pack || value.parts.size() != types->size()) continue;
                        for (std::size_t i = 0; i < types->size(); ++i)
                            if ((*types)[i] == deferred) (*types)[i] = value.parts[i];
                    }
                }
            }
            if (mode != DeductionMode::Independent && !collect(true)) return result;
            for (std::size_t binding = 0; binding < elements.size(); ++binding) {
                auto& types = elements[binding];
                if (!types) continue;
                const auto* param = binding < offset ? nullptr : &deduction.params.items[binding - offset];
                if (!deduction.fixed[binding] && param && !param->defaults.empty()
                    && (types->empty() || std::ranges::find(*types, deferred) != types->end())
                    && mode != DeductionMode::Independent) {
                    const auto fallback = defaultArgument(deduction.params, generic, deduction.types, binding, owner, trait);
                    if (fallback == error) return result;
                    if (table[fallback].form == TypeForm::Pack) {
                        const auto& defaults = table[fallback].parts;
                        if (defaults.size() != types->size()) {
                            fail(call.arguments.at.source, "type.pack-length", "The default type pack length differs from the runtime pack length.");
                            return result;
                        }
                        for (std::size_t i = 0; i < defaults.size(); ++i)
                            if ((*types)[i] == deferred) (*types)[i] = defaults[i];
                    }
                }
                if (!deduction.fixed[binding] && (!param || param->defaults.empty())) {
                    for (std::size_t i = 0; i < types->size(); ++i)
                        if ((*types)[i] == deferred && divergingElements.contains({binding, i})) (*types)[i] = table.primitive("^");
                }
                if (const auto missing = std::ranges::find(*types, deferred); missing != types->end()) {
                    if (mode != DeductionMode::Final) result.signature = deferred;
                    else {
                        fail(elementSites.at({binding, missing - types->begin()}), "type.deduction-missing", "The type of this pack element cannot be deduced.");
                    }
                    return result;
                }
                deduction.types[binding] = table.pack(*types);
                deduction.fixed[binding] = true;
            }
            auto shape = pattern;
            shape.parts.resize(1);
            shape.transfers.clear();
            for (std::size_t slot = 0; slot < params.items.size(); ++slot) {
                const auto& param = params.items[slot];
                const auto& incoming = received[slot];
                const auto written = table.valueType(pattern.parts[slot + 1]);
                if (!param.pack && !param.receiver && incoming.empty() && !useDefaults(slot)) {
                    fail(call.arguments.at.source, "type.argument-count", "The call is missing an argument.");
                    return result;
                }
                if (!incoming.empty() && arguments[incoming.front()].useDefault)
                    result.defaultArguments.emplace(incoming.front(), slot);
                const auto count = param.pack ? countOf(slot) : 1;
                for (std::size_t i = 0; i < count; ++i) {
                    const auto index = shape.transfers.size();
                    const auto& pack = packs[slot];
                    const auto element = instantiatedRuntimeElement(pack, written, i, count, elements);
                    shape.parts.push_back(bindingType(element, table[pattern.parts[slot + 1]].form == TypeForm::Mutable));
                    shape.transfers.push_back(param.transfer);
                    result.parameterSlots.push_back(slot);
                    if (useDefaults(slot)) result.defaults.emplace_back(index, param.defaults[i]);
                    else if (!incoming.empty()) {
                        const auto arg = incoming[i];
                        result.slots[arg] = index;
                        if (arguments[arg].value)
                            for (const auto& source : pack.sources) if (const auto position = source.deducedElement(i, count))
                                result.deductions.try_emplace(std::pair{*source.binding, *position}, ast(file).exprs[arguments[arg].value->index].source);
                    }
                }
            }
            result.signature = table.intern(std::move(shape));
            return result;
        }

        inline ID genericCall(
            FileID file,
            ExprID id,
            const CallExpr& call,
            Expected expected,
            DeclarationRef ref,
            const FunctionDecl& fn,
            const ComptimeParameterList& params,
            const GenericFunction& generic,
            DeductionMode mode,
            std::optional<ID> ownerPattern = {},
            ID explicitOwner = deferred,
            std::string_view receiver = {},
            const NormalizedCall* prepared = nullptr,
            std::optional<std::size_t> aliasParameters = {}
        ) {
            if (generic.signature.index <= inferred.index) {
                if (generic.signature == error) explainFailure();
                return generic.signature;
            }
            const auto callee = ungroup(file, call.callee);
            auto shaped = generic;
            Deduction deduction{params, shaped};
            deduction.spellings.resize(deduction.types.size());
            if (checkingDefinitions && std::ranges::any_of(call.arguments.items, &Argument::expansion)
                && !checkNamedArguments(call.arguments.items, &fn.parameters)) return error;
            const auto diagnostics = result.diagnostics.size();
            const auto localArguments = prepared ? std::nullopt : normalizeCall(file, call.arguments);
            const auto* normalized = prepared ? prepared : localArguments ? &*localArguments : nullptr;
            if (!normalized) return result.diagnostics.size() == diagnostics ? deferred : error;
            auto& types = deduction.types;
            if (explicitOwner != deferred) {
                if (explicitOwner == error) return error;
                const auto& bound = result.table[explicitOwner].parts;
                if (bound.size() > types.size()) return deferred;
                std::copy(bound.begin(), bound.end(), types.begin());
                std::fill_n(deduction.fixed.begin(), bound.size(), true);
                if (current) {
                    const auto owner = receiverPattern(file, callee, explicitOwner);
                    const auto& arguments = result.table[owner].parts;
                    if (arguments.size() == bound.size()) std::copy(arguments.begin(), arguments.end(), deduction.argumentPatterns.begin());
                }
            }
            const auto* explicitList = typeArguments(file, callee);
            ComptimeDefaultSites defaults;
            if (explicitList || !normalized->pieces.empty()) {
                const ComptimeArgumentList empty{call.arguments.at, {}, {}};
                const auto& list = explicitList ? *explicitList : empty;
                if (!fn.comptimeParameters) return fail(list.at.source, "type.argument-count", "This function takes no compile-time arguments.");
                const auto& method = record(file, callee);
                const auto owner = explicitOwner == deferred ? method.traitOwner : std::optional{explicitOwner};
                if (auto issue = explicitArguments(file, list, *fn.comptimeParameters, generic, types, deduction.fixed, defaults, owner,
                    method.trait, &deduction.pending, &deduction.argumentPatterns, normalized->pieces, &deduction.spellings)) return *issue;
            }

            RuntimeDistribution distribution;
            const bool packed = runtimePacks(fn.parameters);
            if (packed) {
                const auto& selection = record(file, callee);
                distribution = packCall(file, ref, fn, *normalized, deduction, mode, !receiver.empty(), expected,
                    explicitOwner == deferred ? selection.traitOwner : std::optional{explicitOwner}, selection.trait);
                if (distribution.signature.index <= inferred.index) return distribution.signature;
                shaped.signature = distribution.signature;
            }
            else {
                if (!distribute(normalized->arguments, &fn.parameters, fn.parameters.items.size(), distribution.slots, !receiver.empty())) return error;
                distribution.actual.resize(distribution.slots.size());
            }
            auto& checkedCall = record(file, id);
            checkedCall.arguments.emplace();
            checkedCall.argumentSlots = distribution.slots;
            checkedCall.parameterSlots = distribution.parameterSlots;
            checkedCall.runtimeDefaults.clear();
            checkedCall.mutableVoidParameters.clear();
            for (const auto& [slot, value] : distribution.defaults) checkedCall.runtimeDefaults.emplace(slot, value);
            const auto& patterns = result.table[shaped.signature].parts;
            for (std::size_t i = 0; i < distribution.slots.size(); ++i) {
                const auto& arg = normalized->arguments.items[i];
                const auto slot = distribution.slots[i];
                if (arg.useDefault) {
                    const auto parameter = packed ? distribution.defaultArguments.at(i) : slot;
                    recordDefault(arg.at, ProgramTypes::RuntimeDefault{&fn.parameters.items[parameter], callee, parameter, expansionContext().path});
                }
                if (!arg.value) continue;
                const auto actual = normalized->checked(i);
                checkedCall.arguments->push_back({*arg.value, arg.at.source, slot, normalized->frames[i].path});
                deduction.inputs.push_back({
                    *arg.value,
                    result.table.valueType(patterns[slot + 1]),
                    actual ? ArgumentKind::Typed : argumentKind(file, *arg.value),
                    packed ? (result.table[shaped.signature].transfers[slot] ? ExpressionUse::Consuming : ExpressionUse::Value)
                        : parameterUse(&fn, slot, result.table[shaped.signature]),
                    actual ? actual : distribution.actual[i], &normalized->frames[i]
                });
            }
            const auto& selection = record(file, callee);
            const auto signature = deduceSignature(file, id, expected, deduction, mode, ownerPattern, selection.traitOwner, selection.trait);
            if (checkingDefinitions && signature != error) record(file, callee).symbolicArguments = types;
            if (signature != error) recordComptimeDefaults(defaults, types);
            const bool symbolicTrait = checkingDefinitions && mode == DeductionMode::Final && !speculative
                && selection.traitOwner && selection.trait && !fn.condition
                && (!concreteType(*selection.traitOwner) || !concreteType(*selection.trait));
            if (symbolicTrait && signature != error) {
                const auto known = signature == deferred ? generic.signature : signature;
                const auto output = result.table[known].parts.front();
                if (signature != deferred || concreteType(output)) {
                    recordGroupedCallee(file, call.callee, callee);
                    return output;
                }
            }
            if (signature.index <= inferred.index) {
                recordGroupedCallee(file, call.callee, callee);
                return signature;
            }
            std::optional<ID> owner;
            if (ownerPattern) owner = substitute(generic, *ownerPattern, types);
            const auto source = ast(file).exprs[id.index].source;
            const auto validate = [&] {
                ArgumentFailure rejected;
                if (requirements(params, types, source, owner ? owner : selection.traitOwner, selection.trait, &rejected)) return true;
                if (rejected.parameter) {
                    const auto parameter = types.size() - params.items.size()
                        + static_cast<std::size_t>(rejected.parameter - params.items.data());
                    auto at = source;
                    if (const auto found = distribution.deductions.find({parameter, rejected.element}); found != distribution.deductions.end())
                        at = found->second;
                    else if (!deduction.fixed[parameter]) {
                        std::vector<bool> locked(types.size(), true);
                        locked[parameter] = false;
                        for (const auto& input : deduction.inputs) {
                            if (!input.actual) continue;
                            std::vector<ID> evidence(types.size(), deferred);
                            if (generic.match(result.table, input.pattern, *input.actual, evidence, locked) != GenericFunction::Match::Success
                                || runtimeType(evidence[parameter]) != rejected.argument) continue;
                            at = ast(file).exprs[input.id.index].source;
                            break;
                        }
                    }
                    argumentFailure(at, rejected);
                }
                return false;
            };
            if (current && current->defaultMethod) {
                if (!validate()) return error;
                if (validatingDefault()) return result.table[signature].parts.front();
                for (auto& argument : types) argument = runtimeType(argument);
                if (owner) owner = runtimeType(*owner);
            }
            if (!validate()) return error;
            if (selection.builtin == "dispatch-pack" && selection.trait) {
                const auto trait = runtimeType(*selection.trait);
                const auto slot = packedDispatchSlot(trait, ref, runtimeType(signature), distribution.parameterSlots, source);
                auto& target = record(file, callee);
                target.type = signature;
                target.category = ValueCategory::Prvalue;
                target.dispatchSlot = slot;
                auto& checked = record(file, id);
                checked.target = ref;
                checked.receiver = receiver;
                checked.builtin = "dispatch";
                checked.dispatchSlot = slot;
                checked.dispatchComponent = target.dispatchComponent;
                recordGroupedCallee(file, call.callee, callee);
                return result.table[signature].parts.front();
            }
            std::optional<std::size_t> instance;
            const auto firstNewInstance = result.instances.size();
            const auto traitReceiver = selection.traitReceiver;
            TypedExpression calleeInfo{signature};
            const auto& parts = result.table[signature].parts;
            for (std::size_t slot = 0; slot + 1 < parts.size(); ++slot) {
                const auto parameter = packed ? distribution.parameterSlots[slot] : slot;
                if (result.table[parts[slot + 1]].name == "void" && mutableParameter(ref.file, fn.parameters.items[parameter]))
                    checkedCall.markMutableVoidParameter(slot);
            }
            if (checkingDefinitions) calleeInfo.symbolicArguments = types;
            if (selection.traitOwner && selection.trait) {
                const auto concrete = runtimeType(*selection.traitOwner);
                const auto query = implementation(concrete, runtimeType(*selection.trait), source);
                if (query.failed) return error;
                const auto* impl = query.value;
                if (!impl) return deferred;
                if (!requirements(params, types, source, concrete, impl->identity)) return error;
                calleeInfo.traitDeclaration = ref;
                if (!packed && traitSignature(ref, concrete, impl->identity, types, &calleeInfo) == error) return error;
                const auto method = traitMethod(concrete, *impl, ref, source, types,
                    packed ? runtimeType(signature) : deferred, distribution.parameterSlots);
                if (!method) return error;
                instance = method->instance;
                ref = method->declaration;
            }
            else {
                const auto canonical = aliasParameters ? std::optional{memberInstanceArguments(types, *owner, *aliasParameters)} : std::nullopt;
                instance = functionInstance(source, ref, canonical ? *canonical : types, runtimeType(signature), owner, distribution.parameterSlots);
            }
            if (!instance) return error;
            calleeInfo.instance = instance;
            if (!aliasParameters && *instance >= firstNewInstance) result.instances[*instance].callSpelling = deduction.spellings;
            calleeInfo.comptimeSpelling = std::move(deduction.spellings);
            calleeInfo.target = ref;
            calleeInfo.receiver = receiver;
            calleeInfo.traitReceiver = traitReceiver;
            calleeInfo.category = ValueCategory::Prvalue;
            record(file, callee) = std::move(calleeInfo);
            recordGroupedCallee(file, call.callee, callee);
            record(file, id).receiver = receiver;
            record(file, id).target = ref;
            record(file, id).instance = instance;
            return result.table[signature].parts.front();
        }
    };
} // namespace AOO::Frontend