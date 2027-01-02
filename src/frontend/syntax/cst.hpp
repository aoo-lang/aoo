#pragma once

#include <cstddef>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include "source.hpp"

namespace AOO::Frontend {
    using NodeID = std::size_t;

    enum struct CSTKind {
        AliasedBinding,
        Argument,
        Arguments,
        ArrayOrSliceType,
        ArrayType,
        AssignmentExpression,
        BinaryExpression,
        Block,
        BreakStmt,
        BuiltinType,
        CStyleForHead,
        CallExpression,
        CallableParameter,
        CallableParameters,
        Capture,
        CaptureList,
        ClosureType,
        ComparisonExpression,
        ComptimeArgument,
        ComptimeArguments,
        ComptimeParameter,
        ComptimeParameters,
        ConstructionExpression,
        ContinueStmt,
        ConversionExpression,
        TopLevelIf,
        TopLevelBlock,
        DiscardedBlock,
        CompilerStatement,
        IgnoredCompilerModifier,
        DeclCondition,
        Declarator,
        Destructor,
        Destructuring,
        DupDecl,
        EnumBody,
        EnumDecl,
        Error,
        Export,
        TopLevelVisibility,
        ExprStmt,
        ExpansionStmt,
        ExpressionBody,
        FailureSection,
        FieldDecl,
        FieldDesignator,
        FieldInitializer,
        FieldInitializerList,
        FieldRequirement,
        File,
        FoldExpansion,
        ForStmt,
        FormatArgument,
        FormatText,
        FunctionDecl,
        FunctionType,
        GroupedExpression,
        GroupedTrait,
        GroupedType,
        Hole,
        IfExpression,
        IfHead,
        IfStmt,
        ImplementationParameterType,
        ImportBranch,
        ImportDecl,
        ImportList,
        ImportWildcard,
        IndexExpression,
        InlineTraitImpl,
        Interpolation,
        IterationExpression,
        IteratorForHead,
        IteratorType,
        Label,
        LambdaExpression,
        LiteralExpression,
        MatchArm,
        MatchBody,
        MatchExpression,
        Member,
        MemberBody,
        MemberExpression,
        Missing,
        ModuleDecl,
        MutableType,
        NameExpression,
        NamedArgument,
        NamedComptimeArgument,
        NamedType,
        NullableType,
        OperatorDecl,
        OperatorName,
        PackExpansion,
        PackSelection,
        Parameter,
        Parameters,
        PartialVoid,
        PathExpression,
        PointerType,
        PositionalInitializer,
        PositionalInitializerList,
        PostfixExpression,
        PrefixExpression,
        QualifiedType,
        RangeExpression,
        RangeForHead,
        RangeType,
        ReExport,
        Receiver,
        RepeatInitializer,
        ReturnStmt,
        SliceExpression,
        SliceType,
        Spread,
        Token,
        TraitAlias,
        TraitDecl,
        TraitImpl,
        TraitIntersection,
        TraitQueryExpression,
        TraitUnion,
        TraitFoldExpansion,
        TypeAlias,
        TypeDecl,
        TypeOf,
        UnwrapExpression,
        UnwrapHandler,
        UnwrapHead,
        VariableDecl,
        VariantDecl,
        VisibilitySection,
        VoidContracts,
        YieldStmt,
    };

