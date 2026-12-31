#pragma once

#include "ast/Declarations.hpp"
#include "ast/Statements.hpp"
#include "ast/Expressions.hpp"
#include "ast/Types.hpp"

namespace AOO::Frontend {
    struct OperandPattern {
        static inline constexpr std::string_view kind = "OperandPattern";
        ExprID expression;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("expression", expression);
        }
    };

    using DeclSyntax = std::variant<
        ErrorDecl,
        ExportDecl,
        TopLevelVisibilityDecl,
        ImportDecl,
        FunctionDecl,
        OperatorDecl,
        VariableDecl,
        FieldDecl,
        FieldRequirementDecl,
        TypeDecl,
        EnumDecl,
        TraitDecl,
        AliasDecl,
        TraitImplementationDecl,
        MemberDecl,
        VisibilityDecl,
        DupDecl,
        DestructorDecl
    >;

    using StmtSyntax = std::variant<
        ErrorStmt,
        BlockStmt,
        ExpressionBodyStmt,
        ExpressionStmt,
        ExpansionStmt,
        DeclarationStmt,
        ReturnStmt,
        YieldStmt,
        BreakStmt,
        ContinueStmt,
        IfStmt,
        ForStmt,
        DestructuringStmt
    >;

    using ExprSyntax = std::variant<
        ErrorExpr,
        NameExpr,
        LiteralExpr,
        GroupExpr,
        BinaryExpr,
        PrefixExpr,
        PostfixExpr,
        AssignmentExpr,
        ComparisonExpr,
        TraitQueryExpr,
        RangeExpr,
        IterationExpr,
        ConversionExpr,
        CallExpr,
        IndexExpr,
        MemberExpr,
        PathExpr,
        ConstructionExpr,
        InitializerExpr,
        FormatExpr,
        LambdaExpr,
        IfExpr,
        MatchExpr,
        UnwrapExpr,
        TypeOperandExpr,
        FoldExpr
    >;

    using TypeSyntax = std::variant<
        ErrorType,
        NamedType,
        BuiltinType,
        GroupType,
        QualifierType,
        ArrayType,
        ImplementationParameterType,
        SliceType,
        FunctionType,
        ClosureType,
        PathType,
        TypeOf,
        IteratorType,
        RangeType,
        TraitCombinationType,
        TraitFoldType
    >;

    using PatternSyntax = std::variant<
        ErrorPattern,
        OperandPattern
    >;

    template<typename Syntax>
    struct ASTNode {
        SourceRange source;
        NodeID origin;
        Syntax syntax;
        std::vector<ASTRef> errors;
        std::optional<SpelledName> selection{};
    };

    struct AST {
        FileID file;
        std::optional<ModulePath> module;
        std::vector<DeclID> declarations;
        std::vector<ASTNode<DeclSyntax>> decls;
        std::vector<ASTNode<StmtSyntax>> stmts;
        std::vector<ASTNode<ExprSyntax>> exprs;
        std::vector<ASTNode<TypeSyntax>> types;
        std::vector<ASTNode<PatternSyntax>> patterns;
        std::vector<ExprID> compilerStatements{};
    };

    inline const SpelledName* bareRuntimePackName(const AST& ast, const Interner& interner, TypeOrExpr operand) {
        for (;;) {
            if (const auto* id = std::get_if<TypeID>(&operand)) {
                const auto& syntax = ast.types[id->index].syntax;
                if (const auto* group = std::get_if<GroupType>(&syntax)) operand = group->type;
                else if (const auto* qualifier = std::get_if<QualifierType>(&syntax);
                         qualifier && interner.text(qualifier->qualifier) == "!") operand = qualifier->type;
                else {
                    const auto* named = std::get_if<NamedType>(&syntax);
                    return named && named->name && !named->arguments ? &*named->name : nullptr;
                }
            } else {
                const auto& syntax = ast.exprs[std::get<ExprID>(operand).index].syntax;
                if (const auto* group = std::get_if<GroupExpr>(&syntax)) operand = group->expression;
                else if (const auto* wrapped = std::get_if<TypeOperandExpr>(&syntax)) operand = wrapped->type;
                else if (const auto* postfix = std::get_if<PostfixExpr>(&syntax);
                         postfix && interner.text(postfix->operation) == "!") operand = postfix->operand;
                else {
                    const auto* named = std::get_if<NameExpr>(&syntax);
                    return named && named->name && !named->arguments ? &*named->name : nullptr;
                }
            }
        }
    }
} // namespace AOO::Frontend