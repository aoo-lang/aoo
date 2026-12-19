#pragma once

#include <algorithm>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "builtinNames.hpp"
#include "resolve/modules.hpp"
#include "IntegerValue.hpp"

namespace AOO {
    struct SemanticTypeID {
        std::size_t index = 0;
        inline std::strong_ordering operator<=>(const SemanticTypeID&) const = default;
    };

    enum struct TypeForm {
        Deferred,
        Error,
        Auto,
        Literal,
        Primitive,
        Nominal,
        AliasDeclaration,
        Parameter,
        Mutable,
        Pointer,
        Nullable,
        Slice,
        Array,
        Range,
        InclusiveRange,
        Iterator,
        Function,
        Closure,
        Trait,
        TraitSelf,
        TraitCombination,
        TraitImplementation,
        ValueParameter,
        ValueArgument,
        Pack,
        PackElement
    };

    using ConstantTarget = std::tuple<FileID, std::size_t, std::size_t>;
    struct ConstantFunction {
        enum struct Builtin { None, F32FromBits, F64FromBits, F32ToBits, F64ToBits };
        FileID file;
        std::size_t index;
        bool lambda;
        std::optional<std::size_t> instance{};
        Builtin builtin = Builtin::None;
        inline auto operator<=>(const ConstantFunction&) const = default;
    };
    struct StaticAddress {
        ConstantTarget global;
        SemanticTypeID storage;
        std::vector<std::uint64_t> path{};
        inline auto operator<=>(const StaticAddress&) const = default;
    };

    // Exclusive ends keep repeated array initializers compact and canonical.
    struct ConstantElements {
        using Run = std::pair<std::uint64_t, SemanticTypeID>;
        std::vector<Run> runs;
        inline auto operator<=>(const ConstantElements&) const = default;
        inline std::uint64_t size() const { return runs.empty() ? 0 : runs.back().first; }
        inline void append(SemanticTypeID value, std::uint64_t count = 1) {
            if (!count) return;
            const auto end = size() + count;
            if (!runs.empty() && runs.back().second == value) runs.back().first = end;
            else runs.emplace_back(end, value);
        }
        inline SemanticTypeID at(std::uint64_t index) const {
            return std::ranges::upper_bound(runs, index, {}, &Run::first)->second;
        }
    };

    struct ArrayLengthExpression {
        FileID file;
        std::size_t expression;
        std::map<std::size_t, SemanticTypeID> bindings;
        inline auto operator<=>(const ArrayLengthExpression&) const = default;
    };

    struct SemanticType {
        TypeForm form;
        std::string name{};
        std::vector<SemanticTypeID> parts{};
        std::vector<bool> transfers{};
        std::optional<std::pair<FileID, std::size_t>> declaration{};
        std::optional<std::uint64_t> length{};
        std::vector<SemanticTypeID> captures{};
        std::optional<SemanticTypeID> lengthParameter{};
        std::optional<std::uint64_t> bits{};
        ConstantElements elements{};
        std::optional<StaticAddress> address{};
        std::optional<ConstantTarget> variant{};
        std::optional<ConstantFunction> function{};
        std::optional<ArrayLengthExpression> lengthExpression{};
        std::optional<SourceRange> packIndexSource{};
        inline std::strong_ordering operator<=>(const SemanticType&) const = default;
    };

    struct TypeTable {
        static inline constexpr SemanticTypeID deferred{0}, error{1}, inferred{2};
        std::deque<SemanticType> entries;
        std::map<SemanticType, SemanticTypeID> ids;
        // The interned graph shares nodes. Rendering Pair<T, T> visits T
        // twice, so estimate the expanded size before descending into it.
        static constexpr unsigned displayLimit = 512;
        std::vector<unsigned> displaySizes;
        std::vector<bool> containsApplications;

        inline TypeTable() {
            intern({TypeForm::Deferred, "deferred"});
            intern({TypeForm::Error, "error"});
            intern({TypeForm::Auto, "auto"});
            for (auto name : detail::integerSuffixes) primitive(name);
            for (auto name : detail::floatSuffixes) primitive(name);
            primitive("bool");
            primitive("void");
            primitive("^");
        }

