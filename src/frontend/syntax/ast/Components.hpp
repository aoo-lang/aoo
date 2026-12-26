#pragma once

#include "Common.hpp"

namespace AOO::Frontend {
    struct Variant {
        ASTOrigin at;
        std::optional<SpelledName> name;
        std::optional<TypeID> payload;
        std::optional<ExprID> tag;
        std::vector<ASTRef> errors;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("at", at);
            visit("name", name);
            visit("payload", payload);
            visit("tag", tag);
            visit("errors", errors);
        }
    };

    struct FailureSection {
        ASTOrigin at;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("at", at);
        }
    };

    struct EnumBody {
        ASTOrigin at;
        std::optional<Hole> hole;
        std::vector<std::variant<Variant, FailureSection>> variants;
        std::vector<DeclID> members;
        std::vector<ASTRef> errors;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("at", at);
            visit("hole", hole);
            visit("variants", variants);
            visit("members", members);
            visit("errors", errors);
        }
    };

    struct ImportName {
        ASTOrigin at;
        std::vector<SpelledName> path;
        std::optional<SpelledName> alias;
        std::vector<ImportBranch> children;
        std::vector<ASTRef> errors;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("at", at);
            visit("path", path);
            visit("alias", alias);
            visit("children", children);
            visit("errors", errors);
        }
    };

    struct ImportWildcard {
        ASTOrigin at;
        std::vector<ASTRef> errors;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("at", at);
            visit("errors", errors);
        }
    };

    struct ImportGroup {
        ASTOrigin at;
        std::vector<ImportBranch> branches;
        std::vector<ASTRef> errors;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("at", at);
            visit("branches", branches);
            visit("errors", errors);
        }
    };

    struct ImportBranch {
        std::variant<ImportName, ImportWildcard, ImportGroup, DeclID> syntax;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("syntax", syntax);
        }
    };

    struct Declarator {
        ASTOrigin at;
        std::optional<SpelledName> name;
        std::optional<ComptimeParameterList> comptimeParameters;
        std::optional<Symbol> operation;
        ExprID initializer;
        std::vector<ASTRef> errors;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("at", at);
            visit("name", name);
            visit("comptimeParameters", comptimeParameters);
            visit("operation", operation);
            visit("initializer", initializer);
            visit("errors", errors);
        }
    };

    struct FieldBinding {
        ASTOrigin at;
        std::optional<SpelledName> name;
        std::optional<ExprID> initializer;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("at", at);
            visit("name", name);
            visit("initializer", initializer);
        }
    };

    struct ConditionHead {
        ASTOrigin at;
        std::optional<SpelledName> name;
        std::optional<TypeID> type;
        ExprID condition;
        std::vector<ASTRef> errors;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("at", at);
            visit("name", name);
            visit("type", type);
            visit("condition", condition);
            visit("errors", errors);
        }
    };

    struct CStyleFor {
        ASTOrigin at;
        std::optional<std::variant<DeclID, ExprID>> initializer;
        ExprID condition;
        std::optional<ExprID> step;
        std::vector<ASTRef> errors;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("at", at);
            visit("initializer", initializer);
            visit("condition", condition);
            visit("step", step);
            visit("errors", errors);
        }
    };

    struct IteratorFor {
        ASTOrigin at;
        std::optional<TypeID> type;
        std::optional<Symbol> category;
        std::optional<SpelledName> name;
        ExprID iterable;
        std::vector<ASTRef> errors;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("at", at);
            visit("type", type);
            visit("category", category);
            visit("name", name);
            visit("iterable", iterable);
            visit("errors", errors);
        }
    };

    struct RangeFor {
        ASTOrigin at;
        ExprID range;
        std::vector<ASTRef> errors;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("at", at);
            visit("range", range);
            visit("errors", errors);
        }
    };

    using ForHead = std::variant<CStyleFor, IteratorFor, ConditionHead, RangeFor>;

    struct Arguments {
        ASTOrigin at;
        std::vector<Argument> items;
        std::vector<ASTRef> errors;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("at", at);
            visit("items", items);
            visit("errors", errors);
        }
    };

    struct Argument {
        ASTOrigin at;
        std::optional<SpelledName> name;
        std::optional<ExprID> value;
        bool useDefault;
        bool expansion;
        std::vector<ASTRef> errors;
        std::optional<SpelledName> expansionLabel{};
        bool continuation = false;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("at", at);
            visit("name", name);
            visit("value", value);
            visit("useDefault", useDefault);
            visit("expansion", expansion);
            if (continuation) visit("continuation", continuation);
            visit("expansionLabel", expansionLabel);
            visit("errors", errors);
        }
    };

    struct InitializerItem {
        ASTOrigin at;
        std::optional<SpelledName> field;
        std::optional<ExprID> value;
        std::optional<ExprID> repeat;
        bool useDefault;
        bool spread;
        bool expansion;
        std::vector<ASTRef> errors;
        std::optional<SpelledName> expansionLabel{};
        std::optional<ExprID> fieldHandle{};

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("at", at);
            visit("field", field);
            if (fieldHandle) visit("fieldHandle", *fieldHandle);
            visit("value", value);
            visit("repeat", repeat);
            visit("useDefault", useDefault);
            visit("spread", spread);
            visit("expansion", expansion);
            visit("expansionLabel", expansionLabel);
            visit("errors", errors);
        }
    };

    struct FormatText {
        ASTOrigin at;
        Symbol spelling;
        std::vector<ASTRef> errors;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("at", at);
            visit("spelling", spelling);
            visit("errors", errors);
        }
    };

    struct Interpolation {
        ASTOrigin at;
        ExprID expression;
        std::vector<ASTRef> errors;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("at", at);
            visit("expression", expression);
            visit("errors", errors);
        }
    };

    struct MatchArm {
        ASTOrigin at;
        std::vector<PatternID> patterns;
        bool otherwise;
        BodySyntax body;
        std::vector<ASTRef> errors;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("at", at);
            visit("patterns", patterns);
            visit("otherwise", otherwise);
            visit("body", body);
            visit("errors", errors);
        }
    };

    struct MatchBody {
        ASTOrigin at;
        std::vector<MatchArm> arms;
        std::vector<ASTRef> errors;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("at", at);
            visit("arms", arms);
            visit("errors", errors);
        }
    };

    struct UnwrapHandler {
        ASTOrigin at;
        std::optional<Symbol> action;
        std::optional<SpelledName> label;
        std::optional<ExprID> value;
        std::optional<MatchBody> match;
        std::optional<StmtID> block;
        std::vector<ASTRef> errors;
        bool forwardFailure = false;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("at", at);
            visit("action", action);
            visit("label", label);
            visit("value", value);
            visit("match", match);
            visit("block", block);
            if (forwardFailure) visit("forwardFailure", forwardFailure);
            visit("errors", errors);
        }
    };

    struct ErrorSyntax {
        bool missing;
        std::vector<Symbol> tokens;
        std::vector<ASTRef> children;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("missing", missing);
            visit("tokens", tokens);
            visit("children", children);
        }
    };

    struct ErrorDecl {
        static inline constexpr std::string_view kind = "ErrorDecl";
        ErrorSyntax recovery;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("recovery", recovery);
        }
    };

    struct ErrorStmt {
        static inline constexpr std::string_view kind = "ErrorStmt";
        ErrorSyntax recovery;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("recovery", recovery);
        }
    };

    struct ErrorExpr {
        static inline constexpr std::string_view kind = "ErrorExpr";
        ErrorSyntax recovery;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("recovery", recovery);
        }
    };

    struct ErrorType {
        static inline constexpr std::string_view kind = "ErrorType";
        ErrorSyntax recovery;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("recovery", recovery);
        }
    };

    struct ErrorPattern {
        static inline constexpr std::string_view kind = "ErrorPattern";
        ErrorSyntax recovery;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("recovery", recovery);
        }
    };
} // namespace AOO::Frontend