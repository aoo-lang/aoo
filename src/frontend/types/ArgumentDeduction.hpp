#pragma once

#include "ArgumentDistribution.hpp"
#include "ExpressionChecker.hpp"

namespace AOO::Frontend {
    template<typename Derived>
    struct ArgumentDeduction : ExpressionChecker<TypeChecker> {
        using ExpressionChecker<TypeChecker>::ExpressionChecker;

    protected:
        inline Derived& checker() { return static_cast<Derived&>(*this); }

        struct FormatPieceArgument {
            SourceRange source;
            std::string literal;
            std::string spelling;
        };

        struct NormalizedCall {
            Arguments arguments;
            std::vector<FormatPieceArgument> pieces;
            std::vector<ExpansionFrame> frames{};
            std::vector<std::optional<ID>> actual{};
            inline std::optional<ID> checked(std::size_t index) const {
                return index < actual.size() ? actual[index] : std::nullopt;
            }

            inline void remember(std::size_t index, ID type) {
                actual.resize(arguments.items.size());
                actual[index] = type;
            }
        };

        struct RuntimeDistribution {
            ID signature = error;
            std::vector<std::size_t> slots;
            std::vector<std::size_t> parameterSlots;
            std::vector<std::optional<ID>> actual;
            std::vector<std::pair<std::size_t, ExprID>> defaults;
            std::map<std::size_t, std::size_t> defaultArguments;
            std::map<std::pair<std::size_t, std::size_t>, SourceRange> deductions;
        };

        inline ID formatPiece(const FormatPieceArgument& piece, const GenericFunction& generic, const std::vector<ID>& values,
            std::size_t slot, std::optional<ID> owner, std::optional<ID> trait) {
            const auto& parameter = result.table[generic.parameters[slot]];
            if (parameter.form != TypeForm::ValueParameter)
                return fail(piece.source, "type.argument-type", "A formatted text piece is a compile-time value.");
            const auto expected = specializeMember(substitute(generic, parameter.parts.front(), values), owner, trait);
            if (expected.index <= inferred.index) return expected;
            TypedExpression checked;
            const auto actual = LiteralTyper{result.table, result.diagnostics, piece.source, checked, expressionError}
                .quoted(piece.literal, false, expected);
            if (actual == error) return error;
            if (!result.table.accepts(expected, actual, true) || !checked.constantValue || result.table[expected].form == TypeForm::Slice)
                return mismatch(piece.source, expected, actual);
            return *checked.constantValue;
        }

        static inline void appendFormatText(std::string& text, std::string_view spelling, bool raw) {
            for (std::size_t i = 0; i < spelling.size(); ++i) {
                text += spelling[i];
                if (!raw && spelling[i] == '\\' && i + 1 < spelling.size()) {
                    text += spelling[++i];
                    if (spelling[i] == 'u' && i + 1 < spelling.size() && spelling[i + 1] == '{')
                        do { text += spelling[++i]; } while (i + 1 < spelling.size() && spelling[i] != '}');
                }
                else if ((spelling[i] == '{' || spelling[i] == '}') && i + 1 < spelling.size() && spelling[i + 1] == spelling[i]) ++i;
            }
        }

        inline std::optional<NormalizedCall> normalizeCall(FileID file, const Arguments& source) {
            NormalizedCall result{Arguments{source.at, {}, source.errors}, {}};
            bool named = false;
            for (const auto& item : source.items) {
                named |= item.name.has_value();
                const auto* format = item.value ? std::get_if<FormatExpr>(&ast(file).exprs[item.value->index].syntax) : nullptr;
                if (!format) {
                    if (!item.expansion || !item.value) {
                        result.arguments.items.push_back(item);
                        result.frames.push_back(expansionContext());
                    }
                    else {
                        if (named) {
                            fail(item.at.source, "type.positional-argument-order", "Positional arguments must precede named arguments.");
                            return {};
                        }
                        const auto frames = expand(item.at.source);
                        if (!frames) return {};
                        auto expanded = item;
                        expanded.expansion = false;
                        for (const auto& frame : *frames) {
                            result.arguments.items.push_back(expanded);
                            result.frames.push_back(frame);
                        }
                    }
                    continue;
                }
                if (named || !result.pieces.empty()) {
                    fail(item.at.source, "type.formatted-argument", named ? "A formatted string must be a positional argument." : "A call can have only one formatted string.");
                    return {};
                }
                const auto opening = interner.text(format->opening);
                const bool raw = opening.contains('r') || opening.contains('#');
                auto start = item.at.source;
                start.begin += interner.text(format->opening).size();
                start.end = start.begin;
                auto text = raw ? std::string("r\"") : std::string("\"");
                const auto append = [&] {
                    const auto literal = text + '"';
                    result.pieces.push_back({start, literal, raw ? std::string(opening.substr(1)) + text.substr(2) + '"'
                        + std::string(std::ranges::count(opening, '#'), '#') : literal});
                    text = raw ? "r\"" : "\"";
                };
                for (const auto& piece : format->pieces) {
                    if (const auto* literal = std::get_if<FormatText>(&piece)) {
                        start.end = literal->at.source.end;
                        appendFormatText(text, interner.text(literal->spelling), raw);
                    }
                    else {
                        const auto& hole = std::get<Interpolation>(piece);
                        append();
                        result.arguments.items.push_back({hole.at, {}, hole.expression, false, false, hole.errors});
                        result.frames.push_back(expansionContext());
                        start.begin = start.end = hole.at.source.end;
                    }
                }
                append();
            }
            return result;
        }