        inline SemanticTypeID intern(SemanticType type) {
            if (type.form == TypeForm::Mutable) {
                const auto element = type.parts.front();
                const auto& base = (*this)[element];
                if (base.form == TypeForm::Mutable || (base.form == TypeForm::Primitive && base.name == "void")) return element;
            }
            const auto [where, added] = ids.try_emplace(type, entries.size());
            if (added) {
                unsigned size = 1;
                bool application = type.form == TypeForm::Nominal || type.form == TypeForm::Trait;
                for (auto part : type.parts) {
                    size = std::min(displayLimit + 1, size + displaySizes[part.index]);
                    application |= containsApplications[part.index];
                }
                if (type.form == TypeForm::Range || type.form == TypeForm::InclusiveRange) size *= 2;
                for (auto capture : type.captures) size = std::min(displayLimit + 1, size + displaySizes[capture.index]);
                for (const auto& [end, element] : type.elements.runs) size = std::min(displayLimit + 1, size + displaySizes[element.index]);
                displaySizes.push_back(size);
                containsApplications.push_back(application);
                entries.push_back(std::move(type));
            }
            return where->second;
        }

        inline const SemanticType& operator[](SemanticTypeID id) const { return entries[id.index]; }
        inline SemanticTypeID primitive(std::string_view name) { return intern({TypeForm::Primitive, std::string(name)}); }
        inline SemanticTypeID valueArgument(SemanticTypeID type, std::uint64_t bits) {
            SemanticType argument{TypeForm::ValueArgument, {}, {type}};
            argument.bits = bits;
            return intern(std::move(argument));
        }
        inline SemanticTypeID pack(std::vector<SemanticTypeID> elements) {
            return intern({TypeForm::Pack, {}, std::move(elements)});
        }
        inline SemanticTypeID wrap(TypeForm form, SemanticTypeID element, std::optional<std::uint64_t> length = {}) {
            if (element == deferred || element == error) return element;
            return intern({form, {}, {element}, {}, {}, length});
        }
        inline SemanticTypeID valueType(SemanticTypeID id) const {
            const auto& type = (*this)[id];
            return type.form == TypeForm::Mutable ? type.parts.front() : id;
        }

        inline SemanticTypeID pointedTrait(SemanticTypeID id) const {
            id = valueType(id);
            if (entries[id.index].form == TypeForm::Nullable) id = entries[id.index].parts.front();
            if (entries[id.index].form != TypeForm::Pointer) return deferred;
            const auto base = valueType(entries[id.index].parts.front());
            return entries[base.index].form == TypeForm::Trait ? base : deferred;
        }

        inline bool abbreviated(SemanticTypeID id) const { return displaySizes[id.index] > displayLimit; }

