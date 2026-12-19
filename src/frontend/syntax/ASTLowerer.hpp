#pragma once

#include <algorithm>
#include <cstddef>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "ast.hpp"
#include "cst.hpp"
#include "source.hpp"

namespace AOO::detail {
    struct ASTLowerer {
        inline ASTLowerer(const SourceFile& source, const LexResult& lexed, const ParseResult& parsed, Interner& interner) :
            source(source),
            lexed(lexed),
            parsed(parsed),
            interner(interner),
            ast{source.id(), {}, {}, {}, {}, {}, {}, {}},
            ranges(parsed.nodes.size())
        {
            for (NodeID id = 0; id < parsed.nodes.size(); ++id) {
                const auto& node = parsed.nodes[id];
                if (node.leaf) ranges[id] = node.leaf->range;
                else if (node.missingOffset) ranges[id] = SourceRange{source.id(), *node.missingOffset, *node.missingOffset};
                else {
                    for (const auto child : node.children) {
                        if (const auto range = ranges[child]) {
                            ranges[id] = ranges[id] ? unite(*ranges[id], *range) : *range;
                        }
                    }
                }
            }
            for (auto id = parsed.nodes.size(); id != 0;) {
                --id;
                const auto begin = ranges[id].value_or(SourceRange{source.id(), 0, 0}).begin;
                for (const auto child : parsed.nodes[id].children) {
                    if (!ranges[child]) ranges[child] = SourceRange{source.id(), begin, begin};
                }
            }
        }

        inline AST lower() {
            for (const auto id : parsed.nodes[parsed.root].children) {
                if (category(id) == K::Token) continue;
                if (category(id) == K::ModuleDecl && !ast.module && ast.declarations.empty()) {
                    Parts parts(*this, id);
                    ast.module = ModulePath{origin(id), parts.names(), recovery(parts, ASTCategory::Decl)};
                }
                else ast.declarations.push_back(declaration(id));
            }
            return std::move(ast);
        }

    private:
        using K = CSTKind;

        const SourceFile& source;
        const LexResult& lexed;
        const ParseResult& parsed;
        Interner& interner;
        AST ast;
        std::vector<std::optional<SourceRange>> ranges;

        static inline SourceRange unite(SourceRange a, SourceRange b) {
            return {a.file, std::min(a.begin, b.begin), std::max(a.end, b.end)};
        }

        inline K category(NodeID id) const { return parsed.nodes[id].kind; }

        inline ASTOrigin origin(NodeID id) const {
            return {ranges[id].value_or(SourceRange{source.id(), 0, 0}), id};
        }

        inline std::string_view text(NodeID id) const {
            const auto range = origin(id).source;
            return source.bytes().substr(range.begin, range.end - range.begin);
        }

        inline TokenKind tokenKind(NodeID id) const {
            const auto leaf = parsed.nodes[id].leaf;
            return leaf ? lexed.tokens[leaf->token].kind : TokenKind::Invalid;
        }

        inline AOO::Symbol symbol(std::string_view spelling) { return interner.intern(spelling); }

        inline SpelledName spelledName(NodeID id) { return {origin(id), symbol(text(id))}; }

        static inline bool among(K kind, std::initializer_list<K> choices) {
            return std::find(choices.begin(), choices.end(), kind) != choices.end();
        }

        static inline bool among(std::string_view word, std::initializer_list<std::string_view> choices) {
            return std::find(choices.begin(), choices.end(), word) != choices.end();
        }

        struct Parts {
            ASTLowerer& lower;
            NodeID owner;
            const std::vector<NodeID>& children;
            std::vector<bool> used;

            inline Parts(ASTLowerer& lower, NodeID owner) :
                lower(lower),
                owner(owner),
                children(lower.parsed.nodes[owner].children),
                used(children.size())
            {}

            template<typename Predicate>
            inline std::optional<NodeID> find(Predicate matches) {
                for (std::size_t i = 0; i < children.size(); ++i) {
                    if (used[i] || !matches(children[i])) continue;
                    used[i] = true;
                    return children[i];
                }
                return {};
            }

            template<typename Predicate>
            inline std::vector<NodeID> takeAll(Predicate matches) {
                std::vector<NodeID> result;
                for (std::size_t i = 0; i < children.size(); ++i) {
                    if (used[i] || !matches(children[i])) continue;
                    used[i] = true;
                    result.push_back(children[i]);
                }
                return result;
            }

            inline std::vector<NodeID> takeAll(K kind) {
                return takeAll([&](NodeID id) { return lower.category(id) == kind; });
            }

            inline std::optional<NodeID> take(K kind) {
                return find([&](NodeID id) { return lower.category(id) == kind; });
            }

            inline std::optional<NodeID> token(std::initializer_list<std::string_view> choices) {
                return find([&](NodeID id) { return lower.category(id) == K::Token && among(lower.text(id), choices); });
            }

            inline bool has(std::string_view spelling) {
                return token({spelling}).has_value();
            }

            inline std::optional<AOO::Symbol> keyword(std::initializer_list<std::string_view> choices) {
                if (const auto id = token(choices)) return lower.symbol(lower.text(*id));
                return {};
            }

            inline std::optional<NodeID> anyToken() { return take(K::Token); }

            inline std::optional<NodeID> error() {
                return find([&](NodeID id) { return among(lower.category(id), {K::Missing, K::Error}); });
            }

            inline std::optional<NodeID> type() {
                return find([&](NodeID id) { return lower.isTypeNode(id); });
            }

            inline std::optional<NodeID> expression() {
                return find([&](NodeID id) { return isExpr(lower.category(id)); });
            }

            inline std::optional<NodeID> operand() {
                return find([&](NodeID id) { return isExpr(lower.category(id)) || lower.isTypeNode(id); });
            }

            inline std::optional<NodeID> declaration() {
                return find([&](NodeID id) { return isDecl(lower.category(id)); });
            }

            inline std::optional<NodeID> statement() {
                return find([&](NodeID id) { return isStmt(lower.category(id)) || isDecl(lower.category(id)); });
            }

            inline std::optional<SpelledName> name() {
                const auto id = find([&](NodeID id) {
                    const auto kind = lower.tokenKind(id);
                    return kind == TokenKind::Identifier || kind == TokenKind::CompilerIdentifier;
                });
                if (id) return lower.spelledName(*id);
                return {};
            }

            inline std::vector<SpelledName> names() {
                std::vector<SpelledName> result;
                while (auto name = this->name()) result.push_back(*name);
                return result;
            }

            inline std::optional<SpelledName> receiver() {
                return token({"self"}).transform([this](NodeID id) { return lower.spelledName(id); });
            }

            inline std::optional<SpelledName> label() {
                if (const auto node = take(K::Label)) {
                    Parts labelParts(lower, *node);
                    return labelParts.label();
                }
                const auto id = find([&](NodeID id) { return lower.tokenKind(id) == TokenKind::Label; });
                if (id) return lower.spelledName(*id);
                return {};
            }
        };

