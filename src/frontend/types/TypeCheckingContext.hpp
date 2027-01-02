#pragma once

#include "GenericBodyChecks.hpp"
#include "LiteralTyper.hpp"
#include "TypeQueries.hpp"
#include "syntax/generators.hpp"

namespace AOO::Frontend {
    struct TypeCheckingContext : TypeQueries {
    protected:
        using TypeQueries::TypeQueries;

        static inline bool comparableCallable(const SemanticType& shape) {
            return shape.form == TypeForm::Function || (shape.form == TypeForm::Closure && shape.captures.empty());
        }

        inline void foldComparison(FileID file, ExprID id, ExprID lhs, ExprID rhs, ID common, std::string_view op) {
            const auto& left = readRecord(file, lhs);
            const auto& right = readRecord(file, rhs);
            if (!left.constantBits || !right.constantBits) {
                record(file, id).unevaluatedConstant = constantNumber(left) && constantNumber(right);
                return;
            }
            const auto a = result.table.convertBits(*left.constantBits, left.type, common);
            const auto b = result.table.convertBits(*right.constantBits, right.type, common);
            const auto& name = result.table[common].name;
            std::partial_ordering order = a <=> b;
            if (name.starts_with('i')) {
                const IntegerValue format{TypeTable::width(name), true};
                order = std::bit_cast<std::int64_t>(format.extend(a)) <=> std::bit_cast<std::int64_t>(format.extend(b));
            }
            else if (name == "f32") order = std::bit_cast<float>(static_cast<std::uint32_t>(a)) <=> std::bit_cast<float>(static_cast<std::uint32_t>(b));
            else if (name == "f64") order = std::bit_cast<double>(a) <=> std::bit_cast<double>(b);
            record(file, id).constantBits = op == "==" ?
                order == 0
                : op == "!=" ?
                    order != 0
                    : op == "<" ?
                        order < 0
                        : op == ">" ?
                            order > 0
                            : op == "<=" ?
                                order <= 0
                                : order >= 0;
        }

        inline ID iterationElement(ID iter, bool view) const {
            if (result.table[iter].form != TypeForm::Iterator) return error;
            const auto yielded = result.table[iter].parts.front();
            if (!view) return yielded;
            const auto& pointer = result.table[yielded];
            return pointer.form == TypeForm::Pointer ? pointer.parts.front() : error;
        }

        inline ID functionValue(FileID file, ExprID id, ID type, ExpressionUse context) {
            auto& checked = record(file, id);
            if (!checked.target || result.table[type].form != TypeForm::Closure || !checked.receiver.empty()) return type;
            const auto target = *checked.target;
            const auto* fn = std::get_if<FunctionDecl>(&syntaxOf(target));
            if (!fn && !std::holds_alternative<OperatorDecl>(syntaxOf(target))) return type;
            if (fn && fn->contracts && context != ExpressionUse::Callee && std::ranges::any_of(fn->contracts->items,
                [&](const PartialVoid& contract) { return !contract.namesTransferredParameter(fn->parameters); }))
                return fail(ast(file).exprs[id.index].source, "own.contract-callable", "A function with a partial `void` contract must be called directly.");
            SemanticType value{TypeForm::ValueArgument, {}, {type}};
            value.function = ConstantFunction{target.file, target.declaration.index, false, checked.instance};
            const auto* op = std::get_if<OperatorDecl>(&syntaxOf(target));
            const auto name = fn && fn->name ? std::string(interner.text(fn->name->symbol))
                : op && op->operation.spelling ? FunctionInstance::operatorSpelling(interner.text(*op->operation.spelling)) : "op";
            auto& display = result.table.constantFunctions.try_emplace(*value.function, TypeTable::FunctionSpelling{name}).first->second;
            if (checked.instance) {
                const auto& instance = result.instances[*checked.instance];
                display.owner = instance.owner;
                const auto* params = fn && fn->comptimeParameters ? &*fn->comptimeParameters : op && op->comptimeParameters ? &*op->comptimeParameters : nullptr;
                if (params) display.arguments.emplace(instance.arguments.end() - params->items.size(), instance.arguments.end());
            }
            checked.constantValue = result.table.intern(std::move(value));
            return type;
        }

        inline ID convertedType(FileID file, ExprID id, ID actual) {
            const auto& conversions = readRecord(file, id).conversions;
            return conversions.empty() ? actual : conversions.back().target;
        }

