#pragma once

#include "ArgumentDeduction.hpp"

namespace AOO::Frontend {
    template<typename Derived>
    struct PackCalls : ArgumentDeduction<TypeChecker> {
        using ArgumentDeduction<TypeChecker>::ArgumentDeduction;

    protected:
        inline Derived& checker() { return static_cast<Derived&>(*this); }

        struct RuntimePack {
            bool sequence = false;
            std::optional<std::size_t> binding;
            std::vector<ID> fixed;
            std::size_t prefix = 0;

            inline std::optional<std::size_t> length(const TypeTable& table, const Deduction& deduction) const {
                if (binding) {
                    const auto& pack = table[deduction.types[*binding]];
                    if (pack.form == TypeForm::Pack && !pack.packPatternParameter)
                        return fixed.size() + pack.parts.size();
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

        inline RuntimePack runtimePack(ID written, const GenericFunction& generic) {
            const auto& table = result.table;
            const auto binding = [&](ID parameter) -> std::optional<std::size_t> {
                const auto found = std::ranges::find(generic.parameters, parameter);
                if (found == generic.parameters.end() || !packParameters.contains(parameter)) return {};
                return found - generic.parameters.begin();
            };
            const auto& shape = table[written];
            if (shape.form != TypeForm::Pack) return {.binding = binding(written)};
            if (const auto parameter = table.identityPackExpansion(written)) return {.binding = binding(*parameter)};
            RuntimePack pack{.sequence = true};
            for (const auto part : shape.parts) {
                const auto parameter = table.identityPackExpansion(part);
                const auto slot = parameter ? binding(*parameter) : std::nullopt;
                if (slot) {
                    pack.binding = slot;
                    pack.prefix = pack.fixed.size();
                } else pack.fixed.push_back(table.valueType(part));
            }
            return pack;
        }

        struct DistributionSlot {
            std::size_t parameter;
            std::optional<ID> fixed;
            bool expansion = false;
        };

        inline void addRuntimeSlots(std::vector<ArgumentSlot>& available, std::vector<DistributionSlot>& slots,
            std::size_t parameter, bool pack, bool optional, const RuntimePack& pattern, const Deduction& deduction) {
            const auto length = pattern.length(result.table, deduction);
            if (!length && pattern.binding && !pattern.fixed.empty()) {
                const auto first = available.size();
                for (std::size_t i = 0; i <= pattern.fixed.size(); ++i) {
                    if (i == pattern.prefix) {
                        available.push_back({true, false});
                        slots.push_back({parameter, {}, true});
                    }
                    if (i < pattern.fixed.size()) {
                        available.push_back({false, false});
                        slots.push_back({parameter, pattern.fixed[i]});
                    }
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
            if (slot.fixed) return *slot.fixed;
            if (slot.expansion) return deduction.generic.parameters[*pack.binding];
            const auto& table = result.table;
            const auto length = pack.length(table, deduction);
            if (!length) return uniform;
            if (element >= *length) return error;
            if (const auto index = pack.deducedElement(element, *length))
                return table.valueType(table[deduction.types[*pack.binding]].parts[*index]);
            return pack.fixedElement(element, *length, uniform);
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
                        if (pack.binding && written == generic.parameters[*pack.binding]) return true;
                        auto trial = deduction.types;
                        return generic.match(table, written, actual, trial, deduction.fixed) == GenericFunction::Match::Success;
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
            std::size_t index = 0;
            for (std::size_t i = 0; i < params.items.size(); ++i) {
                const auto end = std::ranges::upper_bound(slots, i) - slots.begin();
                const auto count = static_cast<std::size_t>(end) - index;
                const auto& pack = packs[i];
                if (const auto binding = pack.binding) {
                    std::vector<ID> elements;
                    if (expected != deferred) {
                        for (std::size_t j = pack.prefix; j < count - (pack.fixed.size() - pack.prefix); ++j)
                            elements.push_back(table.valueType(context.parts[index + j + 1]));
                        const auto typePack = table.pack(elements);
                        if (deduction.types[*binding] != deferred && deduction.types[*binding] != typePack)
                            return fail(at, "type.deduction-conflict", "The closure parameters deduce different elements for the same type pack.");
                        deduction.types[*binding] = typePack;
                        deduction.fixed[*binding] = true;
                    }
                }
                const bool writable = table[pattern.parts[i + 1]].form == TypeForm::Mutable;
                for (std::size_t j = 0; j < count; ++j)
                    shape.parts.push_back(bindingType(runtimeParameterPattern(pack, {i}, j, deduction,
                        table.valueType(pattern.parts[i + 1])), writable));
                shape.transfers.insert(shape.transfers.end(), count, pattern.transfers[i]);
                index += count;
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
            Deduction& deduction, DeductionMode mode, bool receiver,
            std::optional<ID> owner, std::optional<ID> trait
        ) {
            RuntimeDistribution result;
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
            patterns.reserve(params.items.size());
            for (std::size_t slot = 0; slot < params.items.size(); ++slot)
                patterns.push_back(substitute(generic, table.valueType(pattern.parts[slot + 1]), known));
            std::map<std::pair<std::size_t, ID>, bool> compatibility;
            const auto accept = [&](std::size_t index, std::size_t argument, std::size_t element, bool started) {
                const auto& distributed = distribution[index];
                const auto slot = distributed.parameter;
                const auto& arg = arguments[argument];
                const auto& param = params.items[slot];
                if (arg.useDefault) return !started && available[index].optional;
                const auto& pack = packs[slot];
                auto want = runtimeParameterPattern(pack, distributed, element, deduction, patterns[slot]);
                if (want == error) return false;
                if (distributed.fixed || pack.sequence) want = substitute(generic, want, known);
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
                            auto types = deduction.types;
                            return generic.match(trial.result.table, want, actual, types, deduction.fixed) == GenericFunction::Match::Success
                                ? want : error;
                        });
                    });
                    return entry->second;
                }
                const auto actual = *result.actual[argument];
                if (concreteType(want)) return table.accepts(want, actual, true) || table[actual].name == "^";
                if (pack.binding && want == generic.parameters[*pack.binding]) return true;
                auto inferredTypes = deduction.types;
                return generic.match(table, want, actual, inferredTypes, deduction.fixed) == GenericFunction::Match::Success;
            };
            const auto plan = distributePrefix(available, count, defaults, accept);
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
            std::vector<std::optional<std::vector<ID>>> elements(deduction.types.size());
            for (std::size_t slot = first; slot < params.items.size(); ++slot) {
                const auto& pattern = packs[slot];
                const auto count = countOf(slot);
                if (count < pattern.fixed.size() || (pattern.sequence && !pattern.binding && count != pattern.fixed.size())) {
                    fail(call.arguments.at.source, "type.argument-distribution", "These arguments cannot be assigned to the parameters.");
                    return result;
                }
                if (!pattern.binding) continue;
                const auto binding = *pattern.binding;
                const auto length = count - pattern.fixed.size();
                auto& types = elements[binding];
                if (!types) {
                    const auto& pack = table[deduction.types[binding]];
                    types = pack.form == TypeForm::Pack ? pack.parts : std::vector<ID>(length, deferred);
                }
                if (types->size() != length) {
                    const auto at = countOf(slot) ? atElement(slot, std::min(countOf(slot) - 1, types->size())) : call.arguments.at.source;
                    fail(at, "type.pack-length", "The number of arguments must equal the number of types in the parameter pack.");
                    return result;
                }
            }
            std::set<std::pair<std::size_t, std::size_t>> divergingElements;
            const auto acceptElement = [&](std::size_t slot, std::size_t i, std::size_t position, ID actual) {
                if (actual == error) return false;
                if (actual.index <= inferred.index) return true;
                const auto binding = *packs[slot].binding;
                if (table[actual].name == "^") {
                    divergingElements.emplace(binding, position);
                    return true;
                }
                actual = table.valueType(actual);
                auto& element = (*elements[binding])[position];
                if (element == deferred) element = actual;
                if (table.accepts(element, actual, true)) return true;
                const auto at = useDefaults(slot) ? ast(ref.file).exprs[params.items[slot].defaults[i].index].source
                    : ast(file).exprs[arguments[received[slot][i]].value->index].source;
                fail(at, deduction.fixed[binding] ? "type.mismatch" : "type.deduction-conflict",
                    typeMismatch(table.spelling(element), table.spelling(actual)));
                return false;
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
                    if (!pack.binding) continue;
                    const auto binding = *pack.binding;
                    for (std::size_t i = 0; i < countOf(slot); ++i) {
                        const auto position = pack.deducedElement(i, countOf(slot));
                        if (!position || (contextual && (*elements[binding])[*position] != deferred)) continue;
                        const auto nestedMode = contextual ? DeductionMode::WithDefaults : DeductionMode::Independent;
                        if (useDefaults(slot)) {
                            if (!deduction.fixed[binding]
                                && !acceptElement(slot, i, *position, defaultElement(params.items[slot].defaults[i], nestedMode))) return false;
                            continue;
                        }
                        const auto arg = received[slot][i];
                        auto actual = result.actual[arg].value_or(deferred);
                        if (!result.actual[arg]) {
                            const auto expr = *arguments[arg].value;
                            if (kinds[arg] == ArgumentKind::GenericCall)
                                actual = inExpansion(call.frames[arg], [&] { return nestedCallType(file, expr, nestedMode); });
                            else if (contextual && kinds[arg] == ArgumentKind::Quoted)
                                actual = inExpansion(call.frames[arg], [&] { return expression(file, expr); });
                        }
                        if (!acceptElement(slot, i, *position, actual)) return false;
                        if (actual.index > inferred.index) result.actual[arg] = actual;
                    }
                }
                return true;
            };
            if (!collect(false) || (mode != DeductionMode::Independent && !collect(true))) return result;
            for (std::size_t binding = offset; binding < elements.size(); ++binding) {
                auto& types = elements[binding];
                if (!types) continue;
                const auto& param = deduction.params.items[binding - offset];
                if (!deduction.fixed[binding] && !param.defaults.empty()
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
                if (!deduction.fixed[binding] && param.defaults.empty()) {
                    for (std::size_t i = 0; i < types->size(); ++i)
                        if ((*types)[i] == deferred && divergingElements.contains({binding, i})) (*types)[i] = table.primitive("^");
                }
                if (const auto missing = std::ranges::find(*types, deferred); missing != types->end()) {
                    if (mode != DeductionMode::Final) result.signature = deferred;
                    else {
                        const auto pack = std::ranges::find(packs, std::optional{binding}, &RuntimePack::binding);
                        fail(atElement(pack - packs.begin(), pack->prefix + (missing - types->begin())), "type.deduction-missing", "The type of this pack element cannot be deduced.");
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
                    const auto position = pack.deducedElement(i, count);
                    const auto element = position ? (*elements[*pack.binding])[*position] : pack.fixedElement(i, count, written);
                    shape.parts.push_back(bindingType(element, table[pattern.parts[slot + 1]].form == TypeForm::Mutable));
                    shape.transfers.push_back(param.transfer);
                    result.parameterSlots.push_back(slot);
                    if (useDefaults(slot)) result.defaults.emplace_back(index, param.defaults[i]);
                    else if (!incoming.empty()) {
                        const auto arg = incoming[i];
                        result.slots[arg] = index;
                        if (position && arguments[arg].value)
                            result.deductions.try_emplace(std::pair{*pack.binding, *position}, ast(file).exprs[arguments[arg].value->index].source);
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
                if (aliasParameters && concreteType(expected.type)) {
                    auto contextual = types;
                    const auto returns = result.table.valueType(result.table[shaped.signature].parts.front());
                    if (generic.match(result.table, returns, expected.type, contextual, deduction.fixed, true) == GenericFunction::Match::Success) {
                        for (std::size_t i = 0; i < *aliasParameters; ++i)
                            if (!deduction.fixed[i] && packParameters.contains(generic.parameters[i])
                                && result.table[contextual[i]].form == TypeForm::Pack)
                                types[i] = contextual[i];
                    }
                }
                const auto& selection = record(file, callee);
                distribution = packCall(file, ref, fn, *normalized, deduction, mode, !receiver.empty(),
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