        inline ID nestedCallType(FileID file, ExprID id, DeductionMode mode) {
            id = ungroup(file, id);
            const auto& call = std::get<CallExpr>(ast(file).exprs[id.index].syntax);
            const auto actual = checker().callType(file, id, call, fixedType(deferred), mode);
            if (actual != deferred) record(file, id).type = actual;
            return actual;
        }

        template<typename Apply>
        inline bool argumentTrial(Apply apply) {
            return checkingTrial([&](Derived& trial) {
                return apply(trial).index > inferred.index
                    && std::ranges::none_of(trial.result.diagnostics, [](const Diagnostic& diagnostic) {
                        return diagnostic.severity == DiagnosticSeverity::Error;
                    });
            });
        }

        inline std::optional<ID> constantIntegerOperationType(FileID file, ExprID expr) {
            const auto id = ungroup(file, expr);
            const auto* binary = std::get_if<BinaryExpr>(&ast(file).exprs[id.index].syntax);
            if (!binary) return {};
            const auto op = interner.text(binary->operation);
            if (op != "+" && op != "-" && op != "*" && op != "/" && op != "%" && op != "&" && op != "|" && op != "^") return {};
            const auto constant = [&](ExprID operand) {
                const auto name = ungroup(file, operand);
                if (!std::holds_alternative<NameExpr>(ast(file).exprs[name.index].syntax)) return deferred;
                const auto* entry = use(file, name);
                if (!entry) return deferred;
                const auto* ref = identity(entry);
                if (entry->target.kind != "comptime-parameter" && (!ref || !std::holds_alternative<VariableDecl>(syntaxOf(*ref)))) return deferred;
                return checker().bindingValue(*entry);
            };
            const auto left = constant(binary->left), right = constant(binary->right);
            const auto first = left == deferred ? right : left;
            if (first == deferred) return {};
            const auto& sample = result.table[first];
            if (!sample.bits) return {};
            const auto type = sample.parts.front();
            if (!integerType(type)) return {};
            const auto& name = result.table[type].name;
            const IntegerValue integer{TypeTable::width(name), name.starts_with('i')};
            const auto bits = [&](ID known, ExprID operand) -> std::optional<std::uint64_t> {
                if (known != deferred) {
                    const auto& value = result.table[known];
                    return value.parts.front() == type ? value.bits : std::nullopt;
                }
                auto numbers = literals(file);
                if (!numbers.matches(operand) || compatibleLiteral(file, operand, type, true) != true) return {};
                return numbers.integerValue(operand, integer.width, integer.signedType);
            };
            const auto a = bits(left, binary->left), b = bits(right, binary->right);
            if (a && b && integer.apply(op, *a, *b, wrapping)) return type;
            return {};
        }

        inline bool writtenTraitCombination(FileID file, TypeOrExpr operand) {
            if (const auto* id = std::get_if<TypeID>(&operand)) {
                const auto& syntax = ast(file).types[id->index].syntax;
                if (const auto* group = std::get_if<GroupType>(&syntax)) return writtenTraitCombination(file, group->type);
                return std::holds_alternative<TraitCombinationType>(syntax) || std::holds_alternative<TraitFoldType>(syntax);
            }
            const auto id = ungroup(file, std::get<ExprID>(operand));
            const auto& syntax = ast(file).exprs[id.index].syntax;
            if (const auto* wrapped = std::get_if<TypeOperandExpr>(&syntax)) return writtenTraitCombination(file, wrapped->type);
            if (const auto* fold = std::get_if<FoldExpr>(&syntax)) {
                const auto op = interner.text(fold->operation);
                if (op != "|" && op != "&") return false;
                if (const auto* pattern = std::get_if<ExprID>(&fold->operand)) return namesType(file, *pattern);
                return true;
            }
            const auto* binary = std::get_if<BinaryExpr>(&syntax);
            if (!binary) return false;
            const auto op = interner.text(binary->operation);
            return (op == "|" || op == "&")
                && (namesType(file, binary->left) || writtenTraitCombination(file, binary->left))
                && (namesType(file, binary->right) || writtenTraitCombination(file, binary->right));
        }

