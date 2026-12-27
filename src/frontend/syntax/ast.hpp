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
} // namespace AOO::Frontend