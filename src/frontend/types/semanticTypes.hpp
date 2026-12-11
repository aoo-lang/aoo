#pragma once

#include <compare>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "resolve/modules.hpp"

namespace AOO {
    struct SemanticTypeID {
        std::size_t index = 0;
        inline std::strong_ordering operator<=>(const SemanticTypeID&) const = default;
    };

    enum struct TypeForm {
        Deferred, Error, Auto, Literal, Primitive, Nominal, Parameter, Mutable, Pointer, Nullable, Slice, Array, Range, InclusiveRange, Iterator, Function, Closure, TraitImplementation
    };

    struct SemanticType {
        TypeForm form;
        std::string name{};
        std::vector<SemanticTypeID> parts{};
        std::vector<bool> transfers{};
        std::optional<std::pair<FileID, std::size_t>> declaration{};
        std::optional<std::uint64_t> length{};
        std::vector<SemanticTypeID> captures{};
        inline std::strong_ordering operator<=>(const SemanticType&) const = default;
    };

    struct TypeTable {
        static inline constexpr SemanticTypeID deferred{0}, error{1}, inferred{2};
        std::deque<SemanticType> entries;
        std::map<SemanticType, SemanticTypeID> ids;

        inline TypeTable() {
            intern({TypeForm::Deferred, "deferred"});
            intern({TypeForm::Error, "error"});
            intern({TypeForm::Auto, "auto"});
        }

        inline SemanticTypeID intern(SemanticType type) {
            if (type.form == TypeForm::Mutable) {
                const auto element = type.parts.front();
                const auto& base = (*this)[element];
                if (base.form == TypeForm::Mutable || (base.form == TypeForm::Primitive && base.name == "void")) return element;
            }
            const auto [where, added] = ids.try_emplace(type, entries.size());
            if (added) entries.push_back(std::move(type));
            return where->second;
        }

        inline const SemanticType& operator[](SemanticTypeID id) const { return entries[id.index]; }
        inline SemanticTypeID primitive(std::string_view name) { return intern({TypeForm::Primitive, std::string(name)}); }
        inline SemanticTypeID wrap(TypeForm form, SemanticTypeID element, std::optional<std::uint64_t> length = {}) {
            if (element == deferred || element == error) return element;
            return intern({form, {}, {element}, {}, {}, length});
        }
        inline SemanticTypeID valueType(SemanticTypeID id) const {
            const auto& type = (*this)[id];
            return type.form == TypeForm::Mutable ? type.parts.front() : id;
        }

        inline std::string spelling(SemanticTypeID id) const {
            const auto& type = (*this)[id];
            if (type.form == TypeForm::Nominal && !type.parts.empty()) {
                auto result = type.name + "<";
                for (std::size_t i = 0; i < type.parts.size(); ++i) {
                    if (i) result += ", ";
                    result += spelling(type.parts[i]);
                }
                return result + ">";
            }
            if (!type.name.empty()) return type.name;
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
                case TypeForm::Array: return base + "[" + (type.length ? std::to_string(*type.length) : "auto") + "]";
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

        inline bool inferredArray(SemanticTypeID id) const {
            const auto& shape = (*this)[valueType(id)];
            return shape.form == TypeForm::Array && (!shape.length || inferredArray(shape.parts.front()));
        }

        inline bool matchesArray(SemanticTypeID expected, SemanticTypeID actual) const {
            if (expected == actual) return true;
            const auto& to = (*this)[expected];
            const auto& from = (*this)[actual];
            return to.form == TypeForm::Array && from.form == TypeForm::Array && (!to.length || to.length == from.length)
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
            return a.form == b.form && (a.form == TypeForm::Array || a.form == TypeForm::Pointer || a.form == TypeForm::Slice)
                && a.length == b.length && sameShape(a.parts.front(), b.parts.front());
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
            if (expected == actual || expected == deferred || expected == inferred || actual == deferred
                || expected == error || actual == error) return true;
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
    };

    struct TypedExpression {
        SemanticTypeID type{};
        SemanticTypeID expected{};
        std::optional<std::uint64_t> constantBits{};
        std::optional<std::size_t> instance{};
        std::optional<std::uint64_t> stringSliceLength{};
        ValueCategory category = ValueCategory::Unknown;
        std::vector<ImplicitConversion> conversions{};
        std::optional<DeclarationRef> target{};
        std::string_view receiver{};
        std::string_view builtin{};
        std::optional<DeclarationRef> condition{};
        std::optional<DeclarationRef> equalityOperator{};
        std::optional<DeclarationRef> iterationOperator{};
        std::vector<DeclarationRef> failures{};
        std::vector<TypedPattern> patterns{};
        std::optional<ControlTarget> exit{};
        std::vector<std::size_t> argumentSlots{};
        bool numericLiteral = false;
        std::optional<std::vector<std::uint32_t>> stringUnits{};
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

    struct ProgramTypes {
        std::map<std::pair<FileID, std::size_t>, SemanticTypeID> operatorSignatures;
        std::map<std::tuple<FileID, std::size_t, SemanticTypeID>, std::size_t> operatorInstances;
        std::map<std::tuple<SemanticTypeID, FileID, std::size_t, std::size_t>, SemanticTypeID> fieldTypes;
        std::map<SemanticTypeID, DupMode> duplication;
        std::map<SemanticTypeID, std::size_t> destructorInstances;
        TypeTable table;
        std::map<FileID, FileTypes> files;
        std::map<SemanticTypeID, TypedEnum> enums;
        std::deque<FunctionInstance> instances;
        std::vector<Diagnostic> diagnostics;

        inline TypedExpression& expression(SourceRange at, ExprID id, FunctionInstance* instance) {
            if (instance && instance->contains(at)) return instance->expressions[id.index];
            return files.at(at.file).expressions[id.index];
        }
    };
} // namespace AOO