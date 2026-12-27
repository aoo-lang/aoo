#pragma once

#include <algorithm>
#include <cstddef>
#include <initializer_list>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include "ast.hpp"
#include "cst.hpp"
#include "source.hpp"

namespace AOO::Frontend::detail {
    struct ASTNodes {
        inline ASTNodes(const SourceFile& source, const LexResult& lexed, const ParseResult& parsed, Interner& interner) :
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

    protected:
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

        inline Frontend::Symbol symbol(std::string_view spelling) { return interner.intern(spelling); }

        inline SpelledName spelledName(NodeID id) { return {origin(id), symbol(text(id))}; }

        static inline bool among(K kind, std::initializer_list<K> choices) {
            return std::find(choices.begin(), choices.end(), kind) != choices.end();
        }

        static inline bool among(std::string_view word, std::initializer_list<std::string_view> choices) {
            return std::find(choices.begin(), choices.end(), word) != choices.end();
        }

        struct Parts {
            ASTNodes& lower;
            NodeID owner;
            const std::vector<NodeID>& children;
            std::vector<bool> used;
            inline Parts(ASTNodes& lower, NodeID owner) :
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

            inline std::optional<Frontend::Symbol> keyword(std::initializer_list<std::string_view> choices) {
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
                    K::ExpansionStmt,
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
                    K::ImplementationParameterType,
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

        inline NodeID fallback(Parts& parts) {
            return parts.error().value_or(parts.owner);
        }

        inline std::optional<Hole> hole(Parts& parts) {
            if (auto id = parts.take(K::Hole)) return Hole{origin(*id)};
            return {};
        }

        inline Frontend::Symbol operation(Parts& parts) {
            const auto id = parts.find([&](NodeID id) { return tokenKind(id) == TokenKind::Operator; });
            return symbol(id ? text(*id) : std::string_view{});
        }

        inline std::optional<NodeID> firstElement(const Parts& parts) const {
            if (parts.children.empty()) return {};
            return parts.children.front();
        }

        struct ImportPathAndAlias {
            std::vector<SpelledName> path;
            std::optional<SpelledName> alias;
        };
    };
} // namespace AOO::Frontend::detail