        static inline bool isDecl(K kind) {
            return among(
                kind,
                {
                    K::Export,
                    K::TopLevelVisibility,
                    K::ImportDecl,
                    K::ReExport,
                    K::FunctionDecl,
                    K::OperatorDecl,
                    K::VariableDecl,
                    K::FieldDecl,
                    K::FieldRequirement,
                    K::TypeDecl,
                    K::EnumDecl,
                    K::TraitDecl,
                    K::TypeAlias,
                    K::TraitAlias,
                    K::TraitImpl,
                    K::InlineTraitImpl,
                    K::Member,
                    K::VisibilitySection,
                    K::DupDecl,
                    K::Destructor
                }
            );
        }

        static inline bool isStmt(K kind) {
            return among(
                kind,
                {
                    K::Block,
                    K::ExpressionBody,
                    K::ExprStmt,
                    K::ReturnStmt,
                    K::YieldStmt,
                    K::BreakStmt,
                    K::ContinueStmt,
                    K::IfStmt,
                    K::ForStmt,
                    K::Destructuring
                }
            );
        }

        static inline bool isType(K kind) {
            return among(
                kind,
                {
                    K::NamedType,
                    K::BuiltinType,
                    K::GroupedType,
                    K::GroupedTrait,
                    K::PointerType,
                    K::NullableType,
                    K::MutableType,
                    K::ArrayType,
                    K::SliceType,
                    K::ArrayOrSliceType,
                    K::FunctionType,
                    K::ClosureType,
                    K::QualifiedType,
                    K::TypeOf,
                    K::IteratorType,
                    K::RangeType,
                    K::TraitUnion,
                    K::TraitIntersection,
                    K::TraitFoldExpansion
                }
            );
        }

        inline bool isTypeNode(NodeID id) const {
            if (isType(category(id))) return true;
            if (category(id) != K::PackSelection) return false;
            for (const auto child : parsed.nodes[id].children) {
                if (isTypeNode(child)) return true;
            }
            return false;
        }

        static inline bool isExpr(K kind) {
            return among(
                kind,
                {
                    K::NameExpression,
                    K::LiteralExpression,
                    K::GroupedExpression,
                    K::BinaryExpression,
                    K::PrefixExpression,
                    K::PostfixExpression,
                    K::AssignmentExpression,
                    K::ComparisonExpression,
                    K::TraitQueryExpression,
                    K::RangeExpression,
                    K::IterationExpression,
                    K::ConversionExpression,
                    K::CallExpression,
                    K::IndexExpression,
                    K::SliceExpression,
                    K::MemberExpression,
                    K::PathExpression,
                    K::ConstructionExpression,
                    K::FieldInitializerList,
                    K::PositionalInitializerList,
                    K::FormatArgument,
                    K::LambdaExpression,
                    K::IfExpression,
                    K::MatchExpression,
                    K::UnwrapExpression,
                    K::FoldExpansion,
                    K::PackSelection
                }
            );
        }

        template<typename ID, typename Syntax, typename Arena>
        inline ID append(Arena& arena, NodeID cst, Syntax syntax, std::vector<ASTRef> errors = {}) {
            const ID id{arena.size()};
            arena.push_back({origin(cst).source, cst, std::move(syntax), std::move(errors)});
            return id;
        }

        inline std::vector<ASTRef> recovery(Parts& parts, ASTCategory expected) {
            std::vector<ASTRef> errors;
            for (std::size_t i = 0; i < parts.children.size(); ++i) {
                if (parts.used[i]) continue;
                const auto child = parts.children[i];
                if (category(child) == K::Token) continue;
                parts.used[i] = true;
                errors.push_back(errorNode(child, expected, true));
            }
            return errors;
        }

        inline ErrorSyntax errorSyntax(NodeID id) {
            ErrorSyntax result{category(id) == K::Missing, {}, {}};
            if (category(id) == K::Token) result.tokens.push_back(symbol(text(id)));
            for (const auto child : parsed.nodes[id].children) {
                if (category(child) == K::Token) result.tokens.push_back(symbol(text(child)));
                else if (isDecl(category(child))) result.children.emplace_back(declaration(child));
                else if (isStmt(category(child))) result.children.emplace_back(statement(child));
                else if (isType(category(child))) result.children.emplace_back(type(child));
                else if (isExpr(category(child))) result.children.emplace_back(expression(child));
                else result.children.push_back(errorNode(child, ASTCategory::Expr));
            }
            return result;
        }

        inline ASTRef errorNode(NodeID id, ASTCategory expected, bool preserveSyntax = false) {
            ErrorSyntax syntax{false, {}, {}};
            const auto kind = category(id);
            if (preserveSyntax && isTypeNode(id)) syntax.children.emplace_back(type(id));
            else if (preserveSyntax && isExpr(kind)) syntax.children.emplace_back(expression(id));
            else if (preserveSyntax && isStmt(kind)) syntax.children.emplace_back(statement(id));
            else if (preserveSyntax && isDecl(kind)) syntax.children.emplace_back(declaration(id));
            else syntax = errorSyntax(id);
            switch (expected) {
                case ASTCategory::Decl: return append<DeclID>(ast.decls, id, ErrorDecl{std::move(syntax)});
                case ASTCategory::Stmt: return append<StmtID>(ast.stmts, id, ErrorStmt{std::move(syntax)});
                case ASTCategory::Expr: return append<ExprID>(ast.exprs, id, ErrorExpr{std::move(syntax)});
                case ASTCategory::Type: return append<TypeID>(ast.types, id, ErrorType{std::move(syntax)});
                case ASTCategory::Pattern: return append<PatternID>(ast.patterns, id, ErrorPattern{std::move(syntax)});
            }
            std::unreachable();
        }

        inline NodeID fallback(Parts& parts) {
            return parts.error().value_or(parts.owner);
        }

        inline TypeID needType(Parts& parts) {
            if (auto id = parts.type()) return type(*id);
            if (auto id = parts.error()) return std::get<TypeID>(errorNode(*id, ASTCategory::Type));
            return append<TypeID>(ast.types, parts.owner, ErrorType{ErrorSyntax{true, {}, {}}});
        }

        inline ExprID needExpr(Parts& parts) {
            if (auto id = parts.operand()) return expression(*id);
            if (auto id = parts.error()) return std::get<ExprID>(errorNode(*id, ASTCategory::Expr));
            return append<ExprID>(ast.exprs, parts.owner, ErrorExpr{ErrorSyntax{true, {}, {}}});
        }

        inline StmtID needStmt(Parts& parts) {
            if (auto id = parts.statement()) return statement(*id);
            if (auto id = parts.error()) return std::get<StmtID>(errorNode(*id, ASTCategory::Stmt));
            return append<StmtID>(ast.stmts, parts.owner, ErrorStmt{ErrorSyntax{true, {}, {}}});
        }