        inline bool comptimeKind(FileID file, TypeOrExpr operand, ID parameter) {
            const auto& want = result.table[parameter];
            const auto* expr = std::get_if<ExprID>(&operand);
            const auto* name = expr ? use(file, ungroup(file, *expr)) : use(file, std::get<TypeID>(operand));
            const auto* indexedPack = [&]() -> const NameUse* {
                if (expr) {
                    const auto& syntax = ast(file).exprs[ungroup(file, *expr).index].syntax;
                    if (const auto* index = std::get_if<IndexExpr>(&syntax); index && !index->slice)
                        return operandName(file, index->operand);
                } else {
                    const auto& syntax = ast(file).types[std::get<TypeID>(operand).index].syntax;
                    if (const auto* index = std::get_if<ArrayType>(&syntax); index && index->length)
                        return operandName(file, index->element);
                }
                return nullptr;
            }();
            if (const auto declared = declaredComptimePack(indexedPack); declared != deferred) {
                if (result.table[declared].form == TypeForm::ValueParameter) return want.form == TypeForm::ValueParameter;
                return want.form != TypeForm::ValueParameter && traitKindParameters.contains(declared) == traitKindParameters.contains(parameter);
            }
            const auto* ref = identity(name);
            bool trait = writtenTraitCombination(file, operand);
            bool typePackElement = false;
            if (ref) {
                const auto& node = syntaxOf(*ref);
                const auto* alias = std::get_if<AliasDecl>(&node);
                trait |= std::holds_alternative<TraitDecl>(node) || (alias && alias->trait);
            }
            if (const auto pack = packBinding(name); pack != deferred) {
                const auto form = result.table[pack].form;
                if (form == TypeForm::ValueArgument || form == TypeForm::ValueParameter || form == TypeForm::ValueExpression)
                    return want.form == TypeForm::ValueParameter;
                trait |= form == TypeForm::Trait || form == TypeForm::TraitCombination;
                typePackElement = pack.index > inferred.index && form != TypeForm::Pack;
            }
            if (name && name->target.binding) {
                const auto& bindings = lexicalBindings(*name);
                const auto found = bindings.find({name->target.binding->file, name->target.binding->begin});
                if (found != bindings.end()) {
                    const auto bound = specializeBinding(found->second, name->range);
                    const auto form = result.table[bound].form;
                    trait |= traitKindParameters.contains(bound) || form == TypeForm::Trait || form == TypeForm::TraitCombination;
                }
            }
            const bool typeKind = trait || typePackElement || !expr || namesType(file, *expr);
            if (expr && std::holds_alternative<LiteralExpr>(ast(file).exprs[expr->index].syntax) &&
                interner.text(std::get<LiteralExpr>(ast(file).exprs[expr->index].syntax).spelling) == "void")
                return !traitKindParameters.contains(parameter);
            if (want.form == TypeForm::ValueParameter) return !typeKind;
            return typeKind && traitKindParameters.contains(parameter) == trait;
        }

        inline std::vector<ID> symbolicListSources(SourceRange at) {
            const auto& resolved = names.at(at.file);
            const auto selected = resolved.expansionUses.find(at.begin);
            if (selected == resolved.expansionUses.end()) return {};
            std::vector<ID> sources;
            for (const auto used : selected->second) {
                const auto& name = resolved.uses[used];
                if (name.target.kind != "pack") return {};
                const auto pack = packBinding(&name, true);
                if (!packParameters.contains(pack) && result.table[pack].form != TypeForm::Pack) return {};
                if (std::ranges::find(sources, pack) == sources.end()) sources.push_back(pack);
            }
            if (std::ranges::all_of(sources, [&](ID pack) { return result.table.knownPackLength(pack).has_value(); })) return {};
            return sources;
        }

        inline ID symbolicListArgument(FileID file, const ComptimeArgument& arg, std::vector<ID> sources,
            const GenericFunction& generic, const std::vector<ID>& types, std::size_t slot,
            std::optional<ID> owner, std::optional<ID> trait) {
            const auto operand = *arg.value;
            const auto parameter = generic.parameters[slot];
            const auto& kind = result.table[parameter];
            using Kind = DependentExpression::Kind;
            std::optional<ID> valueType;
            if (kind.form == TypeForm::ValueParameter) {
                valueType = specializeMember(substitute(generic, kind.parts.front(), types, nullptr, true), owner, trait);
                if (*valueType == error) return error;
            }
            const auto* name = operandName(file, operand);
            if (sources.size() == 1 && name && name->target.kind == "pack" && name->expansion == arg.at.source) {
                const auto at = *name->target.binding;
                const auto declared = global.bindings.find({at.file, at.begin});
                const auto source = declared == global.bindings.end() ? sources.front() : declared->second;
                const auto& element = result.table[source];
                if (valueType ? element.form == TypeForm::ValueParameter && element.parts.front() == *valueType
                    : element.form == TypeForm::Parameter && traitKindParameters.contains(source) == traitKindParameters.contains(parameter))
                    return sources.front();
            }
            listPackPatterns.push_back(arg.at.source);
            struct RestoreBoundary {
                std::vector<SourceRange>& boundaries;
                ~RestoreBoundary() { boundaries.pop_back(); }
            } restore{listPackPatterns};
            const auto pattern = comptimeArgument(file, operand, generic, types, slot, owner, trait);
            if (pattern == error) return error;
            const auto form = valueType ? Kind::Value : std::holds_alternative<TypeID>(operand) ? Kind::Type : Kind::TypePath;
            auto expression = checker().captureDependent(file, operand, form);
            if (!expression) return deferred;
            expression->expansion = expansionContext().path;
            const auto at = arg.at.source;
            expression->elementSite = at;
            const auto& source = index.files.at(file)->sourceBytes;
            SemanticType shape{TypeForm::Pack, std::string(source.substr(at.begin, at.end - at.begin)), {pattern}};
            if (valueType) shape.parts.push_back(*valueType);
            shape.dependentExpression = std::move(expression);
            return result.table.intern(std::move(shape));
        }

        inline void appendListPack(std::vector<ID>& into, ID pack) {
            const auto& shape = result.table[pack];
            if (result.table.packExpansion(pack)) into.push_back(pack);
            else if (shape.form == TypeForm::Pack) into.insert(into.end(), shape.parts.begin(), shape.parts.end());
            else {
                SemanticType identity{TypeForm::Pack, {}, {pack}};
                identity.packPatternParameter = pack;
                into.push_back(result.table.intern(std::move(identity)));
            }
        }