        inline std::string spelling(SemanticTypeID id) const {
            const auto& type = (*this)[id];
            if (abbreviated(id)) return type.name.empty() ? "..." : type.name + "<...>";
            if ((type.form == TypeForm::Nominal || type.form == TypeForm::Trait) && !type.parts.empty()) {
                auto result = type.name + "<";
                for (std::size_t i = 0; i < type.parts.size(); ++i) {
                    if (i) result += ", ";
                    result += spelling(type.parts[i]);
                }
                return result + ">";
            }
            if (type.form == TypeForm::TraitCombination) {
                if (type.parts.size() == 1) return spelling(type.parts.front());
                return "(" + spelling(type.parts[0]) + " " + type.name + " " + spelling(type.parts[1]) + ")";
            }
            if (type.form == TypeForm::Pack) {
                std::string text;
                for (auto element : type.parts) {
                    if (!text.empty()) text += ", ";
                    text += spelling(element);
                }
                return text;
            }
            if (!type.name.empty()) return type.name;
            if (type.form == TypeForm::ValueArgument) {
                const auto& name = (*this)[type.parts.front()].name;
                if (type.function) {
                    const auto& fn = *type.function;
                    return std::string(fn.lambda ? "lambda(" : "function(") + std::to_string(fn.file) + "," + std::to_string(fn.index) + (fn.instance ? "," + std::to_string(*fn.instance) : "") + ")";
                }
                if (type.address) {
                    const auto& [file, decl, slot] = type.address->global;
                    auto text = "&global(" + std::to_string(file) + "," + std::to_string(decl) + "," + std::to_string(slot) + ")";
                    for (auto index : type.address->path) text += "[" + std::to_string(index) + "]";
                    return text;
                }
                if (!type.bits) {
                    auto text = spelling(type.parts.front()) + "{";
                    if (type.variant) text += "variant " + std::to_string(std::get<2>(*type.variant)) + ": ";
                    std::uint64_t start = 0;
                    for (const auto& [end, element] : type.elements.runs) {
                        if (start) text += ", ";
                        text += spelling(element);
                        if (end - start > 1) text += " x " + std::to_string(end - start);
                        start = end;
                    }
                    return text + "}";
                }
                if (name == "bool") return *type.bits ? "true" : "false";
                if (name.starts_with('u')) return std::to_string(*type.bits) + name;
                if (name.starts_with('i')) {
                    const auto extended = IntegerValue{width(name), true}.extend(*type.bits);
                    return std::to_string(std::bit_cast<std::int64_t>(extended)) + name;
                }
                return name + "(" + std::to_string(*type.bits) + " bits)";
            }
            const auto grouped = [&](SemanticTypeID part) {
                const auto form = (*this)[part].form;
                auto text = spelling(part);
                return form == TypeForm::Iterator || form == TypeForm::Range || form == TypeForm::InclusiveRange ? "(" + text + ")" : text;
            };
            const auto base = grouped(type.parts.front());
            switch (type.form) {
                case TypeForm::Mutable: return base + "!";
                case TypeForm::Pointer: return base + "*";
                case TypeForm::Nullable: return base + "?";
                case TypeForm::Slice: return base + "[]";
                case TypeForm::Range: return base + ".." + base;
                case TypeForm::InclusiveRange: return base + "..=" + base;
                case TypeForm::Iterator: return base + "~>" + grouped(type.parts.back());
                case TypeForm::PackElement:
                case TypeForm::Array: {
                    if (type.length) return base + "[" + std::to_string(*type.length) + "]";
                    if (type.lengthParameter) return base + "[" + spelling(*type.lengthParameter) + "]";
                    return base + (type.lengthExpression ? "[<dependent>]" : "[auto]");
                }
                default: break;
            }
            std::string result;
            if (type.form == TypeForm::Closure) {
                result = "[";
                for (std::size_t i = 0; i < type.captures.size(); ++i) {
                    if (i) result += ", ";
                    result += spelling(type.captures[i]);
                }
                result += "]";
            }
            result += base + "(";
            for (std::size_t i = 1; i < type.parts.size(); ++i) {
                if (i > 1) result += ", ";
                if (type.transfers[i - 1]) result += "~";
                result += spelling(type.parts[i]);
            }
            return result + ")";
        }

        static inline unsigned width(std::string_view name) {
            if (name == "usize" || name == "isize") return sizeof(std::size_t) * 8;
            if (name.size() < 2 || (name[0] != 'u' && name[0] != 'i' && name[0] != 'f')) return 0;
            const auto bits = name.substr(1);
            return bits == "8" ? 8 : bits == "16" ? 16 : bits == "32" ? 32 : bits == "64" ? 64 : 0;
        }

        inline std::uint64_t convertBits(std::uint64_t bits, SemanticTypeID source, SemanticTypeID target) const {
            const auto& from = (*this)[valueType(source)].name;
            const auto& to = (*this)[valueType(target)].name;
            if (from == to || !width(from) || !width(to)) return bits;
            const IntegerValue src{width(from), from.starts_with('i')}, dst{width(to), to.starts_with('i')};
            if (from.starts_with('f')) {
                const double value = src.width == 32 ? std::bit_cast<float>(static_cast<std::uint32_t>(bits)) : std::bit_cast<double>(bits);
                if (!to.starts_with('f')) return dst.fromFloat(value);
                if (dst.width == 32) return std::bit_cast<std::uint32_t>(static_cast<float>(value));
                return std::bit_cast<std::uint64_t>(value);
            }
            if (!to.starts_with('f')) return src.extend(bits) & dst.mask();
            if (dst.width == 32) return std::bit_cast<std::uint32_t>(src.toFloat<float>(bits));
            return std::bit_cast<std::uint64_t>(src.toFloat<double>(bits));
        }