        inline ID commonResult(SourceRange at, ID a, ID b, ID expected) {
            if (a == error || b == error) return error;
            if (result.table[b].name == "^") return a;
            if (result.table[a].name == "^") return b;
            const bool inferLength = result.table.inferredArray(expected);
            if (expected != deferred && expected != inferred && !inferLength) return expected;
            if (a == b) return a;
            if (a == deferred || b == deferred) return deferred;
            if (inferLength && checkingDefinitions && matchDependentArrays(a, b)) return deferred;
            if (result.table.accepts(a, b, false)) return a;
            if (result.table.accepts(b, a, false)) return b;
            return fail(at, "type.branch-value", "The branches must produce values of a common type.");
        }

        inline const Variant& variantItem(DeclarationRef ref) const {
            return std::get<Variant>(std::get<EnumDecl>(ast(ref.file).decls[ref.declaration.index].syntax).body.variants[ref.declarator]);
        }

        // Overload resolution and MIR use the ungrouped designator. Keep its
        // call facts on the written parentheses too when resolution bypasses
        // ordinary GroupExpr checking.
        inline void recordGroupedCallee(FileID file, ExprID written, ExprID callee) {
            if (written == callee) return;
            const auto& checked = readRecord(file, callee);
            while (written != callee) {
                record(file, written) = checked;
                written = std::get<GroupExpr>(ast(file).exprs[written.index].syntax).expression;
            }
        }

        inline ExpressionUse parameterUse(const FunctionDecl* fn, std::size_t slot, bool transfer) const {
            if (transfer) return ExpressionUse::Consuming;
            if (fn && fn->contracts && fn->parameters.items[slot].name) {
                const auto name = fn->parameters.items[slot].name->symbol;
                for (const auto& item : fn->contracts->items)
                    if (!item.path.empty() && item.path.front().symbol == name) return ExpressionUse::Consuming;
            }
            return ExpressionUse::Value;
        }

        inline ExpressionUse parameterUse(const FunctionDecl* fn, std::size_t slot, const SemanticType& signature) const {
            return parameterUse(fn, slot, signature.transfers[slot]);
        }

        // Runtime and compile-time argument lists share the positional and named slot rules.
        template<typename Arg, typename Params>
        inline std::optional<std::size_t> argumentSlot(
            const Arg& arg,
            std::size_t position,
            bool& named,
            const Params* params,
            std::vector<bool>& supplied,
            std::size_t offset = 0
        ) {
            auto slot = position;
            if (named && !arg.name) {
                fail(arg.at.source, "type.argument-style", "A positional argument cannot follow a named argument.");
                return {};
            }
            if (arg.name) {
                named = true;
                if (!params) {
                    fail(arg.name->at.source, "type.argument-name", "This callable has no parameter names.");
                    return {};
                }
                const auto it = std::ranges::find_if(params->items, [&](const auto& p) { return p.name && p.name->symbol == arg.name->symbol; });
                if (it == params->items.end()) {
                    fail(arg.name->at.source, "type.argument-name", "No parameter has this name.");
                    return {};
                }
                slot = static_cast<std::size_t>(it - params->items.begin());
            }
            slot += offset;
            if (slot >= supplied.size()) {
                fail(arg.at.source, "type.argument-count", "The call has too many arguments.");
                return {};
            }
            if (supplied[slot]) {
                fail(arg.at.source, "type.duplicate-argument", "This parameter already has an argument.");
                return {};
            }
            supplied[slot] = true;
            return slot;
        }

        template<typename Arg, typename Params>
        inline bool checkNamedArguments(const std::vector<Arg>& arguments, const Params* parameters) {
            std::vector<bool> supplied(parameters ? parameters->items.size() : 0);
            bool named = false;
            for (const auto& argument : arguments) {
                if (argument.name && !argumentSlot(argument, 0, named, parameters, supplied)) return false;
            }
            return true;
        }