        inline DeclID needDecl(Parts& parts) {
            if (auto id = parts.declaration()) return declaration(*id);
            if (auto id = parts.error()) return std::get<DeclID>(errorNode(*id, ASTCategory::Decl));
            if (auto id = parts.find([&](NodeID id) { return category(id) != K::Token; })) {
                return std::get<DeclID>(errorNode(*id, ASTCategory::Decl, true));
            }
            return append<DeclID>(ast.decls, parts.owner, ErrorDecl{ErrorSyntax{true, {}, {}}});
        }

        inline TypeOrExpr operand(NodeID id) {
            if (isTypeNode(id)) return type(id);
            return expression(id);
        }

        inline TypeOrExpr needOperand(Parts& parts) {
            if (auto id = parts.operand()) return operand(*id);
            return needExpr(parts);
        }

        inline std::optional<TypeID> optionalType(Parts& parts) {
            if (auto id = parts.type()) return type(*id);
            return {};
        }

        inline std::optional<ExprID> optionalExpr(Parts& parts) {
            if (auto id = parts.operand()) return expression(*id);
            return {};
        }

        inline std::optional<StmtID> optionalStmt(Parts& parts) {
            if (auto id = parts.statement()) return statement(*id);
            return {};
        }

        inline std::optional<Hole> hole(Parts& parts) {
            if (auto id = parts.take(K::Hole)) return Hole{origin(*id)};
            return {};
        }

        inline AOO::Symbol operation(Parts& parts) {
            const auto id = parts.find([&](NodeID id) { return tokenKind(id) == TokenKind::Operator; });
            return symbol(id ? text(*id) : std::string_view{});
        }

        inline std::optional<NodeID> firstElement(const Parts& parts) const {
            if (parts.children.empty()) return {};
            return parts.children.front();
        }

        inline ComptimeArgumentList comptimeArguments(NodeID id) {
            Parts parts(*this, id);
            std::vector<std::variant<ComptimeArgument, ComptimeParameter>> items;
            while (const auto child = parts.find([&](NodeID child) {
                return among(category(child), {K::ComptimeArgument, K::NamedComptimeArgument, K::PackExpansion, K::ComptimeParameter});
            })) {
                if (category(*child) == K::ComptimeParameter) {
                    items.emplace_back(comptimeParameter(*child));
                    continue;
                }
                Parts argument(*this, *child);
                const auto name = category(*child) == K::NamedComptimeArgument ? argument.name() : std::nullopt;
                const bool useDefault = argument.has("auto");
                std::optional<TypeOrExpr> value;
                if (auto item = argument.operand()) value = operand(*item);
                items.emplace_back(ComptimeArgument{
                    origin(*child),
                    name,
                    value,
                    useDefault,
                    category(*child) == K::PackExpansion,
                    recovery(argument, ASTCategory::Expr),
                    argument.label()
                });
            }
            return {origin(id), std::move(items), recovery(parts, ASTCategory::Expr)};
        }

        inline ComptimeParameter comptimeParameter(NodeID id) {
            Parts parts(*this, id);
            const auto category = parts.keyword({"type", "trait", "enum"});
            const auto name = parts.name();
            std::optional<TypeID> constraint;
            if (!category) {
                if (const auto child = parts.operand()) constraint = type(*child);
            }
            const bool pack = parts.has("...");
            std::vector<TypeOrExpr> defaults;
            while (auto child = parts.operand()) defaults.push_back(operand(*child));
            return {
                origin(id),
                name,
                category,
                constraint,
                pack,
                std::move(defaults),
                recovery(parts, ASTCategory::Type)
            };
        }

        inline ComptimeParameterList comptimeParameters(NodeID id) {
            Parts parts(*this, id);
            std::vector<ComptimeParameter> items;
            for (const auto child : parts.takeAll(K::ComptimeParameter)) items.push_back(comptimeParameter(child));
            return {origin(id), std::move(items), recovery(parts, ASTCategory::Decl)};
        }

        inline std::optional<ComptimeArgumentList> optionalComptimeArguments(Parts& parts) {
            if (const auto id = parts.take(K::ComptimeArguments)) return comptimeArguments(*id);
            return {};
        }

        inline std::optional<ComptimeParameterList> optionalComptimeParameters(Parts& parts) {
            if (const auto id = parts.take(K::ComptimeParameters)) return comptimeParameters(*id);
            return {};
        }

        inline Parameters parameters(NodeID id) {
            Parts parts(*this, id);
            std::vector<Parameter> items;
            while (const auto child = parts.find([&](NodeID child) {
                return among(category(child), {K::Parameter, K::Receiver, K::CallableParameter});
            })) {
                Parts parameter(*this, *child);
                const bool receiver = category(*child) == K::Receiver;
                auto name = parameter.name();
                if (receiver) {
                    name = parameter.receiver();
                }
                auto type = receiver ? std::nullopt : std::optional{needType(parameter)};
                const bool transfer = parameter.has("~");
                const bool mutability = parameter.has("!");
                const bool pack = parameter.has("...");
                std::vector<ExprID> defaults;
                while (auto value = optionalExpr(parameter)) defaults.push_back(*value);
                items.push_back({
                    origin(*child),
                    name,
                    type,
                    receiver,
                    transfer,
                    mutability,
                    pack,
                    std::move(defaults),
                    recovery(parameter, ASTCategory::Type)
                });
            }
            return {origin(id), std::move(items), recovery(parts, ASTCategory::Type)};
        }

        inline Parameters requiredParameters(Parts& parts, K kind = K::Parameters) {
            if (auto id = parts.take(kind)) return parameters(*id);
            const auto at = fallback(parts);
            return {origin(at), {}, {errorNode(at, ASTCategory::Type)}};
        }

        inline OperatorName operatorName(Parts& parts, std::optional<TypeID> conversion = {}) {
            std::string spelling;
            while (auto token = parts.token({
                "+",
                "-",
                "*",
                "/",
                "%",
                "++",
                "--",
                "<<",
                ">>",
                "|",
                "&",
                "^",
                "!",
                "==",
                "<",
                ">",
                "[",
                "]",
                "..",
                "in",
                "if"
            })) {
                spelling += text(*token);
            }
            std::optional<AOO::Symbol> name;
            if (!spelling.empty()) name = symbol(spelling);
            return {origin(parts.owner), name, conversion, {}};
        }

        inline PathSegment pathSegment(Parts& parts) {
            auto name = parts.name();
            if (!name) {
                if (auto token = parts.token({"type", "trait", "enum", "module"})) name = spelledName(*token);
            }
            std::optional<OperatorName> operation;
            if (auto syntax = parts.take(K::OperatorName)) {
                Parts op(*this, *syntax);
                operation = operatorName(op, optionalType(op));
                operation->errors = recovery(op, ASTCategory::Expr);
            }
            return {name, optionalComptimeArguments(parts), std::move(operation)};
        }

