#pragma once

#include "reflection.hpp"

#include <algorithm>
#include <bit>
#include <charconv>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "builtinNames.hpp"
#include "resolve/modules.hpp"
#include "IntegerValue.hpp"

namespace AOO::Frontend {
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
        ValueExpression,
        DependentType,
        ValueArgument,
        Pack,
        PackElement
    };

    using ConstantTarget = std::tuple<FileID, std::size_t, std::size_t>;
    using ExpansionPath = std::vector<std::pair<std::size_t, std::size_t>>;
    struct ConstantFunction {
        enum struct Builtin { None, F32FromBits, F64FromBits, F32ToBits, F64ToBits, EnumTag };
        FileID file;
        std::size_t index;
        bool lambda;
        std::optional<std::size_t> instance{};
        Builtin builtin = Builtin::None;
        ExpansionPath expansion{};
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

    // The same syntax can occur under different alias and function bindings.
    struct DependentExpression {
        struct CallableExpansion {
            std::size_t offset;
            std::vector<SemanticTypeID> packs;
            inline auto operator<=>(const CallableExpansion&) const = default;
        };
        enum struct Kind { Value, Type, TypePath, Element, BranchType };
        FileID file;
        std::size_t node;
        std::map<std::pair<FileID, std::size_t>, SemanticTypeID> bindings;
        Kind kind = Kind::Value;
        std::optional<SemanticTypeID> owner{};
        std::optional<SemanticTypeID> trait{};
        bool defaultMethod = false;
        std::vector<std::pair<std::size_t, std::size_t>> expansion{};
        SourceRange elementSite{};
        std::optional<TypeForm> callableForm{};
        std::optional<ReflectionSpace> reflectionSpace{};
        std::vector<CallableExpansion> callableExpansions{};
        std::optional<SourceRange> runtimeBoundary{};
        std::vector<SemanticTypeID> runtimeSelections{};
        inline auto operator<=>(const DependentExpression&) const = default;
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
        std::optional<DependentExpression> dependentExpression{};
        std::optional<SourceRange> packSite{};
        std::optional<SemanticTypeID> packPatternParameter{};
        bool emptySlice = false;
        std::optional<SourceRange> literalAddress{};
        std::optional<SemanticTypeID> runtimePackSource{};
        inline std::strong_ordering operator<=>(const SemanticType&) const = default;
    };

    // A source spelling belongs to an occurrence, never to the interned value.
    struct ValueSpelling {
        std::string literal{};
        std::vector<ValueSpelling> elements{};
    };

    struct ConstantDisplayNames {
        struct Compound {
            bool positional;
            std::vector<std::string> fields;
        };
        std::map<std::pair<FileID, std::size_t>, Compound> compounds;
        std::map<ConstantTarget, std::string> variants;
    };

    // Interned nodes and their metadata never change. A scoped trial sees
    // the parent's IDs and assigns subsequent IDs only in its own suffix.
    class TypeGraph {
        struct Entry {
            SemanticType type;
            unsigned display;
            bool application;
            bool knownPackLength;
        };
        std::deque<Entry> entries;
        std::map<SemanticType, SemanticTypeID> ids;
        const TypeGraph* parent = nullptr;
        std::size_t prefix = 0;
        bool lendToTrial = false;

    public:
        TypeGraph() = default;
        inline TypeGraph(const TypeGraph& other) {
            if (other.lendToTrial) {
                parent = other.parent && other.entries.empty() ? other.parent : &other;
                prefix = other.size();
            } else if (!other.parent) {
                entries = other.entries;
                ids = other.ids;
            } else {
                for (std::size_t i = 0; i != other.size(); ++i) {
                    const auto& item = other.at(SemanticTypeID{i});
                    append(item.type, item.display, item.application, item.knownPackLength);
                }
            }
        }
        TypeGraph(TypeGraph&&) = default;
        TypeGraph& operator=(TypeGraph&&) = default;
        inline TypeGraph& operator=(const TypeGraph& other) {
            if (this != &other) *this = TypeGraph(other);
            return *this;
        }

        inline void trialCopies(bool enable) { lendToTrial = enable; }
        inline std::size_t size() const { return prefix + entries.size(); }
        inline const Entry& at(SemanticTypeID id) const {
            for (auto* graph = this; graph; graph = graph->parent)
                if (id.index >= graph->prefix) return graph->entries[id.index - graph->prefix];
            std::unreachable();
        }
        inline std::optional<SemanticTypeID> find(const SemanticType& type) const {
            for (auto* graph = this; graph; graph = graph->parent)
                if (const auto found = graph->ids.find(type); found != graph->ids.end()) return found->second;
            return {};
        }
        inline SemanticTypeID append(SemanticType type, unsigned display, bool application, bool knownPackLength) {
            const SemanticTypeID id{size()};
            ids.emplace(type, id);
            entries.push_back({std::move(type), display, application, knownPackLength});
            return id;
        }
    };

    struct TypeTable {
    private:
        TypeGraph graph;
    public:
        static inline constexpr SemanticTypeID deferred{0}, error{1}, inferred{2};
        // The interned graph shares nodes. Rendering Pair<T, T> visits T
        // twice, so estimate the expanded size before descending into it.
        static constexpr unsigned displayLimit = 512;
        std::shared_ptr<const ConstantDisplayNames> constantNames;
        std::map<StaticAddress, std::string> addressNames;
        struct FunctionSpelling {
            std::string name;
            std::optional<SemanticTypeID> owner{};
            std::optional<std::vector<SemanticTypeID>> arguments{};
            std::vector<std::string> parameters{};
        };
        std::map<ConstantFunction, FunctionSpelling> constantFunctions;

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
            if (type.form == TypeForm::TraitCombination && !type.name.empty()) {
                std::vector<SemanticTypeID> members;
                for (const auto part : type.parts) {
                    const auto& nested = (*this)[part];
                    if (nested.form == TypeForm::TraitCombination && nested.name == type.name)
                        members.insert(members.end(), nested.parts.begin(), nested.parts.end());
                    else members.push_back(part);
                }
                std::ranges::sort(members);
                members.erase(std::unique(members.begin(), members.end()), members.end());
                if (members.size() == 1) return members.front();
                type.parts = std::move(members);
            }
            if (type.form == TypeForm::Mutable) {
                const auto element = type.parts.front();
                const auto& base = (*this)[element];
                if (base.form == TypeForm::Mutable || (base.form == TypeForm::Primitive && base.name == "void")) return element;
            }
            if (const auto id = graph.find(type)) return *id;
            unsigned size = 1;
            bool application = type.form == TypeForm::Nominal || type.form == TypeForm::Trait || type.form == TypeForm::Nullable;
            bool knownLength = type.form == TypeForm::Pack && !type.packPatternParameter && !type.dependentExpression;
            for (auto part : type.parts) {
                size = std::min(displayLimit + 1, size + displaySize(part));
                application |= containsApplication(part);
                if (knownLength && packExpansion(part)) knownLength = false;
            }
            if (type.form == TypeForm::Range || type.form == TypeForm::InclusiveRange) size *= 2;
            for (auto capture : type.captures) size = std::min(displayLimit + 1, size + displaySize(capture));
            if (type.function) {
                const auto display = constantFunctions.find(*type.function);
                if (display != constantFunctions.end()) {
                    const auto& function = display->second;
                    if (function.owner) size = std::min(displayLimit + 1, size + displaySize(*function.owner));
                    if (function.arguments) for (auto arg : *function.arguments)
                        size = std::min(displayLimit + 1, size + displaySize(arg));
                }
            }
            bool namedFields = false;
            if (constantNames && type.form == TypeForm::ValueArgument) {
                const auto& owner = (*this)[type.parts.front()];
                if (owner.declaration) {
                    const auto compound = constantNames->compounds.find(*owner.declaration);
                    namedFields = compound != constantNames->compounds.end() && !compound->second.positional;
                }
            }
            std::uint64_t start = 0;
            for (const auto& [end, element] : type.elements.runs) {
                const auto copies = namedFields ? static_cast<unsigned>(std::min<std::uint64_t>(displayLimit + 1, end - start)) : 1;
                size = std::min(displayLimit + 1, size + copies * displaySize(element));
                start = end;
            }
            return graph.append(std::move(type), size, application, knownLength);
        }

        inline void trialCopies(bool enable) { graph.trialCopies(enable); }
        inline std::size_t size() const { return graph.size(); }
        inline const SemanticType& operator[](SemanticTypeID id) const { return graph.at(id).type; }
        inline std::optional<SemanticTypeID> find(const SemanticType& type) const { return graph.find(type); }
        inline unsigned displaySize(SemanticTypeID id) const { return graph.at(id).display; }
        inline bool containsApplication(SemanticTypeID id) const { return graph.at(id).application; }
        inline SemanticTypeID primitive(std::string_view name) { return intern({TypeForm::Primitive, std::string(name)}); }
        inline SemanticTypeID valueArgument(SemanticTypeID type, std::uint64_t bits) {
            SemanticType argument{TypeForm::ValueArgument, {}, {type}};
            argument.bits = bits;
            return intern(std::move(argument));
        }
        inline SemanticTypeID pack(std::vector<SemanticTypeID> elements) {
            return intern({TypeForm::Pack, {}, std::move(elements)});
        }
        inline std::optional<SemanticTypeID> identityPackExpansion(SemanticTypeID id) const {
            const auto& shape = (*this)[id];
            if (shape.form == TypeForm::Pack && shape.parts.size() == 1 && shape.packPatternParameter == shape.parts.front())
                return shape.packPatternParameter;
            return {};
        }
        inline bool packExpansion(SemanticTypeID id) const {
            const auto& shape = (*this)[id];
            return shape.form == TypeForm::Pack && (shape.packPatternParameter || shape.dependentExpression);
        }
        inline std::optional<std::size_t> knownPackLength(SemanticTypeID id) const {
            const auto& entry = graph.at(id);
            if (!entry.knownPackLength) return {};
            return entry.type.parts.size();
        }
        inline SemanticTypeID wrap(TypeForm form, SemanticTypeID element, std::optional<std::uint64_t> length = {}) {
            if (element == deferred || element == error) return element;
            return intern({form, {}, {element}, {}, {}, length});
        }
        inline bool hasTypeArgument(SemanticTypeID owner, SemanticTypeID argument) const {
            const auto& shape = (*this)[owner];
            const auto contains = [&](SemanticTypeID part) { return part == argument || hasTypeArgument(part, argument); };
            return std::ranges::any_of(shape.parts, contains) || std::ranges::any_of(shape.captures, contains);
        }

        inline SemanticTypeID valueType(SemanticTypeID id) const {
            const auto& type = (*this)[id];
            return type.form == TypeForm::Mutable ? type.parts.front() : id;
        }

        template<typename Record>
        inline bool needsDestruction(SemanticTypeID id, const Record& record) const {
            id = valueType(id);
            const auto& shape = (*this)[id];
            const auto child = [&](SemanticTypeID part) { return needsDestruction(part, record); };
            switch (shape.form) {
                case TypeForm::Function: case TypeForm::Iterator: return true;
                case TypeForm::Array: return shape.length != 0 && child(shape.parts.front());
                case TypeForm::Nullable: return child(shape.parts.front());
                case TypeForm::Closure: return std::ranges::any_of(shape.captures, child);
                case TypeForm::Nominal: return record(id, child);
                default: return false;
            }
        }

        inline bool traitPointee(SemanticTypeID id) const {
            const auto& shape = (*this)[id];
            return shape.form == TypeForm::Trait || (shape.form == TypeForm::TraitCombination && shape.name == "&"
                && std::ranges::all_of(shape.parts, [&](auto part) { return (*this)[part].form == TypeForm::Trait; }));
        }

        inline SemanticTypeID pointedTrait(SemanticTypeID id) const {
            id = valueType(id);
            if ((*this)[id].form == TypeForm::Nullable) id = (*this)[id].parts.front();
            if ((*this)[id].form != TypeForm::Pointer) return deferred;
            const auto base = valueType((*this)[id].parts.front());
            return traitPointee(base) ? base : deferred;
        }

        inline bool abbreviated(SemanticTypeID id) const { return displaySize(id) > displayLimit; }

        static inline void appendSpelling(std::string& text, std::string element, std::string_view separator = ", ") {
            if (element.empty()) return;
            if (!text.empty()) text += separator;
            text += element;
        }

        inline std::string floatSpelling(std::string_view name, std::uint64_t bits, bool contextual) const {
            const bool single = name == "f32";
            const auto sign = single ? 0x80000000ull : 0x8000000000000000ull;
            const auto inf = single ? 0x7f800000ull : 0x7ff0000000000000ull;
            const auto nan = single ? 0x7fc00000ull : 0x7ff8000000000000ull;
            const auto magnitude = bits & ~sign;
            if (magnitude == inf || magnitude == nan)
                return std::string(bits & sign ? "-" : "") + std::string(name) + (magnitude == inf ? ":inf" : ":nan");
            char buffer[64];
            if (magnitude > inf) {
                const auto end = std::to_chars(std::begin(buffer), std::end(buffer), bits, 16).ptr;
                return std::string(name) + ":fromBits(0x" + std::string(buffer, end) + ")";
            }
            const auto end = single ? std::to_chars(std::begin(buffer), std::end(buffer), std::bit_cast<float>(static_cast<std::uint32_t>(bits))).ptr
                : std::to_chars(std::begin(buffer), std::end(buffer), std::bit_cast<double>(bits)).ptr;
            std::string text(buffer, end);
            if (text.find_first_of(".e") == std::string::npos) text += ".0";
            if (!contextual) text += name;
            return text;
        }

        // A source-facing label may replace a whole type or spell a nominal
        // declaration through a shorter path. The default is context-free.
        using SpellingNames = std::function<std::optional<std::string>(SemanticTypeID, std::optional<std::string_view> rendered)>;

        inline std::string functionSpelling(const SemanticType& value, const SpellingNames* names) const {
            using Builtin = ConstantFunction::Builtin;
            switch (value.function->builtin) {
                case Builtin::F32FromBits: return "f32:fromBits";
                case Builtin::F64FromBits: return "f64:fromBits";
                case Builtin::F32ToBits: return "f32:toBits";
                case Builtin::F64ToBits: return "f64:toBits";
                case Builtin::EnumTag: {
                    const auto& type = (*this)[valueType(value.parts.front())];
                    const auto& callable = type.form == TypeForm::Nullable ? (*this)[type.parts.front()] : type;
                    return spelling(callable.parts.back(), false, nullptr, names) + ":enum:tag_of";
                }
                case Builtin::None: break;
            }
            const auto it = constantFunctions.find(*value.function);
            if (it == constantFunctions.end()) return "{...}";
            const auto& meta = it->second;
            if (!value.function->lambda) {
                auto text = meta.owner ? spelling(*meta.owner, false, nullptr, names) + ":" + meta.name : meta.name;
                if (meta.arguments) {
                    std::string args;
                    for (auto arg : *meta.arguments) appendSpelling(args, spelling(arg, false, nullptr, names));
                    text += "<" + args + ">";
                }
                return text;
            }
            const auto& type = (*this)[valueType(value.parts.front())];
            const auto& callable = type.form == TypeForm::Nullable ? (*this)[type.parts.front()] : type;
            std::string params;
            for (std::size_t i = 1; i < callable.parts.size(); ++i) {
                auto parameter = spelling(callable.parts[i], false, nullptr, names);
                if (callable.transfers[i - 1]) parameter = "~" + parameter;
                if (i <= meta.parameters.size() && !meta.parameters[i - 1].empty()) parameter += " " + meta.parameters[i - 1];
                appendSpelling(params, std::move(parameter));
            }
            return "[] " + spelling(callable.parts.front(), false, nullptr, names) + " (" + params + ") {...}";
        }

        inline std::string constantSpelling(const SemanticType& value, bool contextual, const ValueSpelling* source, const SpellingNames* names) const {
            const auto id = value.parts.front();
            const auto& type = (*this)[id];
            if (value.function) return functionSpelling(value, names);
            if (value.address) {
                const auto it = addressNames.find(*value.address);
                const auto& pointer = type.form == TypeForm::Nullable ? (*this)[type.parts.front()] : type;
                const bool writable = pointer.form == TypeForm::Pointer && (*this)[pointer.parts.front()].form == TypeForm::Mutable;
                return it == addressNames.end() ? "&{...}" : "&" + it->second + (writable ? "!" : "");
            }
            if (value.bits) {
                if (type.form == TypeForm::Nullable || type.name == "void") return "void";
                const auto& name = type.name;
                if (name == "bool") return *value.bits ? "true" : "false";
                if (name.starts_with('u')) return std::to_string(*value.bits) + (contextual ? "" : name);
                if (name.starts_with('i')) {
                    const auto extended = IntegerValue{width(name), true}.extend(*value.bits);
                    return std::to_string(std::bit_cast<std::int64_t>(extended)) + (contextual ? "" : name);
                }
                if (name == "f32" || name == "f64") return floatSpelling(name, *value.bits, contextual);
            }
            if (type.name == "void") return "void";
            if (value.variant && constantNames) {
                const auto variant = constantNames->variants.find(*value.variant);
                auto text = spelling(id, false, nullptr, names) + ":" + (variant == constantNames->variants.end() ? "..." : variant->second);
                if (value.elements.size()) text += "(" + spelling(value.elements.at(0), true, nullptr, names) + ")";
                return text;
            }
            if ((type.form == TypeForm::Range || type.form == TypeForm::InclusiveRange) && value.elements.size() == 2)
                return spelling(value.elements.at(0), false, nullptr, names) + (type.form == TypeForm::Range ? ".." : "..=")
                    + spelling(value.elements.at(1), false, nullptr, names);
            const ConstantDisplayNames::Compound* compound = nullptr;
            if (type.declaration && constantNames) {
                const auto found = constantNames->compounds.find(*type.declaration);
                if (found != constantNames->compounds.end()) compound = &found->second;
            }
            const auto isVoid = [&](SemanticTypeID element) { return (*this)[(*this)[element].parts.front()].name == "void"; };
            const bool positional = type.form == TypeForm::Array || type.form == TypeForm::Slice || (compound && compound->positional &&
                !std::ranges::any_of(value.elements.runs, [&](const auto& run) { return isVoid(run.second); }));
            if (source && !source->literal.empty() && source->literal.size() <= displayLimit && type.form == TypeForm::Array) return source->literal;
            std::string elements;
            std::uint64_t start = 0;
            for (const auto& [end, element] : value.elements.runs) {
                if (positional) {
                    auto text = spelling(element, true, nullptr, names);
                    if (end - start > 1) text += "; " + std::to_string(end - start);
                    appendSpelling(elements, std::move(text));
                }
                else if (compound && !isVoid(element)) {
                    for (auto i = start; i < end && i < compound->fields.size(); ++i)
                        appendSpelling(elements, compound->fields[i] + " = " + spelling(element, true, nullptr, names));
                }
                start = end;
            }
            return spelling(id, false, nullptr, names) + (positional ? " [" : " {") + elements + (positional ? "]" : "}");
        }

        inline std::string spelling(SemanticTypeID id, bool contextual = false, const ValueSpelling* source = nullptr,
                                   const SpellingNames* names = nullptr) const {
            auto text = structuralSpelling(id, contextual, source, names);
            if (names && !abbreviated(id)) if (auto alias = (*names)(id, text)) return std::move(*alias);
            return text;
        }

        inline std::string structuralSpelling(SemanticTypeID id, bool contextual, const ValueSpelling* source, const SpellingNames* names) const {
            const auto& type = (*this)[id];
            if (abbreviated(id)) return type.name.empty() ? "..." : type.name + "<...>";
            const auto nested = [&](SemanticTypeID part) { return spelling(part, false, nullptr, names); };
            if (type.form == TypeForm::Nominal || type.form == TypeForm::Trait) {
                auto name = names ? (*names)(id, std::nullopt).value_or(type.name) : type.name;
                if (type.parts.empty()) return name;
                std::string arguments;
                for (auto part : type.parts) appendSpelling(arguments, nested(part));
                return name + "<" + arguments + ">";
            }
            if (type.form == TypeForm::TraitCombination) {
                if (type.parts.size() == 1) return nested(type.parts.front());
                std::string text = "(" + nested(type.parts.front());
                for (const auto part : type.parts | std::views::drop(1)) text += " " + type.name + " " + nested(part);
                return text + ")";
            }
            if (type.form == TypeForm::Pack) {
                if (type.dependentExpression) return type.name;
                std::string text;
                for (std::size_t i = 0; i < type.parts.size(); ++i)
                    appendSpelling(text, spelling(type.parts[i], contextual,
                        source && i < source->elements.size() ? &source->elements[i] : nullptr, names));
                return text;
            }
            if (type.form == TypeForm::DependentType && type.dependentExpression->reflectionSpace) {
                return nested(type.parts.front()) + ":" + std::string(reflectionSpaceName(*type.dependentExpression->reflectionSpace))
                    + ":" + type.name;
            }
            if (!type.name.empty()) return type.name;
            if (type.form == TypeForm::ValueExpression) return "<dependent>";
            if (type.form == TypeForm::ValueArgument) return constantSpelling(type, contextual, source, names);
            const auto grouped = [&](SemanticTypeID part) {
                const auto form = (*this)[part].form;
                if (names && (form == TypeForm::Iterator || form == TypeForm::Range || form == TypeForm::InclusiveRange)) {
                    auto text = structuralSpelling(part, false, nullptr, names);
                    if (auto alias = (*names)(part, text)) return std::move(*alias);
                    return "(" + text + ")";
                }
                auto text = nested(part);
                return form == TypeForm::Iterator || form == TypeForm::Range || form == TypeForm::InclusiveRange ? "(" + text + ")" : text;
            };
            if (type.form == TypeForm::DependentType) return grouped(type.parts.front()) + ":type:ElementType";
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
                    if (type.lengthParameter) return base + "[" + nested(*type.lengthParameter) + "]";
                    return base + (type.dependentExpression ? "[<dependent>]" : "[auto]");
                }
                default: break;
            }
            std::string result;
            if (type.form == TypeForm::Closure) {
                result = "[";
                for (std::size_t i = 0; i < type.captures.size(); ++i) {
                    if (i) result += ", ";
                    result += nested(type.captures[i]);
                }
                result += "]";
            }
            result += base + "(";
            for (std::size_t i = 1; i < type.parts.size(); ++i) {
                if (i > 1) result += ", ";
                if (type.transfers[i - 1]) result += "~";
                result += nested(type.parts[i]);
            }
            return result + ")";
        }

        static inline unsigned width(std::string_view name) {
            // The supported compilation targets have 64-bit addresses.
            if (name == "usize" || name == "isize") return 64;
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
            return shape.form == TypeForm::Array && ((!shape.length && !shape.lengthParameter && !shape.dependentExpression) || inferredArray(shape.parts.front()));
        }

        inline bool matchesArray(SemanticTypeID expected, SemanticTypeID actual) const {
            if (expected == actual) return true;
            const auto& to = (*this)[expected];
            const auto& from = (*this)[actual];
            return to.form == TypeForm::Array
                && from.form == TypeForm::Array
                && (!to.length || to.length == from.length)
                && (!to.lengthParameter || to.lengthParameter == from.lengthParameter)
                && (!to.dependentExpression || to.dependentExpression == from.dependentExpression)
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
                && a.dependentExpression == b.dependentExpression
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
            if ((*this)[actual].form == TypeForm::TraitImplementation && (*this)[expected].name == "bool") return true;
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

    struct FailureForwarding {
        DeclarationRef variant;
        SemanticTypeID payload;
        std::vector<ImplicitConversion> conversions;
    };

    struct TypedPattern {
        PatternID pattern;
        std::size_t arm;
        std::optional<DeclarationRef> variant{};
        std::optional<SourceRange> binding{};
        SemanticTypeID payload{};
    };

    struct SelectedMatch {
        std::size_t arm;
        std::optional<PatternID> pattern{};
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
        bool iterationView = false;
        std::vector<ImplicitConversion> itemConversions{};
        bool reachable = false;
    };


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

    struct TypedInitializer {
        InitializerItem item;
        ExpansionPath path;
        std::size_t firstField = 0;
        std::uint64_t count = 0;
    };

    struct EqualityOperator {
        DeclarationRef target;
        std::optional<std::size_t> instance;
        inline bool operator==(const EqualityOperator&) const = default;
    };
    using ElementEquality = std::map<SemanticTypeID, EqualityOperator>;

    struct TypedExpression {
        SemanticTypeID type{};
        SemanticTypeID expected{};
        std::optional<std::uint64_t> constantBits{};
        std::optional<std::size_t> instance{};
        std::optional<std::uint64_t> stringSliceLength{};
        std::optional<ExprID> selectedBranch{};
        std::optional<SelectedMatch> selectedMatch{};
        bool evaluatesConsumingMatch = false;
        ValueCategory category = ValueCategory::Unknown;
        std::vector<ImplicitConversion> conversions{};
        std::optional<DeclarationRef> target{};
        std::string_view receiver{};
        std::string_view builtin{};
        std::optional<DeclarationRef> condition{};
        std::optional<std::size_t> conditionInstance{};
        std::optional<SemanticTypeID> unwrapBindingPayload{};
        std::optional<DeclarationRef> equalityOperator{};
        ElementEquality elementEquality{};
        bool comparisonReversed = false;
        bool equalityReversed = false;
        std::optional<DeclarationRef> iterationOperator{};
        std::optional<std::size_t> iterationInstance{};
        std::vector<DeclarationRef> failures{};
        std::vector<FailureForwarding> forwardedFailures{};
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
        std::optional<std::size_t> dispatchComponent{};
        std::optional<SemanticTypeID> trait{};
        std::optional<SemanticTypeID> traitOwner{};
        std::optional<SemanticTypeID> pathOwner{};
        std::optional<DeclarationRef> traitDeclaration{};
        std::optional<std::size_t> equalityInstance{};
        std::vector<std::pair<std::size_t, SemanticTypeID>> traitDefaults{};
        std::optional<DeclarationRef> sliceEndOperator{};
        std::optional<std::size_t> sliceEndInstance{};
        std::optional<SemanticTypeID> sliceEndTrait{};
        SemanticTypeID rangeType{};
        std::optional<std::vector<TypedArgument>> arguments{};
        std::vector<std::size_t> parameterSlots{};
        std::vector<bool> mutableVoidParameters{};
        std::map<std::size_t, ExprID> runtimeDefaults{};
        std::optional<std::vector<TypedInitializer>> initializers{};
        std::optional<std::size_t> packElement{};
        std::vector<ExpansionPath> foldPatterns{};
        bool unevaluatedConstant = false;
        std::optional<SemanticTypeID> definitionType{};
        // A parametric constant is evaluated in an instance, but it isn't a
        // runtime call. Keep its substitutions out of the call target and dump.
        std::optional<std::size_t> constantInstance{};
        std::vector<std::pair<std::size_t, TypedShorthand>> shorthands{};
        std::optional<ComparisonConversion> equalityConversion{};
        std::vector<ValueSpelling> comptimeSpelling{};
        std::vector<SemanticTypeID> symbolicArguments{};
        bool instanceSelectedBranch = false;
        bool provisionalIndex = false;
        bool explainedError = false;
        std::optional<IndexExpr> recoveredIndex{};
        bool writableVoidPointee = false;
        std::optional<SemanticTypeID> iterationTrait{};
        std::optional<SemanticTypeID> comparisonTrait{};
        std::optional<SemanticTypeID> equalityTrait{};

        inline void markMutableVoidParameter(std::size_t slot) {
            if (mutableVoidParameters.size() <= slot) mutableVoidParameters.resize(slot + 1);
            mutableVoidParameters[slot] = true;
        }

        inline bool mutableVoidParameter(std::size_t slot) const {
            return slot < mutableVoidParameters.size() && mutableVoidParameters[slot];
        }
    };

    struct TypedBinding {
        Symbol name;
        SourceRange site;
        SemanticTypeID type;
        bool writable = false;
    };

    struct TypeAliasPattern {
        SemanticTypeID target;
        std::vector<SemanticTypeID> parameters;
    };

    // Ordinary copies own a complete array. A synchronous checking trial
    // borrows its parent's read-only array and allocates only changed slots.
    class FileExpressions {
        std::vector<TypedExpression> values;
        std::map<std::size_t, TypedExpression> changes;
        const FileExpressions* parent = nullptr;
        bool lendToTrial = false;

    public:
        FileExpressions() = default;
        inline FileExpressions(const FileExpressions& other) {
            if (other.lendToTrial) {
                parent = other.parent && other.changes.empty() ? other.parent : &other;
            } else if (!other.parent) {
                values = other.values;
            } else {
                values.reserve(other.size());
                for (std::size_t i = 0; i != other.size(); ++i) values.push_back(other[i]);
            }
        }
        FileExpressions(FileExpressions&&) = default;
        FileExpressions& operator=(FileExpressions&&) = default;
        inline FileExpressions& operator=(const FileExpressions& other) {
            if (this != &other) *this = FileExpressions(other);
            return *this;
        }

        inline void trialCopies(bool enable) { lendToTrial = enable; }
        inline std::size_t size() const {
            const auto* base = this;
            while (base->parent) base = base->parent;
            return base->values.size();
        }
        inline bool empty() const { return size() == 0; }
        inline void resize(std::size_t count) {
            if (parent) {
                if (size() == count) return;
                std::vector<TypedExpression> own;
                own.reserve(count);
                const auto retained = std::min(count, size());
                for (std::size_t i = 0; i != retained; ++i) own.push_back((*this)[i]);
                values = std::move(own);
                changes.clear();
                parent = nullptr;
            }
            values.resize(count);
        }
        inline const TypedExpression& operator[](std::size_t id) const {
            auto* file = this;
            while (file->parent) {
                if (const auto found = file->changes.find(id); found != file->changes.end()) return found->second;
                file = file->parent;
            }
            return file->values[id];
        }
        inline TypedExpression& edit(std::size_t id) {
            if (!parent) return values[id];
            const auto at = changes.lower_bound(id);
            if (at != changes.end() && at->first == id) return at->second;
            return changes.emplace_hint(at, id, (*parent)[id])->second;
        }
    };

    struct FileTypes {
        FileExpressions expressions;
        std::map<std::size_t, TypedStatement> statements;
        std::vector<TypedBinding> declarations;
        std::map<std::size_t, std::set<std::pair<SemanticTypeID, std::optional<std::size_t>>>> aliasApplications{};
        // The same literal syntax can denote a value or a compile-time type argument.
        std::set<std::size_t> typeLiterals{};
        std::set<std::size_t> emptyExpansions{};
        std::set<SourceRange> incompleteChecks{};
        std::map<std::size_t, TypeAliasPattern> typeAliasPatterns{};
    };

    struct TypedExpansion {
        std::map<std::size_t, TypedExpression> expressions;
        std::map<std::size_t, TypedStatement> statements;
        std::vector<TypedBinding> declarations;
        std::map<std::size_t, SemanticTypeID> comptimeTypes{};
        std::map<std::pair<std::size_t, std::size_t>, bool> checkedBranches{};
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
        std::vector<SourceRange> instantiationPath{};
        std::size_t omittedInstantiations = 0;
        std::map<ExpansionPath, TypedExpansion> expansions{};
        std::vector<std::size_t> parameterSlots{};
        std::vector<ValueSpelling> callSpelling{};
        std::optional<DeclarationRef> traitRequirement{};
        std::vector<std::size_t> traitParameterSlots{};
        std::map<std::size_t, SemanticTypeID> parameterDefaults{};
        std::set<std::size_t> emptyExpansions{};
        bool incompleteChecks = false;
        std::map<std::size_t, TypeAliasPattern> typeAliasPatterns{};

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
                std::string supplied;
                for (auto i = offset; i < arguments.size(); ++i) {
                    const auto* source = i < callSpelling.size() ? &callSpelling[i] : nullptr;
                    TypeTable::appendSpelling(supplied, table.spelling(arguments[i], false, source));
                }
                specialization += "<" + supplied + ">";
            }
            return (fn || op ? "In " : "In the destructor of ") + diagnosticCode(specialization) + ".";
        }

        inline void annotate(Diagnostic& diagnostic, const std::string& context) const {
            if (diagnostic.context.empty()) diagnostic.context = context;
            if (instantiationPath.empty()) {
                if (callSite && *callSite != diagnostic.range) {
                    diagnostic.related.push_back({*callSite, "Instantiated here"});
                    diagnostic.outerInstantiation = callSite;
                }
                return;
            }
            for (std::size_t i = 0; i < instantiationPath.size(); ++i) {
                const auto at = instantiationPath[i];
                if (i == 4 && omittedInstantiations) {
                    diagnostic.related.push_back({at, std::to_string(omittedInstantiations) + " intermediate instantiation(s) omitted"});
                }
                if (at != diagnostic.range) diagnostic.related.push_back({at, "Instantiated here"});
            }
            diagnostic.outerInstantiation = instantiationPath.back();
        }

        inline void annotate(std::vector<Diagnostic>& diagnostics, std::size_t first, const AST& tree, const TypeTable& table, const Interner& interner) const {
            if (first == diagnostics.size()) return;
            const auto context = diagnosticContext(tree, table, interner);
            if (context.empty() && instantiationPath.empty()) return;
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

    // In a symbolic check, NonImplicit groups explicit and disabled.
    // Dependent leaves implicit duplication possible as well.
    enum struct DupMode { Explicit, Implicit, Disabled, NonImplicit, Dependent };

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
        std::set<std::pair<std::size_t, std::size_t>> independentDiscarded;
        mutable std::optional<SourceRangeIndex> discardedRanges;

    public:
        inline void mark(SourceRange at, bool taken, bool independent = true) {
            auto [it, inserted] = checked.try_emplace({at.begin, at.end}, taken);
            if ((inserted && !taken) || (taken && !it->second)) discardedRanges.reset();
            it->second |= taken;
            if (!taken && independent) independentDiscarded.emplace(at.begin, at.end);
        }

        inline bool discardedInSource(SourceRange at) const {
            return independentDiscarded.contains({at.begin, at.end}) && !selected(at);
        }

        inline bool discarded(SourceRange at) const {
            if (!discardedRanges) {
                discardedRanges.emplace();
                for (const auto& [range, taken] : checked)
                    if (!taken) discardedRanges->append(range.first, range.second);
            }
            return discardedRanges->contains(at);
        }

        inline bool selected(SourceRange at) const {
            const auto found = checked.find({at.begin, at.end});
            return found != checked.end() && found->second;
        }
    };

    struct TraitTarget {
        DeclarationRef declaration;
        std::size_t instance;
    };

    struct DispatchTable {
        std::vector<std::string> fields;
        std::vector<TraitTarget> methods;
        std::vector<SemanticTypeID> components{};
    };

    struct ReflectionSelection {
        HandleKind kind;
        std::size_t ordinal;
        std::optional<DeclarationRef> member{};
        SemanticTypeID memberType{};
        std::optional<Symbol> name{};
        std::optional<SemanticTypeID> argument{};
        bool voidContract = false;
        std::optional<SourceRange> binding{};
        std::optional<SourceRange> origin{};

        inline bool operator==(const ReflectionSelection&) const = default;
    };

    struct ReflectionFact {
        std::optional<ReflectionSpace> space{};
        std::string_view item{};
        ReflectionKind kind = ReflectionKind::Value;
        SemanticTypeID owner{};
        SemanticTypeID type{};
        std::optional<SemanticTypeID> value{};
        std::optional<std::size_t> length{};
        std::optional<ReflectionSelection> selection{};

        inline bool operator==(const ReflectionFact&) const = default;
    };

    struct ProgramTypes {
        std::vector<std::pair<DeclarationRef, DeclarationRef>> cursorMethods;
        std::vector<DeclarationRef> cursorNominalMethods;
        bool cursorPack = false;
        std::optional<HandleKind> cursorHandle;
        struct RequiredMethod {
            DeclarationRef declaration;
            SemanticTypeID signature;
            std::vector<SemanticTypeID> parameters;
            inline bool operator==(const RequiredMethod&) const = default;
        };
        struct RequiredMethods {
            DeclarationRef implementation;
            std::vector<RequiredMethod> methods;
            bool consistent = true;
        };
        std::map<SourceRange, RequiredMethods> requiredMethods;
        struct RuntimeDefault {
            const Parameter* parameter;
            ExprID callee;
            std::size_t slot;
            ExpansionPath expansion;
            bool severalSelections = false;
            inline bool operator==(const RuntimeDefault&) const = default;
        };
        struct ComptimeDefault {
            const ComptimeParameter* parameter;
            SemanticTypeID value;
            bool differentValues = false;
            inline bool operator==(const ComptimeDefault&) const = default;
        };
        struct FieldsDefault {
            std::vector<DeclarationRef> fields;
            SemanticTypeID owner;
            inline bool operator==(const FieldsDefault&) const = default;
        };
        using DefaultSelection = std::variant<RuntimeDefault, ComptimeDefault, FieldsDefault>;
        // A source occurrence can be checked in several instances or pack expansions.
        using DefaultSelections = std::map<std::optional<std::size_t>, std::optional<DefaultSelection>>;
        std::map<FileID, std::map<NodeID, DefaultSelections>> defaultPlaceholders;
        std::map<FileID, std::map<SourceRange, std::vector<ReflectionFact>>> reflections;
        bool stopped = false;
        std::map<std::pair<SemanticTypeID, SemanticTypeID>, DispatchTable> dispatchTables;
        std::map<std::size_t, std::vector<std::optional<TraitTarget>>> forwarding;
        struct PointerForwarding {
            std::size_t slot;
            SemanticTypeID dispatchSignature;
        };
        std::map<std::size_t, PointerForwarding> pointerForwarding;
        std::map<FileID, FileBranches> checkedBranches;
        std::map<FileID, std::vector<SourceRange>> configurationUnreachable;
        inline bool discarded(SourceRange at) const {
            const auto file = checkedBranches.find(at.file);
            return file != checkedBranches.end() && file->second.discarded(at);
        }

        inline bool selected(SourceRange at) const {
            const auto file = checkedBranches.find(at.file);
            return file != checkedBranches.end() && file->second.selected(at);
        }
        std::map<ConstantTarget, SemanticTypeID> globalConstants;
        std::set<SemanticTypeID> cClosures;
        std::map<Symbol, DeclarationRef, SymbolOrder> cExports;
        std::map<std::pair<FileID, std::size_t>, SemanticTypeID> operatorSignatures;
        std::map<std::tuple<FileID, std::size_t, SemanticTypeID>, std::size_t> operatorInstances;
        std::map<std::tuple<SemanticTypeID, FileID, std::size_t, std::size_t, std::optional<std::size_t>>, SemanticTypeID> fieldTypes;
        std::map<SemanticTypeID, std::vector<DeclarationRef>> expandedFields;
        std::map<SourceRange, std::set<SemanticTypeID>> layoutTypes;
        std::map<std::pair<FileID, ExpansionPath>, TypedExpansion> fileExpansions;

        inline const std::vector<DeclarationRef>& fieldsOf(SemanticTypeID owner, const std::vector<DeclarationRef>& fields) const {
            const auto found = expandedFields.find(table.valueType(owner));
            return found == expandedFields.end() ? fields : found->second;
        }
        std::map<std::tuple<SemanticTypeID, FileID, std::size_t>, std::size_t> fieldDefaultInstances;
        std::map<std::tuple<SemanticTypeID, FileID, std::size_t>, SemanticTypeID> fieldDefaultValues;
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
            return files.at(at.file).expressions.edit(id.index);
        }

        inline const TypedExpression& readExpression(SourceRange at, ExprID id, FunctionInstance* instance) {
            // Preserve the sparse instance's slot creation semantics.
            if (instance && instance->contains(at)) return instance->expressions[id.index];
            return files.at(at.file).expressions[id.index];
        }

        inline void trialCopies(bool enable) {
            table.trialCopies(enable);
            for (auto& [file, data] : files) data.expressions.trialCopies(enable);
        }
    };
    struct GenericDefinitions {
        struct OwnershipScope {
            std::size_t before;
            std::vector<SourceRange> pending;
            std::map<SourceRange, std::size_t> uses;
        };
        ProgramTypes types;
        std::vector<std::size_t> bodies;
        std::vector<std::size_t> ownershipBodies;
        std::map<std::size_t, OwnershipScope> ownershipScopes;
        std::map<SourceRange, SemanticTypeID> ownedPackElements;
        bool ownershipOnly = false;
    };
} // namespace AOO::Frontend