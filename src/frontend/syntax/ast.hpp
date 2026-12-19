#pragma once

#include <cstddef>
#include <deque>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

#include "cst.hpp"
#include "source.hpp"

namespace AOO {
    enum struct ASTCategory { Decl, Stmt, Expr, Type, Pattern };

    template<ASTCategory Category>
    struct ASTID {
        static inline constexpr std::string_view category = [] {
            if constexpr (Category == ASTCategory::Decl) return "Decl";
            if constexpr (Category == ASTCategory::Stmt) return "Stmt";
            if constexpr (Category == ASTCategory::Expr) return "Expr";
            if constexpr (Category == ASTCategory::Type) return "Type";
            return "Pattern";
        }();
        std::size_t index;
        inline bool operator==(const ASTID&) const = default;
    };

    using DeclID = ASTID<ASTCategory::Decl>;
    using StmtID = ASTID<ASTCategory::Stmt>;
    using ExprID = ASTID<ASTCategory::Expr>;
    using TypeID = ASTID<ASTCategory::Type>;
    using PatternID = ASTID<ASTCategory::Pattern>;
    using ASTRef = std::variant<DeclID, StmtID, ExprID, TypeID, PatternID>;
    using TypeOrExpr = std::variant<TypeID, ExprID>;
    using BodySyntax = std::variant<StmtID, ExprID>;

    struct Symbol {
        std::size_t index;
        inline bool operator==(const Symbol&) const = default;
    };

    struct SymbolHash {
        inline std::size_t operator()(Symbol symbol) const noexcept { return symbol.index; }
    };

    struct Interner {
        inline Interner() = default;
        Interner(const Interner&) = delete;
        Interner& operator=(const Interner&) = delete;

        inline Symbol intern(std::string_view spelling) {
            if (const auto found = known.find(spelling); found != known.end()) return found->second;
            const Symbol symbol{spellings.size()};
            spellings.emplace_back(spelling);
            try {
                known.emplace(spellings.back(), symbol);
            }
            catch (...) {
                spellings.pop_back();
                throw;
            }
            return symbol;
        }

        [[nodiscard]] inline std::optional<Symbol> find(std::string_view spelling) const {
            if (auto it = known.find(spelling); it != known.end()) return it->second;
            return {};
        }

        [[nodiscard]] inline std::string_view text(Symbol symbol) const { return spellings.at(symbol.index); }
        [[nodiscard]] inline std::size_t size() const noexcept { return spellings.size(); }

    private:
        std::deque<std::string> spellings;
        std::unordered_map<std::string_view, Symbol> known;
    };

    struct Argument;
    struct ImportBranch;