        inline TypeID type(NodeID id) {
            Parts parts(*this, id);
            auto store = [&](auto item) {
                return append<TypeID>(ast.types, id, std::move(item), recovery(parts, ASTCategory::Type));
            };

            switch (category(id)) {
                case K::NamedType: {
                    auto name = parts.name();
                    auto cRoot = parts.token({"\"C\""});
                    if (cRoot) name = spelledName(*cRoot);
                    else if (auto root = parts.token({"module"})) name = spelledName(*root);
                    return store(NamedType{name, cRoot.has_value(), optionalComptimeArguments(parts)});
                }
                case K::BuiltinType:
                    return store(BuiltinType{symbol(parts.anyToken().transform([this](NodeID leaf) { return text(leaf); }).value_or(""))});
                case K::GroupedType:
                case K::GroupedTrait: {
                    const auto child = parts.operand();
                    const auto grouped = child ? type(*child) : needType(parts);
                    return store(GroupType{grouped, category(id) == K::GroupedTrait});
                }
                case K::PointerType:
                case K::NullableType:
                case K::MutableType: {
                    const auto base = needOperand(parts);
                    return store(QualifierType{base, operation(parts)});
                }
                case K::ArrayOrSliceType:
                case K::ArrayType:
                case K::SliceType: {
                    const auto base = needOperand(parts);
                    const auto infer = parts.has("auto");
                    const auto length = optionalExpr(parts);
                    if (category(id) == K::SliceType || (category(id) == K::ArrayOrSliceType && !length && !infer)) {
                        return store(SliceType{base});
                    }
                    return store(ArrayType{base, length, infer});
                }
                case K::FunctionType: {
                    const auto result = needType(parts);
                    return store(FunctionType{result, requiredParameters(parts, K::CallableParameters)});
                }
                case K::ClosureType: {
                    std::vector<TypeID> captures;
                    while (auto child = parts.type()) captures.push_back(type(*child));
                    TypeID result = captures.empty() ? needType(parts) : captures.back();
                    if (!captures.empty()) captures.pop_back();
                    return store(ClosureType{std::move(captures), result, requiredParameters(parts, K::CallableParameters)});
                }
                case K::QualifiedType: {
                    const auto base = needType(parts);
                    return store(PathType{base, pathSegment(parts)});
                }
                case K::TypeOf:
                    return store(TypeOf{needExpr(parts)});
                case K::IteratorType: {
                    const auto yielded = needOperand(parts);
                    return store(IteratorType{yielded, needType(parts)});
                }
                case K::RangeType: {
                    const auto first = firstElement(parts);
                    const auto lower = first && category(*first) == K::Missing ?
                        std::get<TypeID>(errorNode(*parts.take(K::Missing), ASTCategory::Type))
                        : needType(parts);
                    const auto inclusive = parts.has("..=");
                    return store(RangeType{lower, inclusive, needType(parts)});
                }
                case K::TraitUnion:
                case K::TraitIntersection: {
                    auto read = [&] {
                        if (auto child = parts.operand()) return type(*child);
                        return needType(parts);
                    };
                    const auto left = read();
                    const auto op = operation(parts);
                    return store(TraitCombinationType{left, op, read()});
                }
                case K::PackSelection: {
                    const auto base = needType(parts);
                    auto& node = ast.types[base.index];
                    node.selection = parts.label();
                    return base;
                }
                case K::TraitFoldExpansion: {
                    const auto base = needType(parts);
                    const auto op = parts.find([&](NodeID child) { return tokenKind(child) == TokenKind::Operator && text(child) != "..."; });
                    return store(TraitFoldType{base, symbol(op ? text(*op) : ""), op.transform([&](NodeID child) { return origin(child); }), parts.label()});
                }
                default:
                    return append<TypeID>(ast.types, id, ErrorType{errorSyntax(id)});
            }
        }

        inline Arguments argumentList(NodeID id) {
            Parts parts(*this, id);
            std::vector<Argument> items;
            const auto children = parts.takeAll([&](NodeID child) {
                return among(category(child), {K::Argument, K::NamedArgument, K::FormatArgument, K::PackExpansion});
            });
            items.reserve(children.size());
            for (const auto child : children) {
                const auto kind = category(child);
                if (kind == K::FormatArgument) {
                    items.push_back({origin(child), {}, expression(child), false, false, {}});
                    continue;
                }
                Parts argument(*this, child);
                const auto name = kind == K::NamedArgument ? argument.name() : std::nullopt;
                const auto useDefault = argument.has("auto");
                items.push_back({
                    origin(child),
                    name,
                    optionalExpr(argument),
                    useDefault,
                    kind == K::PackExpansion,
                    recovery(argument, ASTCategory::Expr),
                    argument.label()
                });
            }
            return {origin(id), std::move(items), recovery(parts, ASTCategory::Expr)};
        }

        inline InitializerExpr initializers(Parts& parts, bool named) {
            const auto marker = hole(parts);
            std::vector<InitializerItem> items;
            while (const auto child = parts.find([&](NodeID child) {
                return among(
                    category(child),
                    {
                        K::FieldInitializer,
                        K::PositionalInitializer,
                        K::RepeatInitializer,
                        K::Spread,
                        K::PackExpansion
                    }
                );
            })) {
                Parts item(*this, *child);
                const auto kind = category(*child);
                const auto field = kind == K::FieldInitializer ? item.name() : std::nullopt;
                const bool useDefault = item.has("auto");
                const auto value = optionalExpr(item);
                const auto repeat = kind == K::RepeatInitializer ? optionalExpr(item) : std::nullopt;
                items.push_back({
                    origin(*child),
                    field,
                    value,
                    repeat,
                    useDefault,
                    kind == K::Spread,
                    kind == K::PackExpansion,
                    recovery(item, ASTCategory::Expr),
                    item.label()
                });
            }
            return {named, marker, std::move(items)};
        }

        inline FormatExpr formatted(Parts& parts) {
            std::vector<std::variant<FormatText, Interpolation>> pieces;
            const auto opening = parts.find([&](NodeID id) { return tokenKind(id) == TokenKind::FormatStart; });
            while (const auto child = parts.find([&](NodeID child) {
                return among(category(child), {K::FormatText, K::Interpolation});
            })) {
                Parts piece(*this, *child);
                if (category(*child) == K::FormatText) {
                    const auto token = piece.anyToken();
                    pieces.emplace_back(FormatText{
                        origin(*child),
                        symbol(token ? text(*token) : ""),
                        recovery(piece, ASTCategory::Expr)
                    });
                }
                else {
                    const auto value = needExpr(piece);
                    pieces.emplace_back(Interpolation{origin(*child), value, recovery(piece, ASTCategory::Expr)});
                }
            }
            return {symbol(opening ? text(*opening) : ""), std::move(pieces)};
        }