        template<typename Arg, typename Params>
        inline std::optional<std::size_t> namedSuffix(
            const Arg& args, const Params& parameters, std::vector<std::size_t>& slots,
            std::vector<bool>& fixed, std::size_t offset = 0
        ) {
            bool named = false;
            auto limit = parameters.items.size();
            for (std::size_t i = 0; i < args.size(); ++i) {
                const auto& arg = args[i];
                if (arg.continuation && named && i) {
                    const auto slot = slots[i - 1];
                    if (!parameters.items[slot].pack || arg.useDefault || args[i - 1].useDefault) {
                        fail(arg.at.source, "type.pack-argument", parameters.items[slot].pack
                            ? "`auto` must be the only argument for this pack."
                            : "Only a pack can receive multiple arguments.");
                        return {};
                    }
                    slots[i] = slot;
                    continue;
                }
                if (!arg.name && !named) continue;
                const auto slot = argumentSlot(arg, i, named, &parameters, fixed, offset);
                if (!slot) return {};
                slots[i] = *slot - offset;
                limit = std::min(limit, slots[i]);
            }
            return limit;
        }

        inline bool distribute(const Arguments& args, const Parameters* params, std::size_t count, std::vector<std::size_t>& slots, bool receiver = false) {
            std::vector<bool> supplied(count);
            if (receiver) supplied.front() = true;
            bool named = false;
            for (std::size_t i = 0; i < args.items.size(); ++i) {
                const auto& arg = args.items[i];
                const auto slot = argumentSlot(arg, i + static_cast<std::size_t>(receiver), named, params, supplied);
                if (!slot) return false;
                slots.push_back(*slot);
                if (arg.useDefault && (!params || params->items[*slot].defaults.empty())) {
                    fail(arg.at.source, "type.argument-default", "This parameter has no default value.");
                    return false;
                }
            }
            for (std::size_t i = 0; i < count; ++i) {
                if (!supplied[i] && !(params && !params->items[i].defaults.empty())) {
                    fail(args.at.source, "type.argument-count", "The call is missing an argument.");
                    return false;
                }
            }
            return true;
        }

        enum struct ArgumentKind { Typed, Contextual, Quoted, GenericCall };
        enum struct DeductionMode { Final, Independent, WithDefaults };
        enum struct SignatureUse { Call, OperatorCandidate };

        inline ArgumentKind argumentKind(FileID file, ExprID id) {
            id = ungroup(file, id);
            const auto& node = ast(file).exprs[id.index].syntax;
            if (const auto* lit = std::get_if<LiteralExpr>(&node)) {
                if (lit->tokenKind == TokenKind::Character || lit->tokenKind == TokenKind::String) return ArgumentKind::Quoted;
                if (interner.text(lit->spelling) == "void") return ArgumentKind::Contextual;
            }
            if (const auto* path = std::get_if<PathExpr>(&node); path && path->segment.name) {
                const auto* target = use(file, id);
                const auto word = interner.text(path->segment.name->symbol);
                if (target && target->target.kind == "reflection" && (word == "name" || word == "module")) return ArgumentKind::Quoted;
            }
            if (literals(file).matches(id) || std::holds_alternative<InitializerExpr>(node)) return ArgumentKind::Contextual;
            auto name = id;
            if (const auto* call = std::get_if<CallExpr>(&node)) {
                name = ungroup(file, call->callee);
                if (const auto* path = std::get_if<PathExpr>(&ast(file).exprs[name.index].syntax);
                    path && path->segment.name && interner.text(path->segment.name->symbol) == "option") {
                    const auto* base = std::get_if<ExprID>(&path->base);
                    const auto* compiler = base ? std::get_if<NameExpr>(&ast(file).exprs[base->index].syntax) : nullptr;
                    if (compiler && compiler->compiler && compiler->name && interner.text(compiler->name->symbol) == "build")
                        return ArgumentKind::Quoted;
                }
                if (const auto* entry = use(file, name)) {
                    if (const auto* ref = identity(entry)) {
                        const Site site{ref->file, ref->declaration.index};
                        const auto owner = owners.find(site);
                        if (
                            generics.contains(site)
                            || (entry->target.kind == "variant" && typeParameters.contains(site))
                            || (owner != owners.end() && typeParameters.contains(owner->second))
                        ) return ArgumentKind::GenericCall;
                    }
                }
            }
            if (std::holds_alternative<NameExpr>(ast(file).exprs[name.index].syntax)) {
                const auto* entry = use(file, name);
                if (entry && entry->target.status == NameStatus::None) return ArgumentKind::Contextual;
            }
            return ArgumentKind::Typed;
        }

