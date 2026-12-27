#pragma once

#include "Components.hpp"

namespace AOO::Frontend {
    struct BlockStmt {
        static inline constexpr std::string_view kind = "BlockStmt";
        std::vector<StmtID> statements;
        std::optional<Hole> hole;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("statements", statements);
            visit("hole", hole);
        }
    };

    struct ExpressionBodyStmt {
        static inline constexpr std::string_view kind = "ExpressionBodyStmt";
        ExprID expression;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("expression", expression);
        }
    };

    struct ExpressionStmt {
        static inline constexpr std::string_view kind = "ExpressionStmt";
        ExprID expression;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("expression", expression);
        }
    };

    struct ExpansionStmt {
        static inline constexpr std::string_view kind = "ExpansionStmt";
        std::optional<SpelledName> label;
        ExprID pattern;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("label", label);
            visit("pattern", pattern);
        }
    };

    struct DeclarationStmt {
        static inline constexpr std::string_view kind = "DeclarationStmt";
        DeclID declaration;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("declaration", declaration);
        }
    };

    struct ReturnStmt {
        static inline constexpr std::string_view kind = "ReturnStmt";
        std::optional<ExprID> value;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("value", value);
        }
    };

    struct YieldStmt {
        static inline constexpr std::string_view kind = "YieldStmt";
        std::optional<ExprID> value;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("value", value);
        }
    };

    struct BreakStmt {
        static inline constexpr std::string_view kind = "BreakStmt";
        std::optional<SpelledName> label;
        std::optional<ExprID> value;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("label", label);
            visit("value", value);
        }
    };

    struct ContinueStmt {
        static inline constexpr std::string_view kind = "ContinueStmt";
        std::optional<SpelledName> label;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("label", label);
        }
    };

    struct IfStmt {
        static inline constexpr std::string_view kind = "IfStmt";
        std::optional<SpelledName> label;
        bool parenthesized;
        ConditionHead head;
        StmtID thenBranch;
        std::optional<StmtID> otherwise;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("label", label);
            visit("parenthesized", parenthesized);
            visit("head", head);
            visit("thenBranch", thenBranch);
            visit("otherwise", otherwise);
        }
    };

    struct ForStmt {
        static inline constexpr std::string_view kind = "ForStmt";
        std::optional<SpelledName> label;
        bool parenthesized;
        std::optional<ForHead> head;
        StmtID body;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("label", label);
            visit("parenthesized", parenthesized);
            visit("head", head);
            visit("body", body);
        }
    };

    struct SkippedBinding {
        ASTOrigin at;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("at", at);
        }
    };

    struct AliasedBinding {
        SpelledName name;
        std::optional<SpelledName> field;
        std::vector<ASTRef> errors;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("name", name);
            visit("field", field);
            visit("errors", errors);
        }
    };

    struct DestructuringStmt {
        using Binding = std::variant<SpelledName, AliasedBinding, SkippedBinding>;
        static inline constexpr std::string_view kind = "DestructuringStmt";
        bool positional;
        bool mutableBindings;
        std::vector<Binding> bindings;
        ExprID initializer;

        static inline std::pair<const SpelledName*, const SpelledName*> names(const Binding& binding) {
            if (const auto* plain = std::get_if<SpelledName>(&binding)) return {plain, plain};
            if (const auto* alias = std::get_if<AliasedBinding>(&binding)) return {&alias->name, alias->field ? &*alias->field : nullptr};
            return {};
        }

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("positional", positional);
            visit("mutableBindings", mutableBindings);
            visit("bindings", bindings);
            visit("initializer", initializer);
        }
    };
} // namespace AOO::Frontend