        inline CaptureList captureList(NodeID id) {
            Parts parts(*this, id);
            std::vector<Capture> items;
            while (auto child = parts.take(K::Capture)) {
                Parts capture(*this, *child);
                const auto name = capture.name();
                const auto type = optionalType(capture);
                const auto value = optionalExpr(capture);
                items.push_back({origin(*child), name, type, value, recovery(capture, ASTCategory::Expr)});
            }
            return {origin(id), std::move(items), recovery(parts, ASTCategory::Expr)};
        }

        inline ExpressionBodyStmt expressionBody(Parts& parts) {
            return {needExpr(parts)};
        }

        inline BodySyntax bodySyntax(Parts& parts) {
            const auto child = parts.find([&](NodeID child) {
                const auto kind = category(child);
                return isExpr(kind) || isType(kind) || isStmt(kind);
            });
            if (!child) return needStmt(parts);
            if (isStmt(category(*child))) return statement(*child);
            return expression(*child);
        }

        inline ConditionHead conditionHead(Parts& owner) {
            const auto head = owner.find([&](NodeID id) { return among(category(id), {K::IfHead, K::UnwrapHead}); });
            if (!head) {
                const auto at = fallback(owner);
                return {origin(at), {}, {}, std::get<ExprID>(errorNode(at, ASTCategory::Expr)), {}};
            }
            return lowerConditionHead(*head);
        }

        inline ConditionHead lowerConditionHead(NodeID head) {
            Parts parts(*this, head);
            auto type = optionalType(parts);
            auto name = parts.name();
            auto condition = needExpr(parts);
            return {origin(head), name, type, condition, recovery(parts, ASTCategory::Expr)};
        }

        inline MatchBody matchBody(NodeID id) {
            Parts parts(*this, id);
            std::vector<MatchArm> arms;
            while (auto child = parts.take(K::MatchArm)) {
                Parts arm(*this, *child);
                std::vector<PatternID> patterns;
                const bool otherwise = arm.has("else");
                const auto arrow = arm.token({"=>"});
                const auto stop = arrow ? origin(*arrow).source.begin : origin(*child).source.end;
                while (const auto pattern = arm.find([&](NodeID candidate) {
                    auto kind = category(candidate);
                    return (isExpr(kind) || isType(kind) || among(kind, {K::Missing, K::Error}))
                        && origin(candidate).source.begin < stop;
                })) {
                    if (among(category(*pattern), {K::Missing, K::Error})) {
                        patterns.push_back(std::get<PatternID>(errorNode(*pattern, ASTCategory::Pattern)));
                    }
                    else {
                        const auto expr = expression(*pattern);
                        patterns.push_back(append<PatternID>(ast.patterns, *pattern, OperandPattern{expr}));
                    }
                }
                auto body = bodySyntax(arm);
                arms.push_back({origin(*child), std::move(patterns), otherwise, body, recovery(arm, ASTCategory::Pattern)});
            }
            return {origin(id), std::move(arms), recovery(parts, ASTCategory::Pattern)};
        }

        inline UnwrapHandler unwrapHandler(NodeID id) {
            Parts parts(*this, id);
            auto action = parts.keyword({"return", "break", "continue", "match"});
            auto label = parts.label();
            auto value = optionalExpr(parts);
            std::optional<MatchBody> match;
            if (auto child = parts.take(K::MatchBody)) match = matchBody(*child);
            auto block = optionalStmt(parts);
            return {origin(id), action, label, value, std::move(match), block, recovery(parts, ASTCategory::Expr)};
        }

        inline ExprID expression(NodeID id) {
            if (isTypeNode(id)) {
                return append<ExprID>(ast.exprs, id, TypeOperandExpr{type(id)});
            }
            Parts parts(*this, id);
            auto store = [&](auto item) {
                return append<ExprID>(ast.exprs, id, std::move(item), recovery(parts, ASTCategory::Expr));
            };
            switch (category(id)) {
                case K::NameExpression: {
                    const auto token = parts.anyToken();
                    const bool cRoot = token && text(*token) == "\"C\"";
                    const bool compiler = token && tokenKind(*token) == TokenKind::CompilerIdentifier;
                    return store(NameExpr{
                        token.transform([this](NodeID leaf) { return spelledName(leaf); }),
                        compiler,
                        cRoot,
                        optionalComptimeArguments(parts)
                    });
                }
                case K::LiteralExpression: {
                    const auto token = parts.anyToken();
                    return store(LiteralExpr{token ? tokenKind(*token) : TokenKind::Invalid, symbol(token ? text(*token) : "")});
                }
                case K::GroupedExpression:
                    return store(GroupExpr{needExpr(parts)});
                case K::BinaryExpression: {
                    const auto left = needExpr(parts);
                    const auto op = operation(parts);
                    return store(BinaryExpr{left, op, needExpr(parts)});
                }
                case K::AssignmentExpression: {
                    const auto left = needExpr(parts);
                    const auto transfer = parts.keyword({":="});
                    const auto op = transfer ? *transfer : operation(parts);
                    return store(AssignmentExpr{left, op, needExpr(parts)});
                }
                case K::ComparisonExpression: {
                    const auto left = needOperand(parts);
                    const auto op = operation(parts);
                    return store(ComparisonExpr{left, op, needOperand(parts)});
                }
                case K::TraitQueryExpression: {
                    const auto trait = needOperand(parts);
                    return store(TraitQueryExpr{trait, needOperand(parts)});
                }
                case K::RangeExpression: {
                    const auto first = firstElement(parts);
                    const auto hasStart = first && (isExpr(category(*first)) || isType(category(*first)));
                    const auto lower = hasStart ? optionalExpr(parts) : std::nullopt;
                    const auto inclusive = parts.has("..=");
                    return store(RangeExpr{lower, inclusive, optionalExpr(parts)});
                }
                case K::PrefixExpression: {
                    const auto token = parts.anyToken();
                    return store(PrefixExpr{symbol(token ? text(*token) : ""), needExpr(parts)});
                }
                case K::PostfixExpression: {
                    const auto base = needExpr(parts);
                    return store(PostfixExpr{base, operation(parts)});
                }
                case K::IterationExpression:
                    return store(IterationExpr{needExpr(parts)});
                case K::ConversionExpression: {
                    const auto base = needExpr(parts);
                    return store(ConversionExpr{base, needType(parts)});
                }
                case K::CallExpression: {
                    const auto callee = needExpr(parts);
                    if (auto args = parts.take(K::Arguments)) return store(CallExpr{callee, argumentList(*args)});
                    const auto at = fallback(parts);
                    return store(CallExpr{callee, {origin(at), {}, {errorNode(at, ASTCategory::Expr)}}});
                }
                case K::SliceExpression:
                case K::IndexExpression: {
                    const auto base = needExpr(parts);
                    return store(IndexExpr{base, needExpr(parts), category(id) == K::SliceExpression});
                }
                case K::MemberExpression: {
                    const auto base = needExpr(parts);
                    const auto pointer = parts.has("->");
                    const auto handle = optionalExpr(parts);
                    return store(MemberExpr{base, pointer, pathSegment(parts), handle});
                }
                case K::PathExpression: {
                    const auto base = needOperand(parts);
                    return store(PathExpr{base, pathSegment(parts)});
                }
                case K::ConstructionExpression: {
                    const auto constructor = needOperand(parts);
                    return store(ConstructionExpr{constructor, needExpr(parts)});
                }
                case K::FieldInitializerList:
                case K::PositionalInitializerList:
                    return store(initializers(parts, category(id) == K::FieldInitializerList));
                case K::FormatArgument:
                    return store(formatted(parts));
                case K::LambdaExpression: {
                    const auto captures = parts.take(K::CaptureList);
                    const auto types = needType(parts);
                    auto params = requiredParameters(parts);
                    auto body = bodySyntax(parts);
                    return store(LambdaExpr{
                        captures ? captureList(*captures) : CaptureList{origin(id), {}, {}},
                        types,
                        std::move(params),
                        body
                    });
                }
                case K::IfExpression: {
                    const auto label = parts.label();
                    const auto parenthesized = parts.has("(");
                    auto head = conditionHead(parts);
                    auto thenBranch = bodySyntax(parts);
                    auto otherwise = bodySyntax(parts);
                    return store(IfExpr{label, parenthesized, std::move(head), thenBranch, otherwise});
                }
                case K::MatchExpression: {
                    const auto label = parts.label();
                    const auto scrutinee = needExpr(parts);
                    const auto body = parts.take(K::MatchBody);
                    return store(MatchExpr{label, scrutinee, body ? matchBody(*body) : MatchBody{origin(id), {}, {}}});
                }
                case K::UnwrapExpression: {
                    const auto base = needExpr(parts);
                    const auto handler = parts.take(K::UnwrapHandler);
                    return store(UnwrapExpr{base, handler ? unwrapHandler(*handler) : UnwrapHandler{origin(id), {}, {}, {}, {}, {}, {}}});
                }
                case K::PackSelection: {
                    const auto base = needExpr(parts);
                    auto& node = ast.exprs[base.index];
                    node.selection = parts.label();
                    return base;
                }
                case K::FoldExpansion: {
                    const auto base = needOperand(parts);
                    const auto op = parts.find([&](NodeID child) { return tokenKind(child) == TokenKind::Operator && text(child) != "..."; });
                    return store(FoldExpr{base, symbol(op ? text(*op) : ""), op.transform([&](NodeID child) { return origin(child); }), parts.label()});
                }
                default:
                    return append<ExprID>(ast.exprs, id, ErrorExpr{errorSyntax(id)});
            }
        }

