#pragma once

#include "Common.hpp"

namespace AOO::Frontend {
    struct NamedType {
        static inline constexpr std::string_view kind = "NamedType";
        std::optional<SpelledName> name;
        bool cRoot;
        std::optional<ComptimeArgumentList> arguments;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("name", name);
            visit("cRoot", cRoot);
            visit("arguments", arguments);
        }
    };

    struct BuiltinType {
        static inline constexpr std::string_view kind = "BuiltinType";
        Symbol spelling;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("spelling", spelling);
        }
    };

    struct GroupType {
        static inline constexpr std::string_view kind = "GroupType";
        TypeID type;
        bool trait;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("type", type);
            visit("trait", trait);
        }
    };

    struct QualifierType {
        static inline constexpr std::string_view kind = "QualifierType";
        TypeOrExpr type;
        Symbol qualifier;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("type", type);
            visit("qualifier", qualifier);
        }
    };

    struct ArrayType {
        static inline constexpr std::string_view kind = "ArrayType";
        TypeOrExpr element;
        std::optional<ExprID> length;
        bool inferLength;
        std::optional<ComptimeParameter> lengthParameter{};

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("element", element);
            visit("length", length);
            visit("inferLength", inferLength);
            if (lengthParameter) visit("lengthParameter", *lengthParameter);
        }
    };

    struct ImplementationParameterType {
        static inline constexpr std::string_view kind = "ImplementationParameterType";
        ComptimeParameter parameter;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("parameter", parameter);
        }
    };

    struct SliceType {
        static inline constexpr std::string_view kind = "SliceType";
        TypeOrExpr element;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("element", element);
        }
    };

    struct FunctionType {
        static inline constexpr std::string_view kind = "FunctionType";
        TypeID result;
        Parameters parameters;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("result", result);
            visit("parameters", parameters);
        }
    };

    struct ClosureType {
        static inline constexpr std::string_view kind = "ClosureType";
        std::vector<TypeID> captures;
        TypeID result;
        Parameters parameters;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("captures", captures);
            visit("result", result);
            visit("parameters", parameters);
        }
    };

    struct PathType {
        static inline constexpr std::string_view kind = "PathType";
        TypeOrExpr base;
        PathSegment segment;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("base", base);
            visit("segment", segment);
        }
    };

    struct TypeOf {
        static inline constexpr std::string_view kind = "TypeOf";
        ExprID expression;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("expression", expression);
        }
    };

    struct IteratorType {
        static inline constexpr std::string_view kind = "IteratorType";
        TypeOrExpr yielded;
        TypeID returned;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("yielded", yielded);
            visit("returned", returned);
        }
    };

    struct RangeType {
        static inline constexpr std::string_view kind = "RangeType";
        TypeID first;
        bool inclusive;
        TypeID last;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("first", first);
            visit("inclusive", inclusive);
            visit("last", last);
        }
    };

    struct TraitCombinationType {
        static inline constexpr std::string_view kind = "TraitCombinationType";
        TypeID left;
        Symbol operation;
        TypeID right;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("left", left);
            visit("operation", operation);
            visit("right", right);
        }
    };

    struct TraitFoldType {
        static inline constexpr std::string_view kind = "TraitFoldType";
        TypeID operand;
        Symbol operation;
        std::optional<ASTOrigin> operationAt;
        std::optional<SpelledName> label;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("operand", operand);
            visit("operation", operation);
            visit("operationAt", operationAt);
            visit("label", label);
        }
    };
} // namespace AOO::Frontend