        inline bool inferredArray(SemanticTypeID id) const {
            const auto& shape = (*this)[valueType(id)];
            return shape.form == TypeForm::Array && ((!shape.length && !shape.lengthParameter && !shape.lengthExpression) || inferredArray(shape.parts.front()));
        }

        inline bool matchesArray(SemanticTypeID expected, SemanticTypeID actual) const {
            if (expected == actual) return true;
            const auto& to = (*this)[expected];
            const auto& from = (*this)[actual];
            return to.form == TypeForm::Array
                && from.form == TypeForm::Array
                && (!to.length || to.length == from.length)
                && (!to.lengthParameter || to.lengthParameter == from.lengthParameter)
                && (!to.lengthExpression || to.lengthExpression == from.lengthExpression)
                && matchesArray(to.parts.front(), from.parts.front());
        }

        inline bool sameShape(SemanticTypeID left, SemanticTypeID right) const {
            left = valueType(left);
            right = valueType(right);
            if ((*this)[left].form == TypeForm::Nullable) left = (*this)[left].parts.front();
            if ((*this)[right].form == TypeForm::Nullable) right = (*this)[right].parts.front();
            if (left == right) return true;
            const auto& a = (*this)[left];
            const auto& b = (*this)[right];
            return a.form == b.form
                && (a.form == TypeForm::Array || a.form == TypeForm::Pointer || a.form == TypeForm::Slice)
                && a.length == b.length
                && a.lengthParameter == b.lengthParameter
                && a.lengthExpression == b.lengthExpression
                && sameShape(a.parts.front(), b.parts.front());
        }

        inline SemanticTypeID withoutOuterAttributes(SemanticTypeID id) const {
            while ((*this)[id].form == TypeForm::Mutable || (*this)[id].form == TypeForm::Nullable)
                id = (*this)[id].parts.front();
            return id;
        }
        inline bool sameCType(SemanticTypeID left, SemanticTypeID right) const {
            left = withoutOuterAttributes(left);
            right = withoutOuterAttributes(right);
            if (left == right || left == deferred || right == deferred || left == error || right == error) return true;
            const auto& a = (*this)[left];
            const auto& b = (*this)[right];
            if (a.form != b.form || (a.form != TypeForm::Pointer && a.form != TypeForm::Closure) || a.parts.size() != b.parts.size() || a.transfers != b.transfers || a.captures != b.captures) return false;
            for (std::size_t i = 0; i < a.parts.size(); ++i)
                if (!sameCType(a.parts[i], b.parts[i])) return false;
            return true;
        }

        inline bool accepts(SemanticTypeID expected, SemanticTypeID actual, bool exact) const {
            expected = valueType(expected);
            actual = valueType(actual);
            if (entries[actual.index].form == TypeForm::TraitImplementation && entries[expected.index].name == "bool") return true;
            if (
                expected == actual
                || expected == deferred
                || expected == inferred
                || actual == deferred
                || expected == error
                || actual == error
            ) return true;
            const auto& to = (*this)[expected];
            const auto& from = (*this)[actual];
            if (matchesArray(expected, actual)) return true;
            if (exact) return false;
            if (to.form == TypeForm::Primitive && from.form == TypeForm::Primitive)
                return to.name.front() == from.name.front() && width(from.name) > 0 && width(from.name) < width(to.name);
            if (from.form == TypeForm::Nullable && to.form != TypeForm::Nullable) return false;
            const auto target = to.form == TypeForm::Nullable ? to.parts.front() : expected;
            const auto source = from.form == TypeForm::Nullable ? from.parts.front() : actual;
            const auto& outer = (*this)[target];
            const auto& inner = (*this)[source];
            if (outer.form == TypeForm::Closure && target == source) return true;
            if (outer.form != inner.form || (outer.form != TypeForm::Pointer && outer.form != TypeForm::Slice)) return false;
            return outer.parts == inner.parts || outer.parts.front() == valueType(inner.parts.front());
        }
    };

