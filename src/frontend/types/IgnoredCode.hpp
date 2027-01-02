#pragma once

#include "resolve/NameIndex.hpp"
#include "syntax/CompilerIdentifiers.hpp"
#include "syntax/cst.hpp"
#include "semanticTypes.hpp"

namespace AOO::Frontend {
    struct IgnoredCode {
        const SourceFile& source;
        const LexResult& lexed;
        const ParseResult& parsed;

        inline auto text(const Token& token) const {
            return source.bytes().substr(token.range.begin, token.range.end - token.range.begin);
        }

        inline std::optional<std::size_t> boundary(const CSTNode& node, bool end) const {
            if (node.leaf) return node.leaf->token + end;
            if (node.opaqueTokens) return end ? node.opaqueTokens->second : node.opaqueTokens->first;
            for (std::size_t i = 0; i < node.children.size(); ++i)
                if (auto token = boundary(parsed.nodes[node.children[end ? node.children.size() - i - 1 : i]], end)) return token;
            return {};
        }

        static inline bool contains(SourceRange outer, SourceRange inner) {
            return outer.file == inner.file && outer.begin <= inner.begin && inner.end <= outer.end;
        }

        inline void names(std::size_t first, std::size_t last, auto visit) const {
            for (auto i = first; i < last; ++i) {
                const auto& token = lexed.tokens[i];
                if (token.kind != TokenKind::Identifier) continue;
                if (i >= first + 2) {
                    const auto& colon = lexed.tokens[i - 1];
                    const auto& left = lexed.tokens[i - 2];
                    if (text(colon) == ":" && left.range.end == colon.range.begin && colon.range.end == token.range.begin) continue;
                }
                visit(text(token), token.range);
            }
        }

        inline void extensionNames(auto visit) const {
            for (const auto& node : parsed.nodes) {
                if (node.kind != CSTKind::IgnoredCompilerModifier || !node.opaqueTokens) continue;
                const auto [first, end] = *node.opaqueTokens;
                if (end < first + 5 || text(lexed.tokens[end - 1]) != ")"
                    || compilerIdentifierOrigin(text(lexed.tokens[first]), true) != CompilerIdentifierOrigin::Foreign) continue;
                auto i = first + 1;
                while (i + 1 < end && text(lexed.tokens[i]) == ":" && lexed.tokens[i + 1].kind == TokenKind::Identifier) i += 2;
                if (i < end && text(lexed.tokens[i]) == "(") names(i + 1, end - 1, visit);
            }
        }

        inline void opaqueBranchNames(const ProgramTypes& types, auto visit) const {
            for (const auto& node : parsed.nodes) {
                if (node.kind != CSTKind::Block || !node.opaqueTokens) continue;
                const auto [first, end] = *node.opaqueTokens;
                if (end <= first + 2) continue;
                const SourceRange at{source.id(), lexed.tokens[first].range.begin, lexed.tokens[end - 1].range.end};
                if (types.discarded(at)) names(first + 1, end - 1, visit);
            }
        }