        inline bool compatibleQuote(std::string_view spelling, bool character, ID expected, bool constant,
            std::size_t* encodedLength = nullptr) {
            std::vector<Diagnostic> ignored;
            TypedExpression checked;
            const auto use = constant ? LiteralTyper::Use::ConstantProbe : LiteralTyper::Use::Probe;
            return LiteralTyper{result.table, ignored, {}, checked}.quoted(spelling, character, expected, use, encodedLength) != error;
        }

        inline std::optional<bool> literalCondition(FileID file, ExprID expr) const {
            const auto id = ungroup(file, expr);
            const auto* literal = std::get_if<LiteralExpr>(&ast(file).exprs[id.index].syntax);
            if (!literal) return {};
            const auto spelling = interner.text(literal->spelling);
            if (spelling == "true" || spelling == "false") return spelling == "true";
            return {};
        }

        inline bool nullableLiteral(FileID file, ExprID expr) const {
            const auto id = ungroup(file, expr);
            const auto* literal = std::get_if<LiteralExpr>(&ast(file).exprs[id.index].syntax);
            return literal && interner.text(literal->spelling) == "void";
        }

        inline bool namedEmptyVariant(FileID file, ExprID expr, ID want) const {
            const auto id = ungroup(file, expr);
            const auto* name = std::get_if<NameExpr>(&ast(file).exprs[id.index].syntax);
            const auto* entry = use(file, id);
            if (!name || !name->name || name->arguments || !entry || entry->target.status != NameStatus::None) return false;
            const auto* members = membersOf(want);
            if (!members || !members->enumeration) return false;
            const auto found = members->names.find(name->name->symbol);
            if (found == members->names.end() || found->second.kind != "variant") return false;
            const auto* ref = identityOf(found->second);
            return ref && !variantItem(*ref).payload;
        }

        inline const ExprID* literalBranch(FileID file, const IfExpr& branch) const {
            if (branch.head.type) return nullptr;
            if (auto selected = literalCondition(file, branch.head.condition))
                return std::get_if<ExprID>(*selected ? &branch.thenBranch : &branch.otherwise);
            return nullptr;
        }

        inline std::optional<bool> compatibleLiteral(FileID file, ExprID expr, ID want, bool constant) {
            expr = ungroup(file, expr);
            const auto* literal = std::get_if<LiteralExpr>(&ast(file).exprs[expr.index].syntax);
            if (literal) {
                const auto token = interner.text(literal->spelling);
                if (literal->tokenKind == TokenKind::String || literal->tokenKind == TokenKind::Character)
                    return compatibleQuote(token, literal->tokenKind == TokenKind::Character, want, constant);
                if (token == "true" || token == "false") return result.table[want].name == "bool";
                if (token == "void") return result.table[want].form == TypeForm::Nullable;
                if (literal->tokenKind == TokenKind::Integer || literal->tokenKind == TokenKind::Float) {
                    const auto suffix = NumericLiteral(token, literal->tokenKind == TokenKind::Float).suffix;
                    return (suffix.empty() || result.table[want].name == suffix) && literals(file).fits(expr, want);
                }
            }
            if (literals(file).matches(expr)) return literals(file).fits(expr, want);
            if (!constant && namedEmptyVariant(file, expr, want)) return true;
            if (const auto* init = std::get_if<InitializerExpr>(&ast(file).exprs[expr.index].syntax); init && !constant) {
                const auto& array = result.table[want];
                if (array.form != TypeForm::Array || !array.length || init->named || init->hole) return {};
                const auto element = result.table.valueType(array.parts.front());
                const auto& type = result.table[element];
                if (type.form != TypeForm::Primitive || (!TypeTable::width(type.name) && type.name != "bool")) return {};
                auto remaining = *array.length;
                bool fits = true;
                for (const auto& item : init->items) {
                    if (!item.value || item.field || item.useDefault || item.expansion || item.spread) return {};
                    const auto count = item.repeat ? literalRepeatCount(file, *item.repeat) : std::optional<std::uint64_t>{1};
                    if (!count || !*count || compatibleLiteral(file, *item.value, element, false) != true) return {};
                    if (*count > remaining) fits = false;
                    else remaining -= *count;
                }
                return fits && remaining == 0;
            }
            if (const auto* branch = std::get_if<IfExpr>(&ast(file).exprs[expr.index].syntax)) {
                // A literal guard selects one arm. Prove compatible types
                // without instantiating or checking a discarded alternative.
                if (const auto* selected = literalBranch(file, *branch);
                    selected && compatibleLiteral(file, *selected, want, constant) == true) return true;
            }
            return {};
        }