    enum struct ValueCategory { Unknown, Place, Prvalue };

    struct ImplicitConversion {
        std::string_view kind;
        SemanticTypeID target;
    };

    struct ComparisonConversion {
        bool right;
        std::vector<ImplicitConversion> steps;
    };

    struct TypedPattern {
        PatternID pattern;
        std::size_t arm;
        std::optional<DeclarationRef> variant{};
        std::optional<SourceRange> binding{};
        SemanticTypeID payload{};
    };

    struct ControlTarget {
        std::variant<StmtID, ExprID> node;
    };

    struct TypedStatement {
        SemanticTypeID type{};
        std::optional<SemanticTypeID> iterator{};
        std::optional<ControlTarget> target{};
        std::optional<std::size_t> packIterations{};
        bool runtimePack = false;
    };

    using ExpansionPath = std::vector<std::pair<std::size_t, std::size_t>>;

    struct TypedArgument {
        ExprID value;
        SourceRange source;
        std::size_t slot;
        ExpansionPath expansion{};
    };

    struct TypedShorthand {
        std::size_t use;
        SemanticTypeID type;
        std::vector<ImplicitConversion> conversions;
    };

    struct TypedExpression {
        SemanticTypeID type{};
        SemanticTypeID expected{};
        std::optional<std::uint64_t> constantBits{};
        std::optional<std::size_t> instance{};
        std::optional<std::uint64_t> stringSliceLength{};
        std::optional<ExprID> selectedBranch{};
        ValueCategory category = ValueCategory::Unknown;
        std::vector<ImplicitConversion> conversions{};
        std::optional<DeclarationRef> target{};
        std::string_view receiver{};
        std::string_view builtin{};
        std::optional<DeclarationRef> condition{};
        std::optional<std::size_t> conditionInstance{};
        std::optional<DeclarationRef> equalityOperator{};
        bool comparisonReversed = false;
        bool equalityReversed = false;
        std::optional<DeclarationRef> iterationOperator{};
        std::vector<DeclarationRef> failures{};
        std::vector<TypedPattern> patterns{};
        std::optional<ControlTarget> exit{};
        std::vector<std::size_t> argumentSlots{};
        bool numericLiteral = false;
        std::optional<std::vector<std::uint32_t>> stringUnits{};
        std::optional<SemanticTypeID> layoutType{};
        std::optional<SemanticTypeID> constantValue{};
        std::optional<bool> compileTimeBranch{};
        std::optional<ExprID> traitReceiver{};
        std::optional<std::size_t> dispatchSlot{};
        std::optional<SemanticTypeID> trait{};
        std::optional<SemanticTypeID> traitOwner{};
        std::optional<SemanticTypeID> pathOwner{};
        std::optional<DeclarationRef> traitDeclaration{};
        std::optional<std::size_t> equalityInstance{};
        std::vector<std::pair<std::size_t, SemanticTypeID>> traitDefaults{};
        std::optional<DeclarationRef> sliceLength{};
        std::optional<std::size_t> lengthInstance{};
        SemanticTypeID rangeType{};
        std::optional<std::vector<TypedArgument>> arguments{};
        std::vector<std::size_t> parameterSlots{};
        std::map<std::size_t, ExprID> runtimeDefaults{};
        std::optional<std::vector<std::pair<InitializerItem, ExpansionPath>>> initializers{};
        std::optional<std::size_t> packElement{};
        std::vector<ExpansionPath> foldPatterns{};
        bool unevaluatedConstant = false;
        // A parametric constant is evaluated in an instance, but it isn't a
        // runtime call. Keep its substitutions out of the call target and dump.
        std::optional<std::size_t> constantInstance{};
        std::vector<std::pair<std::size_t, TypedShorthand>> shorthands{};
        std::optional<ComparisonConversion> equalityConversion{};
    };