        inline void discardedContents(const AST* ast, const ProgramTypes& types, auto emit) const {
            const auto contents = [&](SourceRange at) {
                const auto bytes = source.bytes();
                if (at.end > at.begin && bytes[at.begin] == '{' && bytes[at.end - 1] == '}') {
                    ++at.begin;
                    --at.end;
                }
                constexpr std::string_view space{" \t\r\n"};
                while (at.begin < at.end && space.contains(bytes[at.begin])) ++at.begin;
                while (at.begin < at.end && space.contains(bytes[at.end - 1])) --at.end;
                if (at.begin < at.end) emit(at);
            };
            const auto topLevel = [&](this const auto& self, const CSTNode& node) -> void {
                const auto first = boundary(node, false);
                const auto end = boundary(node, true);
                if (!first || !end || *first >= *end) return;
                if (text(lexed.tokens[*first]) == "{") {
                    contents({source.id(), lexed.tokens[*first].range.begin, lexed.tokens[*end - 1].range.end});
                    return;
                }
                for (auto id : node.children) {
                    const auto& child = parsed.nodes[id];
                    if (child.kind == CSTKind::TopLevelBlock || child.kind == CSTKind::TopLevelIf || child.kind == CSTKind::DiscardedBlock)
                        self(child);
                }
            };
            for (const auto& node : parsed.nodes)
                if (node.kind == CSTKind::DiscardedBlock) topLevel(node);

            if (const auto tails = types.configurationUnreachable.find(source.id()); tails != types.configurationUnreachable.end())
                for (auto at : tails->second) contents(at);
            const auto checked = types.checkedBranches.find(source.id());
            if (!ast || checked == types.checkedBranches.end()) return;
            const auto range = [&](BodySyntax body) {
                return std::visit([&](auto id) {
                    if constexpr (std::is_same_v<decltype(id), StmtID>) return ast->stmts[id.index].source;
                    else return ast->exprs[id.index].source;
                }, body);
            };
            const auto whole = [&](this const auto& self, BodySyntax body) -> void {
                if (const auto* stmt = std::get_if<StmtID>(&body)) {
                    if (const auto* branch = std::get_if<IfStmt>(&ast->stmts[stmt->index].syntax)) {
                        self(branch->thenBranch);
                        if (branch->otherwise) self(*branch->otherwise);
                        return;
                    }
                }
                contents(range(body));
            };
            const auto branch = [&](BodySyntax body) {
                if (checked->second.discardedInSource(range(body))) whole(body);
            };
            for (const auto& stmt : ast->stmts) if (const auto* choice = std::get_if<IfStmt>(&stmt.syntax)) {
                branch(choice->thenBranch);
                if (choice->otherwise) branch(*choice->otherwise);
            }
            for (const auto& expr : ast->exprs) {
                if (const auto* choice = std::get_if<IfExpr>(&expr.syntax)) {
                    branch(choice->thenBranch);
                    branch(choice->otherwise);
                } else if (const auto* match = std::get_if<MatchExpr>(&expr.syntax)) {
                    for (const auto& arm : match->body.arms) branch(arm.body);
                } else if (const auto* unwrap = std::get_if<UnwrapExpr>(&expr.syntax); unwrap && unwrap->handler.match) {
                    for (const auto& arm : unwrap->handler.match->arms) branch(arm.body);
                }
            }
        }
    };

    class IgnoredNameLookup {
        const NameIndex& index;
        const FileNames& resolved;
        const FileScope& scope;
        SymbolTable<std::vector<const FileNames::Binding*>> locals;

    public:
        inline IgnoredNameLookup(const NameIndex& index, const FileNames& resolved, FileID file)
            : index(index), resolved(resolved), scope(index.graph.files.at(file)) {
            for (const auto& binding : resolved.bindings) locals[binding.name.symbol].push_back(&binding);
        }

        inline NameTarget target(Symbol symbol, SourceRange use) const {
            if (const auto found = locals.find(symbol); found != locals.end()) {
                const FileNames::Binding* closest = nullptr;
                for (const auto* item : found->second) {
                    if (!IgnoredCode::contains(item->visibility, use)) continue;
                    if (!item->visibleAcrossLambda && std::ranges::any_of(resolved.lambdaBodies, [&](auto body) {
                        return IgnoredCode::contains(body, use) && !IgnoredCode::contains(body, item->visibility);
                    })) continue;
                    if (!closest || closest->visibility.begin < item->visibility.begin) closest = item;
                }
                if (closest) return {NameStatus::Local, closest->kind, {}, closest->name.at.source};
            }
            if (const auto found = scope.imports.find(symbol); found != scope.imports.end())
                return index.describe(found->second, scope.importSites.at(symbol), NameStatus::Import);
            if (const auto found = scope.names.find(symbol); found != scope.names.end())
                return index.describe(found->second, scope.nameSites.at(symbol), NameStatus::Declaration);
            return {};
        }
    };
} // namespace AOO::Frontend