    struct ASTOrigin {
        SourceRange source;
        NodeID origin;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("source", source);
            visit("origin", origin);
        }
    };

    struct SpelledName {
        ASTOrigin at;
        Symbol symbol;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("at", at);
            visit("symbol", symbol);
        }
    };

    struct ModulePath {
        ASTOrigin at;
        std::vector<SpelledName> segments;
        std::vector<ASTRef> errors;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("at", at);
            visit("segments", segments);
            visit("errors", errors);
        }
    };

    struct Hole {
        ASTOrigin at;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("at", at);
        }
    };

    struct OperatorName {
        ASTOrigin at;
        std::optional<Symbol> spelling;
        std::optional<TypeID> conversion;
        std::vector<ASTRef> errors;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("at", at);
            visit("spelling", spelling);
            visit("conversion", conversion);
            visit("errors", errors);
        }
    };

    struct ComptimeArgument {
        ASTOrigin at;
        std::optional<SpelledName> name;
        std::optional<TypeOrExpr> value;
        bool useDefault;
        bool expansion;
        std::vector<ASTRef> errors;
        std::optional<SpelledName> expansionLabel{};

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("at", at);
            visit("name", name);
            visit("value", value);
            visit("useDefault", useDefault);
            visit("expansion", expansion);
            visit("expansionLabel", expansionLabel);
            visit("errors", errors);
        }
    };

    struct ComptimeParameter {
        ASTOrigin at;
        std::optional<SpelledName> name;
        std::optional<Symbol> category;
        std::optional<TypeID> constraint;
        bool pack;
        std::vector<TypeOrExpr> defaults;
        std::vector<ASTRef> errors;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("at", at);
            visit("name", name);
            visit("category", category);
            visit("constraint", constraint);
            visit("pack", pack);
            visit("defaults", defaults);
            visit("errors", errors);
        }
    };

    struct ComptimeArgumentList {
        ASTOrigin at;
        std::vector<std::variant<ComptimeArgument, ComptimeParameter>> items;
        std::vector<ASTRef> errors;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("at", at);
            visit("items", items);
            visit("errors", errors);
        }
    };

    struct ComptimeParameterList {
        ASTOrigin at;
        std::vector<ComptimeParameter> items;
        std::vector<ASTRef> errors;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("at", at);
            visit("items", items);
            visit("errors", errors);
        }
    };

    struct PathSegment {
        std::optional<SpelledName> name;
        std::optional<ComptimeArgumentList> arguments;
        std::optional<OperatorName> operation;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("name", name);
            visit("arguments", arguments);
            visit("operation", operation);
        }
    };

    struct Parameter {
        ASTOrigin at;
        std::optional<SpelledName> name;
        std::optional<TypeID> type;
        bool receiver;
        bool transfer;
        bool mutableReceiver;
        bool pack;
        std::vector<ExprID> defaults;
        std::vector<ASTRef> errors;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("at", at);
            visit("name", name);
            visit("type", type);
            visit("receiver", receiver);
            visit("transfer", transfer);
            visit("mutableReceiver", mutableReceiver);
            visit("pack", pack);
            visit("defaults", defaults);
            visit("errors", errors);
        }
    };

    struct Parameters {
        ASTOrigin at;
        std::vector<Parameter> items;
        std::vector<ASTRef> errors;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("at", at);
            visit("items", items);
            visit("errors", errors);
        }
    };

    struct Capture {
        ASTOrigin at;
        std::optional<SpelledName> name;
        std::optional<TypeID> type;
        std::optional<ExprID> initializer;
        std::vector<ASTRef> errors;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("at", at);
            visit("name", name);
            visit("type", type);
            visit("initializer", initializer);
            visit("errors", errors);
        }
    };

    struct CaptureList {
        ASTOrigin at;
        std::vector<Capture> items;
        std::vector<ASTRef> errors;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("at", at);
            visit("items", items);
            visit("errors", errors);
        }
    };

    struct PartialVoid {
        ASTOrigin at;
        std::vector<SpelledName> path;
        std::vector<ASTRef> errors;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("at", at);
            visit("path", path);
            visit("errors", errors);
        }
    };

    struct VoidContracts {
        ASTOrigin at;
        std::vector<PartialVoid> items;
        std::vector<ASTRef> errors;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("at", at);
            visit("items", items);
            visit("errors", errors);
        }
    };

    struct DeclarationCondition {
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

    struct DeclarationBody {
        ASTOrigin at;
        bool positional;
        std::optional<Hole> hole;
        std::vector<DeclID> members;
        std::vector<ASTRef> errors;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("at", at);
            visit("positional", positional);
            visit("hole", hole);
            visit("members", members);
            visit("errors", errors);
        }
    };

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
        bool recursive;
        std::vector<ASTRef> errors;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("at", at);
            visit("recursive", recursive);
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

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("at", at);
            visit("name", name);
            visit("value", value);
            visit("useDefault", useDefault);
            visit("expansion", expansion);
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

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("at", at);
            visit("field", field);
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

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("at", at);
            visit("action", action);
            visit("label", label);
            visit("value", value);
            visit("match", match);
            visit("block", block);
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

    enum struct Visibility { Private, Public, Exported };

    struct TopLevelVisibilityDecl {
        static inline constexpr std::string_view kind = "TopLevelVisibilityDecl";
        std::optional<Symbol> visibility;
        DeclID declaration;
        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("visibility", visibility);
            visit("declaration", declaration);
        }
    };

    struct ExportDecl {
        static inline constexpr std::string_view kind = "ExportDecl";
        bool cLinkage;
        DeclID declaration;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("cLinkage", cLinkage);
            visit("declaration", declaration);
        }
    };

    struct ImportDecl {
        static inline constexpr std::string_view kind = "ImportDecl";
        bool module;
        bool reexport;
        bool cImport;
        std::vector<SpelledName> root;
        std::optional<SpelledName> alias;
        std::optional<ImportBranch> tail;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("module", module);
            visit("reexport", reexport);
            visit("cImport", cImport);
            visit("root", root);
            visit("alias", alias);
            visit("tail", tail);
        }
    };

    struct FunctionDecl {
        static inline constexpr std::string_view kind = "FunctionDecl";
        TypeID result;
        std::optional<SpelledName> name;
        std::optional<ComptimeParameterList> comptimeParameters;
        Parameters parameters;
        std::optional<VoidContracts> contracts;
        std::optional<DeclarationCondition> condition;
        std::optional<StmtID> body;
        // Half-open interval of expression IDs allocated while lowering the body.
        std::pair<std::size_t, std::size_t> bodyExpressions{};

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("result", result);
            visit("name", name);
            visit("comptimeParameters", comptimeParameters);
            visit("parameters", parameters);
            visit("contracts", contracts);
            visit("condition", condition);
            visit("body", body);
        }
    };

    struct OperatorDecl {
        static inline constexpr std::string_view kind = "OperatorDecl";
        std::optional<TypeID> result;
        OperatorName operation;
        std::optional<ComptimeParameterList> comptimeParameters;
        Parameters parameters;
        std::optional<DeclarationCondition> condition;
        std::optional<StmtID> body;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("result", result);
            visit("operation", operation);
            visit("comptimeParameters", comptimeParameters);
            visit("parameters", parameters);
            visit("condition", condition);
            visit("body", body);
        }
    };

    struct VariableDecl {
        static inline constexpr std::string_view kind = "VariableDecl";
        TypeID type;
        std::vector<Declarator> declarators;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("type", type);
            visit("declarators", declarators);
        }
    };

    struct FieldDecl {
        static inline constexpr std::string_view kind = "FieldDecl";
        TypeID type;
        std::vector<FieldBinding> fields;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("type", type);
            visit("fields", fields);
        }
    };

    struct FieldRequirementDecl {
        static inline constexpr std::string_view kind = "FieldRequirementDecl";
        TypeID type;
        std::optional<SpelledName> name;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("type", type);
            visit("name", name);
        }
    };

    struct TypeDecl {
        static inline constexpr std::string_view kind = "TypeDecl";
        std::optional<SpelledName> name;
        std::optional<ComptimeParameterList> parameters;
        std::optional<DeclarationCondition> condition;
        DeclarationBody body;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("name", name);
            visit("parameters", parameters);
            visit("condition", condition);
            visit("body", body);
        }
    };

    struct EnumDecl {
        static inline constexpr std::string_view kind = "EnumDecl";
        std::optional<SpelledName> name;
        std::optional<ComptimeParameterList> parameters;
        std::optional<DeclarationCondition> condition;
        std::optional<TypeID> trait;
        std::optional<TypeID> tagType;
        EnumBody body;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("name", name);
            visit("parameters", parameters);
            visit("condition", condition);
            visit("trait", trait);
            visit("tagType", tagType);
            visit("body", body);
        }
    };

    struct TraitDecl {
        static inline constexpr std::string_view kind = "TraitDecl";
        std::optional<SpelledName> name;
        std::optional<ComptimeParameterList> parameters;
        DeclarationBody body;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("name", name);
            visit("parameters", parameters);
            visit("body", body);
        }
    };

    struct AliasDecl {
        static inline constexpr std::string_view kind = "AliasDecl";
        bool trait;
        std::optional<SpelledName> name;
        std::optional<ComptimeParameterList> parameters;
        TypeID target;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("trait", trait);
            visit("name", name);
            visit("parameters", parameters);
            visit("target", target);
        }
    };

    struct TraitImplementationDecl {
        static inline constexpr std::string_view kind = "TraitImplementationDecl";
        bool inlineImplementation;
        std::vector<PathSegment> trait;
        std::optional<TypeID> target;
        std::optional<DeclarationCondition> condition;
        DeclarationBody body;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("inlineImplementation", inlineImplementation);
            visit("trait", trait);
            visit("target", target);
            visit("condition", condition);
            visit("body", body);
        }
    };

    struct MemberDecl {
        static inline constexpr std::string_view kind = "MemberDecl";
        std::optional<Symbol> visibility;
        DeclID declaration;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("visibility", visibility);
            visit("declaration", declaration);
        }
    };

    struct VisibilityDecl {
        static inline constexpr std::string_view kind = "VisibilityDecl";
        std::optional<Symbol> visibility;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("visibility", visibility);
        }
    };

    struct DupDecl {
        static inline constexpr std::string_view kind = "DupDecl";
        std::optional<Symbol> mode;
        std::optional<DeclarationCondition> condition;
        std::optional<Symbol> visibility;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("mode", mode);
            visit("condition", condition);
            visit("visibility", visibility);
        }
    };

    struct DestructorDecl {
        static inline constexpr std::string_view kind = "DestructorDecl";
        std::optional<SpelledName> receiver;
        bool mutableReceiver;
        StmtID body;
        std::optional<Symbol> visibility;

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("receiver", receiver);
            visit("mutableReceiver", mutableReceiver);
            visit("body", body);
            visit("visibility", visibility);
        }
    };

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

        template<typename Visitor>
        inline void visitFields(Visitor&& visit) const {
            visit("element", element);
            visit("length", length);
            visit("inferLength", inferLength);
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
        TypeID base;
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
    };
} // namespace AOO