        inline ForHead forHead(NodeID id) {
            Parts parts(*this, id);
            switch (category(id)) {
                case K::CStyleForHead: {
                    const auto separator = parts.token({";"});
                    const auto before = separator ? origin(*separator).source.begin : origin(id).source.end;
                    std::optional<std::variant<DeclID, ExprID>> initializer;
                    const auto first = parts.find([&](NodeID child) {
                        return (isDecl(category(child)) || isExpr(category(child)) || isType(category(child)))
                            && origin(child).source.begin < before;
                    });
                    if (first) {
                        if (isDecl(category(*first))) initializer = declaration(*first);
                        else initializer = expression(*first);
                    }
                    const auto secondSeparator = parts.token({";"});
                    const auto endCondition = secondSeparator ? origin(*secondSeparator).source.begin : origin(id).source.end;
                    const auto conditionChild = parts.find([&](NodeID child) {
                        return (isExpr(category(child)) || isType(category(child))) && origin(child).source.begin <= endCondition;
                    });
                    const auto condition = conditionChild ?
                        expression(*conditionChild)
                        : std::get<ExprID>(errorNode(fallback(parts), ASTCategory::Expr));
                    const auto step = optionalExpr(parts);
                    return CStyleFor{origin(id), initializer, condition, step, recovery(parts, ASTCategory::Expr)};
                }
                case K::IteratorForHead: {
                    auto type = optionalType(parts);
                    auto category = parts.keyword({"type", "trait", "enum"});
                    auto name = parts.name();
                    auto value = needExpr(parts);
                    return IteratorFor{origin(id), type, category, name, value, recovery(parts, ASTCategory::Expr)};
                }
                case K::IfHead:
                case K::UnwrapHead:
                    return lowerConditionHead(id);
                default: {
                    const auto value = needExpr(parts);
                    return RangeFor{origin(id), value, recovery(parts, ASTCategory::Expr)};
                }
            }
        }

        inline StmtID statement(NodeID id) {
            if (isDecl(category(id))) {
                return append<StmtID>(ast.stmts, id, DeclarationStmt{declaration(id)});
            }
            Parts parts(*this, id);
            auto store = [&](auto item) {
                return append<StmtID>(ast.stmts, id, std::move(item), recovery(parts, ASTCategory::Stmt));
            };
            switch (category(id)) {
                case K::Block: {
                    const auto marker = hole(parts);
                    std::vector<StmtID> statements;
                    const auto children = parts.takeAll([&](NodeID child) {
                        return isDecl(category(child))
                            || isStmt(category(child))
                            || among(category(child), {K::Error, K::Missing});
                    });
                    statements.reserve(children.size());
                    for (const auto child : children) statements.push_back(statement(child));
                    return store(BlockStmt{std::move(statements), marker});
                }
                case K::ExpressionBody:
                    return store(expressionBody(parts));
                case K::ExprStmt:
                    return store(ExpressionStmt{needExpr(parts)});
                case K::ReturnStmt:
                    return store(ReturnStmt{optionalExpr(parts)});
                case K::YieldStmt:
                    return store(YieldStmt{optionalExpr(parts)});
                case K::BreakStmt:
                    return store(BreakStmt{parts.label(), optionalExpr(parts)});
                case K::ContinueStmt:
                    return store(ContinueStmt{parts.label()});
                case K::IfStmt: {
                    const auto label = parts.label();
                    const auto parenthesized = parts.has("(");
                    auto head = conditionHead(parts);
                    const auto thenBranch = needStmt(parts);
                    return store(IfStmt{label, parenthesized, std::move(head), thenBranch, optionalStmt(parts)});
                }
                case K::ForStmt: {
                    const auto label = parts.label();
                    std::optional<ForHead> head;
                    bool parenthesized = false;
                    if (const auto node = parts.find([&](NodeID child) {
                        return among(category(child), {K::CStyleForHead, K::IteratorForHead, K::RangeForHead, K::IfHead, K::UnwrapHead});
                    })) {
                        Parts headParts(*this, *node);
                        parenthesized = headParts.has("(");
                        head = forHead(*node);
                    }
                    return store(ForStmt{label, parenthesized, std::move(head), needStmt(parts)});
                }
                case K::Destructuring: {
                    const bool positional = parts.has("[");
                    const bool mutability = parts.has("!");
                    std::vector<DestructuringStmt::Binding> bindings;
                    for (const auto child : parts.takeAll([&](NodeID node) {
                        return category(node) == K::AliasedBinding || tokenKind(node) == TokenKind::Identifier || (category(node) == K::Token && text(node) == "void");
                    })) {
                        if (category(child) == K::AliasedBinding) {
                            Parts alias(*this, child);
                            const auto name = alias.name().value();
                            const auto field = alias.name();
                            bindings.emplace_back(AliasedBinding{name, field, recovery(alias, ASTCategory::Expr)});
                        }
                        else if (tokenKind(child) == TokenKind::Identifier) bindings.emplace_back(spelledName(child));
                        else bindings.emplace_back(SkippedBinding{origin(child)});
                    }
                    return store(DestructuringStmt{positional, mutability, std::move(bindings), needExpr(parts)});
                }
                default:
                    return append<StmtID>(ast.stmts, id, ErrorStmt{errorSyntax(id)});
            }
        }