    struct TypedBinding {
        Symbol name;
        SourceRange site;
        SemanticTypeID type;
    };

    struct FileTypes {
        std::vector<TypedExpression> expressions;
        std::map<std::size_t, TypedStatement> statements;
        std::vector<TypedBinding> declarations;
        std::map<std::size_t, std::set<SemanticTypeID>> aliasApplications{};
        // The same literal syntax can denote a value or a compile-time type argument.
        std::set<std::size_t> typeLiterals{};
    };

    struct TypedExpansion {
        std::map<std::size_t, TypedExpression> expressions;
        std::map<std::size_t, TypedStatement> statements;
        std::vector<TypedBinding> declarations;
    };

    struct FunctionInstance {
        SourceRange source;
        DeclID declaration;
        std::vector<SemanticTypeID> arguments;
        SemanticTypeID signature;
        std::optional<std::size_t> parent;
        std::map<std::size_t, TypedExpression> expressions{};
        std::map<std::size_t, TypedStatement> statements{};
        std::vector<TypedBinding> declarations{};

        std::optional<SemanticTypeID> owner{};
        std::optional<SemanticTypeID> trait{};
        bool defaultMethod = false;
        std::size_t recursiveDepth = 1;
        std::map<std::pair<std::size_t, std::size_t>, bool> checkedBranches{};
        std::optional<SourceRange> callSite{};
        std::map<ExpansionPath, TypedExpansion> expansions{};
        std::vector<std::size_t> parameterSlots{};

        inline static std::string operatorSpelling(std::string_view name) {
            return std::string(name == "if" || name == "in" || name == "in!" ? "op " : "op") + std::string(name);
        }

        inline std::string diagnosticContext(const AST& tree, const TypeTable& table, const Interner& interner) const {
            const auto& syntax = tree.decls[declaration.index].syntax;
            const auto* fn = std::get_if<FunctionDecl>(&syntax);
            const auto* op = std::get_if<OperatorDecl>(&syntax);
            const auto* params = fn && fn->comptimeParameters ? &*fn->comptimeParameters
                : op && op->comptimeParameters ? &*op->comptimeParameters : nullptr;
            const bool genericOwner = owner && !table[*owner].parts.empty();
            const bool genericTrait = trait && !table[*trait].parts.empty();
            if (!params && !genericOwner && !genericTrait) return {};
            std::string specialization;
            if (owner) {
                specialization = table.spelling(*owner);
                if (trait) specialization = "(" + table.spelling(*trait) + " in " + specialization + ")";
                if (fn || op) specialization += ':';
            }
            if (fn) {
                if (!fn->name) return {};
                specialization += interner.text(fn->name->symbol);
            }
            else if (op) {
                if (op->operation.spelling) {
                    specialization += operatorSpelling(interner.text(*op->operation.spelling));
                }
                else {
                    specialization += "op";
                    const auto& parts = table[signature].parts;
                    if (!parts.empty()) specialization += " " + table.spelling(parts.front());
                }
            }
            if (params) {
                const auto offset = arguments.size() - params->items.size();
                specialization += '<';
                for (auto i = offset; i < arguments.size(); ++i) {
                    if (i != offset) specialization += ", ";
                    specialization += table.spelling(arguments[i]);
                }
                specialization += '>';
            }
            return (fn || op ? "In " : "In the destructor of ") + diagnosticCode(specialization) + ".";
        }

        inline void annotate(Diagnostic& diagnostic, const std::string& context) const {
            if (diagnostic.context.empty()) diagnostic.context = context;
            if (callSite && *callSite != diagnostic.range) diagnostic.related.push_back({*callSite, "Instantiated here"});
        }

        inline void annotate(std::vector<Diagnostic>& diagnostics, std::size_t first, const AST& tree, const TypeTable& table, const Interner& interner) const {
            if (first == diagnostics.size()) return;
            const auto context = diagnosticContext(tree, table, interner);
            if (context.empty()) return;
            for (auto i = first; i < diagnostics.size(); ++i)
                if (contains(diagnostics[i].range)) annotate(diagnostics[i], context);
        }