        inline std::optional<std::uint64_t> literalRepeatCount(FileID file, ExprID expr) {
            expr = ungroup(file, expr);
            if (const auto* branch = std::get_if<IfExpr>(&ast(file).exprs[expr.index].syntax)) {
                const auto* selected = literalBranch(file, *branch);
                return selected ? literalRepeatCount(file, *selected) : std::nullopt;
            }
            const auto usize = result.table.primitive("usize");
            if (compatibleLiteral(file, expr, usize, true) != true || !literals(file).matches(expr)) return {};
            return literals(file).integerValue(expr, TypeTable::width("usize"), false);
        }

        struct PendingComptimeArgument {
            const ComptimeArgument* argument = nullptr;
            ExpansionFrame frame;
        };

        struct DeductionInput {
            ExprID id;
            ID pattern;
            ArgumentKind kind;
            ExpressionUse use;
            std::optional<ID> actual{};
            const ExpansionFrame* expansion = nullptr;
        };

        struct Deduction {
            const ComptimeParameterList& params;
            const GenericFunction& generic;
            std::vector<ID> types = std::vector<ID>(params.items.size(), deferred);
            std::vector<bool> fixed = std::vector<bool>(types.size());
            std::vector<PendingComptimeArgument> pending{};
            std::vector<DeductionInput> inputs{};
            std::vector<ID> argumentPatterns = std::vector<ID>(types.size(), deferred);
            std::vector<ValueSpelling> spellings{};
        };

        inline ID expectedClosureType(ID expected) const {
            auto want = result.table.valueType(expected);
            if (result.table[want].form == TypeForm::Nullable) want = result.table[want].parts.front();
            return result.table[want].form == TypeForm::Closure ? want : deferred;
        }

        inline const ComptimeParameterList& comptimeParameters(const FunctionDecl& fn) const {
            static const ComptimeParameterList empty{};
            return fn.comptimeParameters ? *fn.comptimeParameters : empty;
        }

        inline bool cCompatible(ID id) const {
            const auto& shape = result.table[result.table.valueType(id)];
            if (shape.form == TypeForm::Nullable) return cCompatible(shape.parts.front());
            if (shape.form == TypeForm::Pointer) return result.table.pointedTrait(id) == deferred;
            if (shape.form == TypeForm::Nominal)
                return shape.declaration && index.cImports.translatedFiles.contains(shape.declaration->first) && !incompleteCType(id);
            if (shape.form == TypeForm::Closure) {
                const auto& returns = result.table[shape.parts.front()];
                if (returns.name != "void" && returns.name != "^" && !cCompatible(shape.parts.front())) return false;
                return shape.captures.empty()
                    && std::ranges::all_of(shape.transfers, [](bool transfer) { return transfer; })
                    && std::all_of(shape.parts.begin() + 1, shape.parts.end(), [&](ID part) { return cCompatible(part); });
            }
            return shape.form == TypeForm::Primitive && (TypeTable::width(shape.name) || shape.name == "bool" || shape.name == "f32" || shape.name == "f64");
        }

        inline bool floatingType(ID type) const {
            const auto& shape = result.table[type];
            return shape.form == TypeForm::Primitive && (shape.name == "f32" || shape.name == "f64");
        }

        inline ID floatBitsType(ID type) {
            return result.table.primitive(result.table[type].name == "f32" ? "u32" : "u64");
        }

        std::optional<Site> runtimeElseIf;

        inline void markBranch(SourceRange at, bool checked) {
            auto* expansion = activeExpansion(at);
            result.checkedBranches[at.file].mark(at, checked, !current && !expansion);
            if (expansion) expansion->checkedBranches[{at.begin, at.end}] = checked;
            if (current && current->contains(at)) current->checkedBranches[{at.begin, at.end}] = checked;
        }

        inline ID canonicalDefinitionType(ID id, std::map<ID, ID>& checked) {
            if (id.index <= inferred.index) return id;
            if (const auto known = checked.find(id); known != checked.end()) return known->second;
            auto shape = result.table[id];
            // A direct length parameter retains its binding identity even if
            // substitution must later reevaluate the source of its use.
            if (shape.lengthParameter) shape.dependentExpression.reset();
            if (shape.form == TypeForm::PackElement) shape.packSite.reset();
            for (auto& part : shape.parts) part = canonicalDefinitionType(part, checked);
            for (auto& capture : shape.captures) capture = canonicalDefinitionType(capture, checked);
            const auto canonical = result.table.intern(std::move(shape));
            checked.emplace(id, canonical);
            return canonical;
        }