        inline std::optional<ID> explicitArguments(
            FileID file,
            const ComptimeArgumentList& list,
            const ComptimeParameterList& params,
            const GenericFunction& generic,
            std::vector<ID>& types,
            std::vector<bool>& fixed,
            ComptimeDefaultSites& defaultSites,
            std::optional<ID> owner = {},
            std::optional<ID> trait = {},
            std::vector<PendingComptimeArgument>* pending = nullptr,
            std::vector<ID>* patterns = nullptr,
            const std::vector<FormatPieceArgument>& pieces = {},
            std::vector<ValueSpelling>* spellings = nullptr,
            bool typeApplication = false
        ) {
            // On a method, only the trailing parameters are named by this list.
            // Keep the outer slots available to substitute dependent value types.
            const auto offset = types.size() - params.items.size();
            if (checkingDefinitions) {
                std::vector<ComptimeArgument> written;
                bool expanded = false;
                for (const auto& item : list.items) if (const auto* argument = std::get_if<ComptimeArgument>(&item)) {
                    written.push_back(*argument);
                    expanded |= argument->expansion;
                }
                if (expanded && !checkNamedArguments(written, &params)) return error;
            }
            std::vector<ComptimeArgument> arguments;
            std::vector<const ComptimeArgument*> original;
            std::vector<ExpansionFrame> frames;
            std::vector<const FormatPieceArgument*> text;
            std::vector<ID> declaredArguments;
            std::map<std::size_t, std::vector<ID>> symbolic;
            const auto append = [&](const ComptimeArgument& arg, const ComptimeArgument* from, ExpansionFrame frame,
                const FormatPieceArgument* piece = nullptr, ID declared = deferred) {
                arguments.push_back(arg);
                original.push_back(from);
                frames.push_back(std::move(frame));
                text.push_back(piece);
                declaredArguments.push_back(declared);
            };
            bool sawNamed = false;
            for (const auto& item : list.items) {
                const auto* arg = std::get_if<ComptimeArgument>(&item);
                if (!arg) {
                    const auto& parameter = std::get<ComptimeParameter>(item);
                    if (!parameter.name) return error;
                    const auto binding = global.bindings.find({file, parameter.name->at.source.begin});
                    if (binding == global.bindings.end()) return deferred;
                    append({parameter.at, {}, {}, false, false, {}}, nullptr, expansionContext(), nullptr, binding->second);
                    continue;
                }
                sawNamed |= arg->name.has_value();
                if (arg->expansion) {
                    if (!arg->value) return error;
                    const auto at = arg->at.source;
                    if (sawNamed) return fail(at, "type.positional-argument-order", "Positional arguments must precede named arguments.");
                    if (typeApplication) if (auto sources = symbolicListSources(at); !sources.empty()) {
                        symbolic.emplace(arguments.size(), std::move(sources));
                        append(*arg, arg, expansionContext());
                        continue;
                    }
                    const auto count = result.diagnostics.size();
                    const auto expanded = expand(at);
                    if (!expanded) return result.diagnostics.size() == count ? deferred : error;
                    for (const auto& frame : *expanded) append(*arg, arg, frame);
                }
                else append(*arg, arg, expansionContext());
            }
            for (const auto& piece : pieces) append({{piece.source}, {}, {}, false, false, {}},
                nullptr, expansionContext(), &piece);
            const auto sourceSpelling = [&](std::size_t item) -> ValueSpelling {
                if (text[item]) return {text[item]->spelling};
                return arguments[item].value ? literalSpelling(file, *arguments[item].value) : ValueSpelling{};
            };
            const auto formattedValue = [&](std::size_t item, std::size_t slot) {
                const auto& parameter = result.table[generic.parameters[slot]];
                if (parameter.form == TypeForm::ValueParameter && substitute(generic, parameter.parts.front(), types) == deferred) {
                    for (std::size_t j = offset; j < slot; ++j) {
                        if (types[j] != deferred || !fixed[j] || params.items[j - offset].defaults.empty()) continue;
                        types[j] = defaultArgument(params, generic, types, j, owner, trait);
                        if (types[j] == error) return error;
                    }
                }
                return formatPiece(*text[item], generic, types, slot, owner, trait);
            };
            const auto compatibleDeclaration = [&](ID declared, ID parameter) {
                return result.table[declared].form == result.table[parameter].form
                    && traitKindParameters.contains(declared) == traitKindParameters.contains(parameter);
            };
            const auto declaredValue = [&](std::size_t item, std::size_t slot) {
                const auto declared = declaredArguments[item];
                const auto parameter = generic.parameters[slot];
                if (compatibleDeclaration(declared, parameter)
                    && (!packParameters.contains(declared) || params.items[slot - offset].pack)) {
                    if (result.table[parameter].form != TypeForm::ValueParameter) return declared;
                    const auto expected = specializeMember(substitute(generic, result.table[parameter].parts.front(), types), owner, trait);
                    if (expected == result.table[declared].parts.front()) return declared;
                }
                return fail(arguments[item].at.source, "type.trait-target-parameter", "This declaration does not match the kind or type of the compile-time parameter.");
            };
            std::vector<const ComptimeArgument*> supplied(types.size());
            if (std::ranges::any_of(params.items, &ComptimeParameter::pack)) {
                std::vector<std::size_t> slots(arguments.size());
                const auto limit = namedSuffix(arguments, params, slots, fixed, offset);
                if (!limit) return error;
                const auto count = static_cast<std::size_t>(std::ranges::find_if(arguments, [](const auto& a) { return a.name.has_value(); }) - arguments.begin());
                std::optional<std::size_t> symbolicSlot;
                if (!symbolic.empty()) {
                    // A required prefix and suffix consume their own arguments at
                    // either end. They must be present even if a source pack is empty.
                    for (std::size_t i = 0; i < *limit; ++i) {
                        if (params.items[i].pack) {
                            if (symbolicSlot) return deferred;
                            symbolicSlot = i;
                        } else if (!params.items[i].defaults.empty()) return deferred;
                    }
                    if (!symbolicSlot || symbolic.begin()->first < *symbolicSlot
                        || count - symbolic.rbegin()->first - 1 < *limit - *symbolicSlot - 1) return deferred;
                }
                std::vector<ArgumentSlot> available;
                std::vector<bool> defaults;
                for (std::size_t i = 0; i < *limit; ++i) available.push_back({params.items[i].pack, !symbolicSlot});
                for (const auto& arg : arguments) defaults.push_back(arg.useDefault);
                std::map<std::pair<std::size_t, std::size_t>, bool> compatibility;
                const auto plan = distributePrefix(available, count, defaults, [&](std::size_t slot, std::size_t arg, std::size_t, bool started) {
                    const auto id = generic.parameters[offset + slot];
                    if (symbolic.contains(arg)) return slot == symbolicSlot;
                    if (arguments[arg].useDefault) return !started && !params.items[slot].defaults.empty();
                    if (declaredArguments[arg] != deferred) return compatibleDeclaration(declaredArguments[arg], id)
                        && (!packParameters.contains(declaredArguments[arg]) || params.items[slot].pack);
                    const auto [entry, fresh] = compatibility.try_emplace({slot, arg});
                    if (!fresh) return entry->second;
                    const auto& parameter = result.table[id];
                    if (text[arg] ? parameter.form != TypeForm::ValueParameter :
                        !arguments[arg].value || !inExpansion(frames[arg], [&] { return comptimeKind(file, *arguments[arg].value, id); }))
                        return false;
                    if (parameter.form != TypeForm::ValueParameter) return entry->second = true;
                    const auto want = specializeMember(substitute(generic, parameter.parts.front(), types), owner, trait);
                    if (!concreteType(want)) return entry->second = true;
                    if (text[arg]) return entry->second = compatibleQuote(text[arg]->literal, false, want, true);
                    const auto expr = std::get<ExprID>(*arguments[arg].value);
                    const auto bound = inExpansion(frames[arg], [&] { return valueBinding(use(file, ungroup(file, expr))); });
                    if (result.table[bound].form == TypeForm::ValueArgument)
                        return entry->second = result.table.accepts(want, result.table[bound].parts.front(), true);
                    if (const auto compatible = compatibleLiteral(file, expr, want, true))
                        return entry->second = *compatible;
                    if (const auto actual = inExpansion(frames[arg], [&] { return constantIntegerOperationType(file, expr); }))
                        return entry->second = result.table.accepts(want, *actual, true);
                    entry->second = argumentTrial([&](Derived& trial) {
                        return trial.inExpansion(frames[arg], [&] {
                            return trial.comptimeArgument(file, expr, generic, types, offset + slot, owner, trait);
                        });
                    });
                    return entry->second;
                });
                if (plan.result != ArgumentDistribution::Unique) {
                    const auto at = count ? arguments[plan.conflict].at.source : list.at.source;
                    return fail(at, plan.result == ArgumentDistribution::None ? "type.argument-distribution" : "type.argument-ambiguity",
                        plan.result == ArgumentDistribution::None ? "These compile-time arguments cannot be assigned to the parameters."
                        : "These compile-time arguments can be assigned to more than one parameter. Name a parameter to resolve the ambiguity.");
                }
                std::copy(plan.slots.begin(), plan.slots.end(), slots.begin());
                std::vector<std::vector<std::size_t>> received(params.items.size());
                for (std::size_t i = 0; i < slots.size(); ++i) received[slots[i]].push_back(i);
                for (std::size_t i = 0; i < received.size(); ++i) {
                    const auto slot = offset + i;
                    if (received[i].empty()) continue;
                    fixed[slot] = true;
                    const auto first = received[i].front();
                    if (arguments[first].useDefault) {
                        if (params.items[i].defaults.empty())
                            return fail(arguments[first].at.source, "type.argument-default", "This compile-time parameter has no default.");
                        if (!speculative) defaultSites.push_back({arguments[first].at, &params.items[i], slot});
                        continue;
                    }
                    std::vector<ID> elements;
                    ID declaredPack = deferred;
                    std::optional<ID> wholePack;
                    for (const auto item : received[i]) {
                        if (spellings) {
                            if (params.items[i].pack) (*spellings)[slot].elements.push_back(sourceSpelling(item));
                            else (*spellings)[slot] = sourceSpelling(item);
                        }
                        const auto& parameter = result.table[generic.parameters[slot]];
                        if (const auto fragment = symbolic.find(item); fragment != symbolic.end()) {
                            const auto pack = inExpansion(frames[item], [&] {
                                return symbolicListArgument(file, arguments[item], fragment->second, generic, types, slot, owner, trait);
                            });
                            if (pack.index <= inferred.index) return pack;
                            if (received[i].size() == 1) wholePack = pack;
                            else appendListPack(elements, pack);
                        }
                        else if (declaredArguments[item] != deferred) {
                            const auto declared = declaredValue(item, slot);
                            if (declared == error) return error;
                            if (!packParameters.contains(declared)) elements.push_back(declared);
                            else if (declaredPack != deferred)
                                return fail(arguments[item].at.source, "type.trait-target-parameter", "Two pack parameters cannot both match the same type argument pack.");
                            else {
                                declaredPack = declared;
                                SemanticType expansion{TypeForm::Pack, {}, {declared}};
                                expansion.packPatternParameter = declared;
                                elements.push_back(result.table.intern(std::move(expansion)));
                            }
                        }
                        else if (text[item]) elements.push_back(formattedValue(item, slot));
                        else if (arguments[item].value) {
                            const auto operand = *arguments[item].value;
                            if (!params.items[i].pack && pending && parameter.form == TypeForm::ValueParameter
                                && substitute(generic, parameter.parts.front(), types) == deferred) {
                                // Keep the original AST argument alive until deduction is complete.
                                pending->resize(types.size());
                                (*pending)[slot] = {original[item], frames[item]};
                                break;
                            }
                            elements.push_back(inExpansion(frames[item], [&] {
                                return comptimeArgument(file, operand, generic, types, slot, owner, trait, arguments[item].expansion);
                            }));
                        }
                        if (!elements.empty() && elements.back().index <= inferred.index) return elements.back();
                    }
                    if (wholePack) types[slot] = *wholePack;
                    else if (params.items[i].pack) types[slot] = declaredPack != deferred && elements.size() == 1
                        ? declaredPack : result.table.pack(std::move(elements));
                    else if (!elements.empty()) types[slot] = elements.front();
                }
                return {};
            }
            if (!symbolic.empty()) return deferred;
            std::vector<std::size_t> frameOf(types.size(), arguments.size());
            bool named = false;
            for (std::size_t i = 0; i < arguments.size(); ++i) {
                const auto& arg = arguments[i];
                const auto slot = argumentSlot(arg, i, named, &params, fixed, offset);
                if (!slot) return error;
                if (arg.useDefault) {
                    if (params.items[*slot - offset].defaults.empty())
                        return fail(arg.at.source, "type.argument-default", "This compile-time parameter has no default.");
                    if (!speculative) defaultSites.push_back({arg.at, &params.items[*slot - offset], *slot});
                }
                else if (arg.value || text[i] || declaredArguments[i] != deferred) {
                    supplied[*slot] = original[i];
                    frameOf[*slot] = i;
                }
            }
            // Named arguments can arrive in any order. Resolve their types in
            // declaration order, after binding the preceding type parameters.
            for (std::size_t i = offset; i < supplied.size(); ++i) {
                if (spellings && frameOf[i] != arguments.size()) (*spellings)[i] = sourceSpelling(frameOf[i]);
                if (frameOf[i] != arguments.size() && declaredArguments[frameOf[i]] != deferred) {
                    types[i] = declaredValue(frameOf[i], i);
                    if (types[i] == error) return error;
                    continue;
                }
                if (frameOf[i] != arguments.size() && text[frameOf[i]]) {
                    types[i] = formattedValue(frameOf[i], i);
                    if (types[i].index <= inferred.index) return types[i];
                    continue;
                }
                if (!supplied[i]) continue;
                const auto& parameter = result.table[generic.parameters[i]];
                if (parameter.form == TypeForm::ValueParameter && substitute(generic, parameter.parts.front(), types) == deferred) {
                    // A call can still deduce a preceding type from runtime
                    // arguments. Other declarations only have defaults left.
                    if (pending) {
                        pending->resize(supplied.size());
                        (*pending)[i] = {supplied[i], frames[frameOf[i]]};
                        continue;
                    }
                    for (std::size_t j = offset; j < i; ++j) {
                        if (types[j] != deferred || params.items[j - offset].defaults.empty()) continue;
                        types[j] = defaultArgument(params, generic, types, j, owner, trait);
                        if (types[j] == error) return error;
                    }
                    if (substitute(generic, parameter.parts.front(), types) == deferred)
                        return fail(list.at.source, "type.deduction-missing", "Supply the type of this compile-time argument.");
                }
                types[i] = inExpansion(frames[frameOf[i]], [&] {
                    return comptimeArgument(file, *supplied[i]->value, generic, types, i, owner, trait, supplied[i]->expansion);
                });
                if (types[i] == error || types[i] == deferred) return types[i];
                if (current && patterns && parameter.form == TypeForm::Parameter)
                    (*patterns)[i] = inExpansion(frames[frameOf[i]], [&] { return writtenPattern(file, *supplied[i]->value, types[i]); });
            }
            return {};
        }

