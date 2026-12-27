#pragma once

#include "Components.hpp"

namespace AOO::Frontend {
    struct NameExpr {
        static inline constexpr std::string_view kind = "NameExpr";
        std::optional<SpelledName> name;
        bool compiler;
        bool cRoot;
        std::optional<ComptimeArgumentList> arguments;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("name", name);
            visit("compiler", compiler);
            visit("cRoot", cRoot);
            visit("arguments", arguments);
        }
    };

    struct LiteralExpr {
        static inline constexpr std::string_view kind = "LiteralExpr";
        TokenKind tokenKind;
        Symbol spelling;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("tokenKind", tokenKind);
            visit("spelling", spelling);
        }
    };

    struct GroupExpr {
        static inline constexpr std::string_view kind = "GroupExpr";
        ExprID expression;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("expression", expression);
        }
    };

    struct BinaryExpr {
        static inline constexpr std::string_view kind = "BinaryExpr";
        ExprID left;
        Symbol operation;
        ExprID right;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("left", left);
            visit("operation", operation);
            visit("right", right);
        }
    };

    struct PrefixExpr {
        static inline constexpr std::string_view kind = "PrefixExpr";
        Symbol operation;
        ExprID operand;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("operation", operation);
            visit("operand", operand);
        }
    };

    struct PostfixExpr {
        static inline constexpr std::string_view kind = "PostfixExpr";
        ExprID operand;
        Symbol operation;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("operand", operand);
            visit("operation", operation);
        }
    };

    struct AssignmentExpr {
        static inline constexpr std::string_view kind = "AssignmentExpr";
        ExprID left;
        Symbol operation;
        ExprID right;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("left", left);
            visit("operation", operation);
            visit("right", right);
        }
    };

    struct ComparisonExpr {
        static inline constexpr std::string_view kind = "ComparisonExpr";
        TypeOrExpr left;
        Symbol operation;
        TypeOrExpr right;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("left", left);
            visit("operation", operation);
            visit("right", right);
        }
    };

    struct TraitQueryExpr {
        static inline constexpr std::string_view kind = "TraitQueryExpr";
        TypeOrExpr trait;
        TypeOrExpr subject;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("trait", trait);
            visit("subject", subject);
        }
    };

    struct RangeExpr {
        static inline constexpr std::string_view kind = "RangeExpr";
        std::optional<ExprID> first;
        bool inclusive;
        std::optional<ExprID> last;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("first", first);
            visit("inclusive", inclusive);
            visit("last", last);
        }
    };

    struct IterationExpr {
        static inline constexpr std::string_view kind = "IterationExpr";
        ExprID operand;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("operand", operand);
        }
    };

    struct ConversionExpr {
        static inline constexpr std::string_view kind = "ConversionExpr";
        ExprID operand;
        TypeID target;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("operand", operand);
            visit("target", target);
        }
    };

    struct CallExpr {
        static inline constexpr std::string_view kind = "CallExpr";
        ExprID callee;
        Arguments arguments;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("callee", callee);
            visit("arguments", arguments);
        }
    };

    struct IndexExpr {
        static inline constexpr std::string_view kind = "IndexExpr";
        ExprID operand;
        ExprID index;
        bool slice;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("operand", operand);
            visit("index", index);
            visit("slice", slice);
        }
    };

    struct MemberExpr {
        static inline constexpr std::string_view kind = "MemberExpr";
        ExprID operand;
        bool dereference;
        PathSegment member;
        std::optional<ExprID> handle;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("operand", operand);
            visit("dereference", dereference);
            visit("member", member);
            visit("handle", handle);
        }
    };

    struct PathExpr {
        static inline constexpr std::string_view kind = "PathExpr";
        TypeOrExpr base;
        PathSegment segment;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("base", base);
            visit("segment", segment);
        }
    };

    struct ConstructionExpr {
        static inline constexpr std::string_view kind = "ConstructionExpr";
        TypeOrExpr constructor;
        ExprID initializer;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("constructor", constructor);
            visit("initializer", initializer);
        }
    };

    struct InitializerExpr {
        static inline constexpr std::string_view kind = "InitializerExpr";
        bool named;
        std::optional<Hole> hole;
        std::vector<InitializerItem> items;
        std::optional<SpelledName> directDeclarator{};

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("named", named);
            visit("hole", hole);
            visit("items", items);
        }
    };

    struct FormatExpr {
        static inline constexpr std::string_view kind = "FormatExpr";
        Symbol opening;
        std::vector<std::variant<FormatText, Interpolation>> pieces;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("opening", opening);
            visit("pieces", pieces);
        }
    };

    struct LambdaExpr {
        static inline constexpr std::string_view kind = "LambdaExpr";
        CaptureList captures;
        TypeID result;
        Parameters parameters;
        BodySyntax body;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("captures", captures);
            visit("result", result);
            visit("parameters", parameters);
            visit("body", body);
        }
    };

    struct IfExpr {
        static inline constexpr std::string_view kind = "IfExpr";
        std::optional<SpelledName> label;
        bool parenthesized;
        ConditionHead head;
        BodySyntax thenBranch;
        BodySyntax otherwise;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("label", label);
            visit("parenthesized", parenthesized);
            visit("head", head);
            visit("thenBranch", thenBranch);
            visit("otherwise", otherwise);
        }
    };

    struct MatchExpr {
        static inline constexpr std::string_view kind = "MatchExpr";
        std::optional<SpelledName> label;
        ExprID scrutinee;
        MatchBody body;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("label", label);
            visit("scrutinee", scrutinee);
            visit("body", body);
        }
    };

    struct UnwrapExpr {
        static inline constexpr std::string_view kind = "UnwrapExpr";
        ExprID operand;
        UnwrapHandler handler;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("operand", operand);
            visit("handler", handler);
        }
    };

    struct TypeOperandExpr {
        static inline constexpr std::string_view kind = "TypeOperandExpr";
        TypeID type;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("type", type);
        }
    };

    struct FoldExpr {
        static inline constexpr std::string_view kind = "FoldExpr";
        TypeOrExpr operand;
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