        inline void prepareDefinitionEvaluation(FileID file) {
            if (result.files.contains(file)) return;
            result.files[file].expressions.resize(ast(file).exprs.size());
            literalSubtrees[file].resize(ast(file).exprs.size());
        }

        inline void warnDiscarded(FileID file, BodySyntax body, bool condition) {
            // GenericBodyChecks owns definition-level warnings for generic code.
            if (!reachable || validatingDefault() || (current && current->contains(bodyRange(file, body)))) return;
            if (auto warning = unreachableBranch(ast(file), body, condition);
                warning && unreachableWarnings.emplace(file, warning->range.begin).second)
                discardedWarnings.push_back(std::move(*warning));
        }

        inline TypedStatement& statementRecord(FileID file, StmtID id) {
            const auto at = ast(file).stmts[id.index].source;
            if (auto* expansion = activeExpansion(at)) return expansion->statements[id.index];
            return current && current->contains(at) ? current->statements[id.index] : result.files.at(file).statements[id.index];
        }

        template <typename Map, typename Key>
        inline const typename Map::mapped_type* observedExpansion(FileID file, FunctionInstance* frame, Map TypedExpansion::*member, const Key& key) {
            if (frame != expansionOwner) return nullptr;
            auto path = expansionPath;
            while (!path.empty()) {
                const TypedExpansion* expansion = nullptr;
                if (frame) {
                    const auto found = frame->expansions.find(path);
                    if (found != frame->expansions.end()) expansion = &found->second;
                } else {
                    const auto found = result.fileExpansions.find({file, path});
                    if (found != result.fileExpansions.end()) expansion = &found->second;
                }
                if (expansion) if (const auto found = (expansion->*member).find(key); found != (expansion->*member).end())
                    return &found->second;
                path.pop_back();
            }
            return nullptr;
        }

        inline const TypedStatement* observedStatement(FileID file, StmtID id) {
            const auto at = ast(file).stmts[id.index].source;
            const auto frame = environment(at).instance;
            const auto find = [&](const auto& statements) -> const TypedStatement* {
                const auto record = statements.find(id.index);
                return record == statements.end() ? nullptr : &record->second;
            };
            if (const auto* typed = observedExpansion(file, frame, &TypedExpansion::statements, id.index)) return typed;
            if (frame) return find(frame->statements);
            const auto checked = result.files.find(file);
            return checked == result.files.end() ? nullptr : find(checked->second.statements);
        }

        struct GeneratorType {
            Expected returned;
            std::optional<Expected> yielded;
        };

        inline void generatorParameters(const Parameters& parameters, const std::optional<VoidContracts>& contracts = {}) {
            for (const auto& parameter : parameters.items)
                if (!parameter.receiver && !parameter.transfer)
                    fail(parameter.at.source, "type.generator-parameter", "A generator parameter must use a void contract.");
            if (contracts)
                fail(contracts->at.source, "type.generator-contract", "A generator function cannot use a partial void contract.");
        }

        inline GeneratorType generatorType(FileID file, StmtID body, Expected output, const Parameters& parameters,
            const std::optional<VoidContracts>& contracts = {}) {
            const auto& iter = result.table[output.type];
            if (iter.form != TypeForm::Iterator || !hasSourceYield(ast(file), body)) return {output, {}};
            generatorParameters(parameters, contracts);
            const auto& pattern = result.table[output.pattern];
            const auto& parts = pattern.form == TypeForm::Iterator ? pattern.parts : iter.parts;
            return {{iter.parts.back(), parts.back()}, Expected{iter.parts.front(), parts.front()}};
        }

        inline bool usesTypeAlias(SourceRange at) const {
            const auto uses = aliasUses.find(at.file);
            if (uses == aliasUses.end()) return false;
            const auto first = std::ranges::lower_bound(uses->second, at.begin);
            return first != uses->second.end() && *first < at.end;
        }

        std::set<SourceRange> reportedInterfaces;
    };
} // namespace AOO::Frontend