        inline std::optional<DeclarationCondition> declarationCondition(Parts& owner) {
            const auto id = owner.take(K::DeclCondition);
            if (!id) return {};
            Parts parts(*this, *id);
            const auto condition = needExpr(parts);
            return DeclarationCondition{origin(*id), condition, recovery(parts, ASTCategory::Expr)};
        }

        inline std::optional<VoidContracts> voidContracts(Parts& owner) {
            const auto id = owner.take(K::VoidContracts);
            if (!id) return {};
            Parts parts(*this, *id);
            std::vector<PartialVoid> items;
            while (const auto entry = parts.take(K::PartialVoid)) {
                Parts contract(*this, *entry);
                std::vector<SpelledName> path;
                if (const auto self = contract.token({"self"})) path.push_back(spelledName(*self));
                while (auto name = contract.name()) path.push_back(*name);
                items.push_back({origin(*entry), std::move(path), recovery(contract, ASTCategory::Decl)});
            }
            return VoidContracts{origin(*id), std::move(items), recovery(parts, ASTCategory::Decl)};
        }

        inline DeclarationBody declarationBody(Parts& owner) {
            const auto id = owner.take(K::MemberBody);
            if (!id) return {origin(owner.owner), false, {}, {}, {}};
            Parts parts(*this, *id);
            const bool positional = parts.has("[");
            const auto marker = hole(parts);
            std::vector<DeclID> members;
            while (const auto member = parts.declaration()) members.push_back(declaration(*member));
            return {origin(*id), positional, marker, std::move(members), recovery(parts, ASTCategory::Decl)};
        }

        inline Variant enumVariant(NodeID id) {
            Parts parts(*this, id);
            const auto name = parts.name();
            const auto payload = parts.has("(") ? std::optional{needType(parts)} : std::nullopt;
            const auto tag = parts.has("=") ? std::optional{needExpr(parts)} : std::nullopt;
            return {origin(id), name, payload, tag, recovery(parts, ASTCategory::Decl)};
        }

        inline EnumBody enumBody(Parts& owner) {
            const auto id = owner.take(K::EnumBody);
            if (!id) return {origin(owner.owner), {}, {}, {}, {}};
            Parts parts(*this, *id);
            const auto marker = hole(parts);
            std::vector<std::variant<Variant, FailureSection>> variants;
            while (const auto entry = parts.find([&](NodeID child) {
                return among(category(child), {K::VariantDecl, K::FailureSection});
            })) {
                if (category(*entry) == K::VariantDecl) variants.emplace_back(enumVariant(*entry));
                else variants.emplace_back(FailureSection{origin(*entry)});
            }
            std::vector<DeclID> members;
            while (const auto member = parts.declaration()) members.push_back(declaration(*member));
            return {origin(*id), marker, std::move(variants), std::move(members), recovery(parts, ASTCategory::Decl)};
        }

        inline ImportBranch importBranch(NodeID id) {
            Parts parts(*this, id);
            const auto at = origin(id);
            switch (category(id)) {
                case K::ImportBranch: {
                    const auto name = importPathAndAlias(parts);
                    auto children = importChildren(parts);
                    return {ImportName{at, name.path, name.alias, std::move(children), recovery(parts, ASTCategory::Decl)}};
                }
                case K::ImportList: {
                    auto branches = importChildren(parts);
                    return {ImportGroup{at, std::move(branches), recovery(parts, ASTCategory::Decl)}};
                }
                case K::ImportWildcard: {
                    const bool recursive = parts.has("*") && parts.has("*");
                    return {ImportWildcard{at, recursive, recovery(parts, ASTCategory::Decl)}};
                }
                default:
                    return {std::get<DeclID>(errorNode(id, ASTCategory::Decl))};
            }
        }

        inline std::vector<ImportBranch> importChildren(Parts& parts) {
            std::vector<ImportBranch> result;
            while (const auto child = parts.find([&](NodeID id) {
                return among(category(id), {K::ImportBranch, K::ImportList, K::ImportWildcard});
            })) {
                result.push_back(importBranch(*child));
            }
            return result;
        }

        struct ImportPathAndAlias {
            std::vector<SpelledName> path;
            std::optional<SpelledName> alias;
        };

        inline ImportPathAndAlias importPathAndAlias(Parts& parts) {
            auto names = parts.names();
            std::optional<SpelledName> alias;
            if (const auto as = parts.token({"as"})) {
                if (!names.empty() && names.back().at.source.begin > origin(*as).source.begin) {
                    alias = names.back();
                    names.pop_back();
                }
            }
            return {std::move(names), alias};
        }

        inline ImportDecl importDecl(Parts& parts) {
            const bool module = parts.has("module");
            const bool fromC = parts.has("\"C\"");
            const bool reexport = category(parts.owner) == K::ReExport;
            auto names = importPathAndAlias(parts);
            std::optional<ImportBranch> tail;
            if (const auto branch = parts.find([&](NodeID id) {
                return among(category(id), {K::ImportBranch, K::ImportList, K::ImportWildcard});
            })) {
                tail = importBranch(*branch);
            }
            return {module, reexport, fromC, std::move(names.path), names.alias, std::move(tail)};
        }

        inline Declarator declarator(NodeID id) {
            Parts parts(*this, id);
            const auto name = parts.name();
            auto parameters = optionalComptimeParameters(parts);
            auto op = parts.keyword({"=", ":="});
            if (!op) {
                // A direct braced declarator has no other initializer operator token.
                for (const auto child : parts.children) {
                    if (category(child) == K::FieldInitializerList) {
                        op = symbol("{");
                        break;
                    }
                }
            }
            const auto initializer = needExpr(parts);
            return {origin(id), name, std::move(parameters), op, initializer, recovery(parts, ASTCategory::Decl)};
        }