    [[nodiscard]] inline std::string_view cstKindName(CSTKind kind) noexcept {
        switch (kind) {
            case CSTKind::AliasedBinding: return "AliasedBinding";
            case CSTKind::Argument: return "Argument";
            case CSTKind::Arguments: return "Arguments";
            case CSTKind::ArrayOrSliceType: return "ArrayOrSliceType";
            case CSTKind::ArrayType: return "ArrayType";
            case CSTKind::AssignmentExpression: return "AssignmentExpression";
            case CSTKind::BinaryExpression: return "BinaryExpression";
            case CSTKind::Block: return "Block";
            case CSTKind::BreakStmt: return "BreakStmt";
            case CSTKind::BuiltinType: return "BuiltinType";
            case CSTKind::CStyleForHead: return "CStyleForHead";
            case CSTKind::CallExpression: return "CallExpression";
            case CSTKind::CallableParameter: return "CallableParameter";
            case CSTKind::CallableParameters: return "CallableParameters";
            case CSTKind::Capture: return "Capture";
            case CSTKind::CaptureList: return "CaptureList";
            case CSTKind::ClosureType: return "ClosureType";
            case CSTKind::ComparisonExpression: return "ComparisonExpression";
            case CSTKind::ComptimeArgument: return "ComptimeArgument";
            case CSTKind::ComptimeArguments: return "ComptimeArguments";
            case CSTKind::ComptimeParameter: return "ComptimeParameter";
            case CSTKind::ComptimeParameters: return "ComptimeParameters";
            case CSTKind::ConstructionExpression: return "ConstructionExpression";
            case CSTKind::ContinueStmt: return "ContinueStmt";
            case CSTKind::ConversionExpression: return "ConversionExpression";
            case CSTKind::TopLevelIf: return "TopLevelIf";
            case CSTKind::DiscardedBlock: return "DiscardedBlock";
            case CSTKind::TopLevelBlock: return "TopLevelBlock";
            case CSTKind::CompilerStatement: return "CompilerStatement";
            case CSTKind::IgnoredCompilerModifier: return "IgnoredCompilerModifier";
            case CSTKind::DeclCondition: return "DeclCondition";
            case CSTKind::Declarator: return "Declarator";
            case CSTKind::Destructor: return "Destructor";
            case CSTKind::Destructuring: return "Destructuring";
            case CSTKind::DupDecl: return "DupDecl";
            case CSTKind::EnumBody: return "EnumBody";
            case CSTKind::EnumDecl: return "EnumDecl";
            case CSTKind::Error: return "Error";
            case CSTKind::Export: return "Export";
            case CSTKind::TopLevelVisibility: return "TopLevelVisibility";
            case CSTKind::ExprStmt: return "ExprStmt";
            case CSTKind::ExpansionStmt: return "ExpansionStmt";
            case CSTKind::ExpressionBody: return "ExpressionBody";
            case CSTKind::FailureSection: return "FailureSection";
            case CSTKind::FieldDecl: return "FieldDecl";
            case CSTKind::FieldDesignator: return "FieldDesignator";
            case CSTKind::FieldInitializer: return "FieldInitializer";
            case CSTKind::FieldInitializerList: return "FieldInitializerList";
            case CSTKind::FieldRequirement: return "FieldRequirement";
            case CSTKind::File: return "File";
            case CSTKind::FoldExpansion: return "FoldExpansion";
            case CSTKind::ForStmt: return "ForStmt";
            case CSTKind::FormatArgument: return "FormatArgument";
            case CSTKind::FormatText: return "FormatText";
            case CSTKind::FunctionDecl: return "FunctionDecl";
            case CSTKind::FunctionType: return "FunctionType";
            case CSTKind::GroupedExpression: return "GroupedExpression";
            case CSTKind::GroupedTrait: return "GroupedTrait";
            case CSTKind::GroupedType: return "GroupedType";
            case CSTKind::Hole: return "Hole";
            case CSTKind::IfExpression: return "IfExpression";
            case CSTKind::IfHead: return "IfHead";
            case CSTKind::IfStmt: return "IfStmt";
            case CSTKind::ImplementationParameterType: return "ImplementationParameterType";
            case CSTKind::ImportBranch: return "ImportBranch";
            case CSTKind::ImportDecl: return "ImportDecl";
            case CSTKind::ImportList: return "ImportList";
            case CSTKind::ImportWildcard: return "ImportWildcard";
            case CSTKind::IndexExpression: return "IndexExpression";
            case CSTKind::InlineTraitImpl: return "InlineTraitImpl";
            case CSTKind::Interpolation: return "Interpolation";
            case CSTKind::IterationExpression: return "IterationExpression";
            case CSTKind::IteratorForHead: return "IteratorForHead";
            case CSTKind::IteratorType: return "IteratorType";
            case CSTKind::Label: return "Label";
            case CSTKind::LambdaExpression: return "LambdaExpression";
            case CSTKind::LiteralExpression: return "LiteralExpression";
            case CSTKind::MatchArm: return "MatchArm";
            case CSTKind::MatchBody: return "MatchBody";
            case CSTKind::MatchExpression: return "MatchExpression";
            case CSTKind::Member: return "Member";
            case CSTKind::MemberBody: return "MemberBody";
            case CSTKind::MemberExpression: return "MemberExpression";
            case CSTKind::Missing: return "Missing";
            case CSTKind::ModuleDecl: return "ModuleDecl";
            case CSTKind::MutableType: return "MutableType";
            case CSTKind::NameExpression: return "NameExpression";
            case CSTKind::NamedArgument: return "NamedArgument";
            case CSTKind::NamedComptimeArgument: return "NamedComptimeArgument";
            case CSTKind::NamedType: return "NamedType";
            case CSTKind::NullableType: return "NullableType";
            case CSTKind::OperatorDecl: return "OperatorDecl";
            case CSTKind::OperatorName: return "OperatorName";
            case CSTKind::PackExpansion: return "PackExpansion";
            case CSTKind::PackSelection: return "PackSelection";
            case CSTKind::Parameter: return "Parameter";
            case CSTKind::Parameters: return "Parameters";
            case CSTKind::PartialVoid: return "PartialVoid";
            case CSTKind::PathExpression: return "PathExpression";
            case CSTKind::PointerType: return "PointerType";
            case CSTKind::PositionalInitializer: return "PositionalInitializer";
            case CSTKind::PositionalInitializerList: return "PositionalInitializerList";
            case CSTKind::PostfixExpression: return "PostfixExpression";
            case CSTKind::PrefixExpression: return "PrefixExpression";
            case CSTKind::QualifiedType: return "QualifiedType";
            case CSTKind::RangeExpression: return "RangeExpression";
            case CSTKind::RangeForHead: return "RangeForHead";
            case CSTKind::RangeType: return "RangeType";
            case CSTKind::ReExport: return "ReExport";
            case CSTKind::Receiver: return "Receiver";
            case CSTKind::RepeatInitializer: return "RepeatInitializer";
            case CSTKind::ReturnStmt: return "ReturnStmt";
            case CSTKind::SliceExpression: return "SliceExpression";
            case CSTKind::SliceType: return "SliceType";
            case CSTKind::Spread: return "Spread";
            case CSTKind::Token: return "Token";
            case CSTKind::TraitAlias: return "TraitAlias";
            case CSTKind::TraitDecl: return "TraitDecl";
            case CSTKind::TraitImpl: return "TraitImpl";
            case CSTKind::TraitIntersection: return "TraitIntersection";
            case CSTKind::TraitQueryExpression: return "TraitQueryExpression";
            case CSTKind::TraitUnion: return "TraitUnion";
            case CSTKind::TraitFoldExpansion: return "TraitFoldExpansion";
            case CSTKind::TypeAlias: return "TypeAlias";
            case CSTKind::TypeDecl: return "TypeDecl";
            case CSTKind::TypeOf: return "TypeOf";
            case CSTKind::UnwrapExpression: return "UnwrapExpression";
            case CSTKind::UnwrapHandler: return "UnwrapHandler";
            case CSTKind::UnwrapHead: return "UnwrapHead";
            case CSTKind::VariableDecl: return "VariableDecl";
            case CSTKind::VariantDecl: return "VariantDecl";
            case CSTKind::VisibilitySection: return "VisibilitySection";
            case CSTKind::VoidContracts: return "VoidContracts";
            case CSTKind::YieldStmt: return "YieldStmt";
        }
        return "";
    }

    struct CSTLeaf {
        std::size_t token;
        SourceRange range;
        SourceRange leadingTrivia;
        SourceRange trailingTrivia;
    };

    struct CSTNode {
        CSTKind kind;
        std::vector<NodeID> children;
        std::optional<CSTLeaf> leaf;
        std::optional<std::size_t> missingOffset;
        std::optional<std::pair<std::size_t, std::size_t>> opaqueTokens{};
    };

    struct GuardedSyntaxDiagnostic {
        Diagnostic diagnostic;
        std::optional<SourceRange> branch;
    };

    struct RelaxedLexicalBlock {
        SourceRange range;
        bool runtimeBody;
    };

    struct ParseResult {
        std::vector<CSTNode> nodes;
        NodeID root;
        std::vector<Diagnostic> diagnostics;
        std::vector<GuardedSyntaxDiagnostic> guardedDiagnostics{};
        std::vector<RelaxedLexicalBlock> relaxedLexicalBlocks{};
    };
} // namespace AOO::Frontend