        inline bool contains(SourceRange at) const {
            return source.file == at.file && source.begin <= at.begin && at.end <= source.end;
        }
    };

    struct TypedEnum {
        SemanticTypeID tag{};
        std::vector<std::pair<DeclarationRef, std::uint64_t>> discriminants;
        std::map<std::pair<FileID, std::size_t>, SemanticTypeID> payloadTypes;
    };

    enum struct DupMode { Explicit, Implicit, Disabled };

    // Append ranges from one file in start order. An earlier range with a
    // greater end already contains every query that a later, shorter range could cover.
    class SourceRangeIndex {
        using Bounds = std::pair<std::size_t, std::size_t>;
        std::vector<Bounds> ranges;

    public:
        inline void append(std::size_t begin, std::size_t end) {
            if (ranges.empty() || ranges.back().second < end) ranges.emplace_back(begin, end);
        }

        inline bool contains(SourceRange at) const {
            const auto next = std::ranges::upper_bound(ranges, at.begin, {}, &Bounds::first);
            return next != ranges.begin() && (next - 1)->second >= at.end;
        }
    };

    class FileBranches {
        std::map<std::pair<std::size_t, std::size_t>, bool> checked;
        mutable std::optional<SourceRangeIndex> discardedRanges;

    public:
        inline void mark(SourceRange at, bool taken) {
            auto [it, inserted] = checked.try_emplace({at.begin, at.end}, taken);
            if ((inserted && !taken) || (taken && !it->second)) discardedRanges.reset();
            it->second |= taken;
        }

        inline bool discarded(SourceRange at) const {
            if (!discardedRanges) {
                discardedRanges.emplace();
                for (const auto& [range, taken] : checked)
                    if (!taken) discardedRanges->append(range.first, range.second);
            }
            return discardedRanges->contains(at);
        }
    };

    struct TraitTarget {
        DeclarationRef declaration;
        std::size_t instance;
    };

    struct DispatchTable {
        std::vector<std::string> fields;
        std::vector<TraitTarget> methods;
    };

    struct ProgramTypes {
        bool stopped = false;
        std::map<std::pair<SemanticTypeID, SemanticTypeID>, DispatchTable> dispatchTables;
        std::map<std::size_t, std::vector<std::optional<TraitTarget>>> forwarding;
        std::map<FileID, FileBranches> checkedBranches;
        inline bool discarded(SourceRange at) const {
            const auto file = checkedBranches.find(at.file);
            return file != checkedBranches.end() && file->second.discarded(at);
        }
        std::map<ConstantTarget, SemanticTypeID> globalConstants;
        std::set<SemanticTypeID> cClosures;
        std::map<Symbol, DeclarationRef, SymbolOrder> cExports;
        std::map<std::pair<FileID, std::size_t>, SemanticTypeID> operatorSignatures;
        std::map<std::tuple<FileID, std::size_t, SemanticTypeID>, std::size_t> operatorInstances;
        std::map<std::tuple<SemanticTypeID, FileID, std::size_t, std::size_t>, SemanticTypeID> fieldTypes;
        std::map<std::tuple<SemanticTypeID, FileID, std::size_t>, std::size_t> fieldDefaultInstances;
        std::map<SemanticTypeID, DupMode> duplication;
        std::map<SemanticTypeID, std::size_t> destructorInstances;
        TypeTable table;
        std::map<FileID, FileTypes> files;
        std::map<SemanticTypeID, TypedEnum> enums;
        std::deque<FunctionInstance> instances;
        std::vector<Diagnostic> definitionWrites;
        std::vector<Diagnostic> diagnostics;

        inline TypedExpression& expression(SourceRange at, ExprID id, FunctionInstance* instance) {
            if (instance && instance->contains(at)) return instance->expressions[id.index];
            return files.at(at.file).expressions[id.index];
        }
    };
    struct GenericDefinitions {
        ProgramTypes types;
        std::vector<std::size_t> bodies;
    };
} // namespace AOO