        inline std::vector<FieldBinding> fieldBindings(Parts& parts) {
            std::vector<FieldBinding> fields;
            for (std::size_t i = 0; i < parts.children.size(); ++i) {
                if (parts.used[i]) continue;
                const auto id = parts.children[i];
                if (tokenKind(id) == TokenKind::Identifier) {
                    fields.push_back({{origin(id).source, parts.owner}, spelledName(id), {}});
                    parts.used[i] = true;
                }
                else if (!fields.empty() && (isExpr(category(id)) || isType(category(id)))) {
                    auto& current = fields.back();
                    current.initializer = expression(id);
                    current.at.source = unite(current.at.source, origin(id).source);
                    parts.used[i] = true;
                }
            }
            return fields;
        }

        inline std::vector<PathSegment> traitReference(Parts& parts) {
            std::vector<PathSegment> segments;
            for (std::size_t i = 0; i < parts.children.size(); ++i) {
                if (parts.used[i]) continue;
                const auto id = parts.children[i];
                if (category(id) == K::Token && text(id) == "in") break;
                if (tokenKind(id) != TokenKind::Identifier && !(segments.empty() && category(id) == K::Token && text(id) == "module")) continue;
                PathSegment segment{spelledName(id), {}, {}};
                parts.used[i] = true;
                if (i + 1 < parts.children.size() && category(parts.children[i + 1]) == K::ComptimeArguments) {
                    ++i;
                    segment.arguments = comptimeArguments(parts.children[i]);
                    parts.used[i] = true;
                }
                segments.push_back(std::move(segment));
            }
            return segments;
        }

        inline std::optional<TypeID> optionalTraitType(Parts& parts) {
            if (const auto id = parts.find([&](NodeID child) {
                return isType(category(child)) || category(child) == K::FoldExpansion;
            })) {
                return type(*id);
            }
            return {};
        }

        inline std::optional<TypeID> operatorType(Parts& parts, bool conversion) {
            bool afterOp = false;
            if (const auto id = parts.find([&](NodeID child) {
                if (category(child) == K::Token && text(child) == "op") afterOp = true;
                return afterOp == conversion && isType(category(child));
            })) {
                return type(*id);
            }
            return {};
        }

        inline DeclID declaration(NodeID id) {
            Parts parts(*this, id);
            const auto appendDecl = [&](DeclSyntax syntax) {
                return append<DeclID>(ast.decls, id, std::move(syntax), recovery(parts, ASTCategory::Decl));
            };
            switch (category(id)) {
                case K::TopLevelVisibility:
                    return appendDecl(TopLevelVisibilityDecl{parts.keyword({"public", "private"}), needDecl(parts)});
                case K::Export:
                    return appendDecl(ExportDecl{parts.has("\"C\""), needDecl(parts)});
                case K::ImportDecl:
                case K::ReExport:
                    return appendDecl(importDecl(parts));
                case K::FunctionDecl: {
                    FunctionDecl function{
                        needType(parts),
                        parts.name(),
                        optionalComptimeParameters(parts),
                        requiredParameters(parts),
                        voidContracts(parts),
                        declarationCondition(parts),
                        {}
                    };
                    function.bodyExpressions.first = ast.exprs.size();
                    function.body = optionalStmt(parts);
                    function.bodyExpressions.second = ast.exprs.size();
                    return appendDecl(std::move(function));
                }
                case K::OperatorDecl: {
                    const auto result = operatorType(parts, false);
                    const auto conversion = operatorType(parts, true);
                    return appendDecl(OperatorDecl{
                        result,
                        operatorName(parts, conversion),
                        optionalComptimeParameters(parts),
                        requiredParameters(parts),
                        declarationCondition(parts),
                        optionalStmt(parts)
                    });
                }
                case K::VariableDecl: {
                    const auto variableType = needType(parts);
                    std::vector<Declarator> bindings;
                    for (const auto child : parts.takeAll(K::Declarator)) bindings.push_back(declarator(child));
                    return appendDecl(VariableDecl{variableType, std::move(bindings)});
                }
                case K::FieldDecl:
                    return appendDecl(FieldDecl{needType(parts), fieldBindings(parts)});
                case K::FieldRequirement:
                    return appendDecl(FieldRequirementDecl{needType(parts), parts.name()});
                case K::TypeDecl:
                    return appendDecl(TypeDecl{
                        parts.name(),
                        optionalComptimeParameters(parts),
                        declarationCondition(parts),
                        declarationBody(parts)
                    });
                case K::EnumDecl: {
                    const auto name = parts.name();
                    auto parameters = optionalComptimeParameters(parts);
                    auto condition = declarationCondition(parts);
                    // Consume the types in source order even during recovery.
                    std::optional<TypeID> tagType, trait;
                    for (auto child : parts.children) {
                        if (category(child) != K::Token) continue;
                        if (text(child) == "as") tagType = optionalType(parts);
                        if (text(child) == "for") trait = optionalTraitType(parts);
                    }
                    return appendDecl(EnumDecl{name, std::move(parameters), std::move(condition), trait, tagType, enumBody(parts)});
                }
                case K::TraitDecl:
                    return appendDecl(TraitDecl{parts.name(), optionalComptimeParameters(parts), declarationBody(parts)});
                case K::TypeAlias:
                case K::TraitAlias: {
                    const bool trait = category(id) == K::TraitAlias;
                    const auto name = parts.name();
                    auto parameters = optionalComptimeParameters(parts);
                    const auto target = trait ? optionalTraitType(parts) : optionalType(parts);
                    return appendDecl(AliasDecl{trait, name, std::move(parameters), target ? *target : needType(parts)});
                }
                case K::TraitImpl:
                case K::InlineTraitImpl: {
                    const bool nested = category(id) == K::InlineTraitImpl;
                    auto trait = traitReference(parts);
                    const auto target = nested ? std::nullopt : std::optional{needType(parts)};
                    return appendDecl(TraitImplementationDecl{
                        nested,
                        std::move(trait),
                        target,
                        declarationCondition(parts),
                        declarationBody(parts)
                    });
                }
                case K::Member:
                    return appendDecl(MemberDecl{parts.keyword({"public", "private"}), needDecl(parts)});
                case K::VisibilitySection:
                    return appendDecl(VisibilityDecl{parts.keyword({"public", "private"})});
                case K::DupDecl:
                    return appendDecl(DupDecl{
                        parts.keyword({"auto", "void"}),
                        declarationCondition(parts),
                        parts.keyword({"public", "private"})
                    });
                case K::Destructor:
                    return appendDecl(DestructorDecl{
                        parts.receiver(),
                        parts.has("!"),
                        needStmt(parts),
                        parts.keyword({"public", "private"})
                    });
                default:
                    return std::get<DeclID>(errorNode(id, ASTCategory::Decl, true));
            }
        }
    };
} // namespace AOO::detail