        inline ID deduceSignature(
            FileID file,
            TypeOrExpr id,
            Expected expected,
            Deduction& call,
            DeductionMode mode,
            std::optional<ID> ownerPattern,
            std::optional<ID> traitOwner,
            std::optional<ID> trait,
            ArgumentFailure* rejected = nullptr,
            ID expectedClosure = deferred,
            SignatureUse use = SignatureUse::Call
        ) {
            const auto site = operandRange(file, id);
            auto& [params, generic, types, fixed, pending, inputs, argumentPatterns, spellings] = call;
            struct RestoreSite {
                std::optional<SourceRange>& site;
                std::optional<SourceRange> previous;
                ~RestoreSite() { site = previous; }
            } restoreSite{dependentUse, std::exchange(dependentUse, site)};
            const auto& patterns = result.table[generic.signature].parts;
            // A parameter of the callee can be deduced from a concrete argument
            // even in a generic caller. Keep the caller's parameters symbolic.
            const auto contextual = [&](ID pattern, ID actual) -> Expected {
                if (!current || actual.index <= inferred.index) return fixedType(actual);
                auto arguments = types;
                for (std::size_t i = 0; i < arguments.size(); ++i)
                    if (argumentPatterns[i] != deferred) arguments[i] = argumentPatterns[i];
                return {actual, substitute(generic, pattern, arguments)};
            };
            const auto deduce = [&](const DeductionInput& input, ID actual, const std::vector<bool>& locked) -> std::optional<ID> {
                if (actual == error) return error;
                if (result.table[actual].name == "^") return {};
                const auto match = generic.match(result.table, input.pattern, actual, types, locked);
                if (match == GenericFunction::Match::Success) {
                    if (current && input.use != ExpressionUse::Index && input.use != ExpressionUse::StructuralOperand)
                        generic.match(result.table, input.pattern, expressionPattern(file, input.id), argumentPatterns, locked);
                    return {};
                }
                const auto at = ast(file).exprs[input.id.index].source;
                if (match == GenericFunction::Match::Conflict)
                    return fail(at, "type.deduction-conflict", "The arguments deduce different types for the same type parameter.");
                // A binary operator's other operand is already typed. A shape
                // mismatch rules out this form, leaving the opposite form viable.
                if (use == SignatureUse::OperatorCandidate && input.actual && input.use != ExpressionUse::Index) return deferred;
                return mismatch(at, input.pattern, actual);
            };
            const auto resolveArgument = [&](std::size_t slot) {
                const auto owner = ownerPattern ? substitute(generic, *ownerPattern, types) : deferred;
                const auto bound = concreteType(owner) ? std::optional{owner} : traitOwner;
                if (!pending.empty() && pending[slot].argument) {
                    const auto& argument = pending[slot];
                    return inExpansion(argument.frame, [&] {
                        return comptimeArgument(file, *argument.argument->value, generic, types, slot, bound, trait);
                    });
                }
                return defaultArgument(params, generic, types, slot, bound, trait, spellings.empty() ? nullptr : &spellings[slot]);
            };
            if (expectedClosure != deferred) {
                const auto match = generic.match(result.table, generic.signature, expectedClosure, types, fixed);
                if (match != GenericFunction::Match::Success)
                    return fail(site,
                        match == GenericFunction::Match::Conflict ? "type.deduction-conflict" : "type.callable-signature",
                        "The expected closure signature does not match this declaration.");
            }
            const auto inInput = [&](const DeductionInput& input, auto action) {
                if (input.expansion) return inExpansion(*input.expansion, action);
                return action();
            };
            const auto checkIndependentNames = [&] {
                if (mode != DeductionMode::Final || !hasDependentType(generic.signature)) return;
                for (const auto& input : inputs) {
                    if (input.actual || input.kind != ArgumentKind::Contextual) continue;
                    const auto node = ungroup(file, input.id);
                    auto name = node;
                    if (const auto* call = std::get_if<CallExpr>(&ast(file).exprs[node.index].syntax)) name = ungroup(file, call->callee);
                    const auto* entry = this->use(file, name);
                    if (entry && entry->target.status == NameStatus::None)
                        inInput(input, [&] { return expression(file, input.id, unboundOperand(), false, input.use); });
                }
            };
            const auto explicitTypes = types;
            bool invalidDependentType = false;
            for (auto& input : inputs) {
                if (input.kind != ArgumentKind::Typed) continue;
                const auto context = substitute(generic, input.pattern, explicitTypes);
                if (context == error) {
                    invalidDependentType = true;
                    if (!input.actual)
                        inInput(input, [&] { return expression(file, input.id, unboundOperand(), false, input.use); });
                    continue;
                }
                const auto want = hasDependentType(context) ? deferred : context;
                const auto actual = input.actual ? *input.actual : inInput(input, [&] { return expression(file, input.id, contextual(input.pattern, want), true, input.use); });
                if (auto issue = inInput(input, [&] { return deduce(input, actual, fixed); })) return *issue;
                input.actual = actual;
            }
            if (invalidDependentType) {
                checkIndependentNames();
                return error;
            }
            for (auto& input : inputs) {
                if (input.kind != ArgumentKind::GenericCall) continue;
                const auto actual = input.actual ? *input.actual :
                    inInput(input, [&] { return nestedCallType(file, input.id, DeductionMode::Independent); });
                if (actual == deferred) continue;
                if (auto issue = inInput(input, [&] { return deduce(input, actual, fixed); })) return *issue;
                input.actual = actual;
            }
            if (mode == DeductionMode::Independent && std::ranges::find(types, deferred) != types.end()) return deferred;
            if (expected.operandProbe) {
                for (std::size_t i = 0; i < types.size(); ++i) {
                    const auto parameter = generic.parameters[i];
                    if (types[i] == deferred && !fixed[i] && (patterns.front() == parameter || hasTypeArgument(patterns.front(), parameter))) {
                        operandNeedsContext = true;
                        return deferred;
                    }
                }
            }
            auto locked = fixed;
            for (std::size_t i = 0; i < types.size(); ++i) locked[i] = fixed[i] || types[i] != deferred;
            if (expected.type != inferred && expected.type != deferred) {
                const auto match = generic.match(result.table, result.table.valueType(patterns.front()), expected.type, types, locked, true);
                if (current) generic.match(result.table, result.table.valueType(patterns.front()), expected.pattern, argumentPatterns, locked, true);
                if (match == GenericFunction::Match::Conflict)
                    return fail(site, "type.deduction-conflict", "The expected return type gives conflicting type arguments.");
            }
            // Explicit auto selects a default even when the call has another source of type information.
            for (std::size_t i = 0; i < types.size(); ++i) {
                if (types[i] != deferred) continue;
                if (!fixed[i]) break;
                types[i] = resolveArgument(i);
                if (types[i] == error) return error;
            }
            const auto contextualTypes = types;
            for (std::size_t i = 0; i < types.size(); ++i) locked[i] = fixed[i] || types[i] != deferred;
            for (auto& input : inputs) {
                if (input.kind != ArgumentKind::Quoted || substitute(generic, input.pattern, contextualTypes) != deferred) continue;
                auto encoding = deferred;
                const auto& shape = result.table[result.table.valueType(input.pattern)];
                if (shape.form == TypeForm::Array) {
                    const auto element = substitute(generic, shape.parts.front(), contextualTypes);
                    encoding = result.table.wrap(TypeForm::Array,
                        element.index > inferred.index && !hasDependentType(element) ? element : result.table.primitive("u8"));
                }
                const auto actual = inInput(input, [&] { return expression(file, input.id, fixedType(encoding), false, input.use); });
                if (auto issue = inInput(input, [&] { return deduce(input, actual, locked); })) return *issue;
                if (substitute(generic, input.pattern, types) == actual) input.actual = actual;
            }
            for (auto& input : inputs) {
                if (input.kind != ArgumentKind::GenericCall || input.actual || substitute(generic, input.pattern, types) != deferred) continue;
                // With no outer context, an inner call may still have a natural string type or a default of its own.
                const auto actual = inInput(input, [&] { return nestedCallType(file, input.id, DeductionMode::WithDefaults); });
                if (actual == deferred) continue;
                if (auto issue = inInput(input, [&] { return deduce(input, actual, locked); })) return *issue;
                input.actual = actual;
            }
            // A dependent runtime argument can still deduce an omitted parameter.
            // Keep the bindings already proved by the other arguments without choosing a default for it.
            if (checkingDefinitions && std::ranges::any_of(inputs, [](const DeductionInput& input) {
                return (input.kind == ArgumentKind::Typed || input.kind == ArgumentKind::GenericCall)
                    && (!input.actual || *input.actual == deferred);
            })) return deferred;
            for (std::size_t i = 0; i < types.size(); ++i) {
                if (types[i] == deferred) {
                    types[i] = resolveArgument(i);
                    if (types[i] == deferred && !fixed[i] && params.items[i].defaults.empty()) {
                        const auto bottom = result.table.primitive("^");
                        if (std::ranges::any_of(inputs, [&](const DeductionInput& input) {
                                return input.actual == bottom && result.table.valueType(input.pattern) == generic.parameters[i];
                            })) types[i] = bottom;
                    }
                } else if (!fixed[i] && result.table[types[i]].form == TypeForm::ValueArgument && !concreteType(types[i])) {
                    // An array may have deduced N before its declared type U.
                    types[i] = substitute(generic, types[i], types);
                    const auto& length = result.table[types[i]];
                    if (length.bits) {
                        const auto type = length.parts.front();
                        if (concreteType(type) && !valueParameterType(type))
                            return fail(site, "type.comptime-parameter", "This type cannot be used for a compile-time value parameter.");
                        const auto width = TypeTable::width(result.table[type].name);
                        if (width && width < 64 && (*length.bits >> width))
                            return fail(site, "type.array-length", "The array length does not fit the parameter type.");
                    }
                }
                if (types[i] == error) return error;
                if (
                    types[i] == deferred
                    && (
                        mode != DeductionMode::Final
                        || (
                            validatingDefault()
                            && std::ranges::any_of(inputs, [](const DeductionInput& input) { return input.actual == deferred; })
                        )
                    )
                ) return deferred;
                if (types[i] == deferred) return argumentFailure(site, {&params.items[i]}, rejected);
            }
            const auto signature = substitute(generic, generic.signature, types);
            if (signature == error) checkIndependentNames();
            if (signature.index <= inferred.index) return signature;
            if (expectedClosure != deferred && runtimeType(signature) != runtimeType(expectedClosure))
                return fail(site, "type.callable-signature",
                    "The instantiated signature does not match the expected closure signature.");
            bool valid = true;
            for (const auto& input : inputs) {
                if (input.actual && (input.use == ExpressionUse::Index || input.use == ExpressionUse::StructuralOperand)) continue;
                const auto want = substitute(generic, input.pattern, types);
                const auto actual = inInput(input, [&] {
                    const auto checked = input.actual ? finish(file, input.id, *input.actual, want, true)
                        : expression(file, input.id, contextual(input.pattern, want), true, input.use);
                    if (mode == DeductionMode::Final && checked != error) requireExpression(file, input.id, checked);
                    return checked;
                });
                if (actual == error) valid = false;
            }
            const auto* expr = std::get_if<ExprID>(&id);
            if (expr && valid && current && signature.index > inferred.index && !patterns.empty()) {
                // A qualified operator is the callee here, so its entire signature is needed.
                const auto& syntax = ast(file).exprs[expr->index].syntax;
                auto pattern = std::holds_alternative<PathExpr>(syntax) ?
                    contextual(generic.signature, signature).pattern :
                    contextual(patterns.front(), result.table[signature].parts.front()).pattern;
                if (std::holds_alternative<IndexExpr>(syntax) && result.table[pattern].form == TypeForm::Pointer)
                    pattern = elementPattern(pattern);
                local.expressionPatterns[patternSite(file, expr->index)] = pattern;
            }
            return valid ? signature : error;
        }
    };
} // namespace AOO::Frontend