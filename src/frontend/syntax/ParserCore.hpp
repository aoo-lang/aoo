#pragma once

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cst.hpp"
#include "source.hpp"

namespace AOO::Frontend::detail {
    struct ParserCore {
        using Mark = std::size_t;
        std::size_t lookAheadDepth = 0;
        static constexpr std::size_t maxNestingDepth = 1024;

        struct NestingDepth {
            SourceRange at;
        };

        struct Cursor {
            std::size_t token;
            std::size_t offset;
            inline bool operator==(const Cursor&) const = default;
        };

        struct Checkpoint {
            Cursor cursor;
            SourceRange previous;
            std::size_t nodeCount;
            std::size_t diagnosticCount;
            std::size_t guardedCount;
            std::size_t lexicalBlockCount;
            Mark forestSize;
            NodeID forestEnd;
        };

        const SourceFile& source;
        const LexResult& lexed;

        inline ParserCore(const SourceFile& source, const LexResult& lexed) :
            source(source),
            lexed(lexed),
            previous{source.id(), 0, 0}
        {}

        [[nodiscard]] inline Cursor position() const { return cursor; }

        [[nodiscard]] inline std::string_view text(std::size_t lookahead = 0) const {
            const auto& token = tokenAt(lookahead);
            const auto start = token.range.begin + (lookahead == 0 ? cursor.offset : 0);
            return source.bytes().substr(start, token.range.end - start);
        }

        [[nodiscard]] inline TokenKind kind(std::size_t lookahead = 0) const { return tokenAt(lookahead).kind; }

        [[nodiscard]] inline bool at(std::string_view spelling) const { return !eof() && text() == spelling; }

        [[nodiscard]] inline bool adjacent(std::size_t lookahead = 0) const {
            if (cursor.token == 0 && lookahead == 0) return cursor.offset != 0;
            if (cursor.offset != 0 && lookahead == 0) return true;
            if (kind(lookahead) == TokenKind::End) return false;
            const auto& next = tokenAt(lookahead);
            const auto& prior = lexed.tokens[cursor.token + lookahead - 1];
            return prior.range.end == next.range.begin;
        }

        [[nodiscard]] inline bool eof() const { return kind() == TokenKind::End; }

        [[nodiscard]] inline bool hasGreater() const {
            const auto spelling = text();
            return spelling == ">" || spelling == ">>" || spelling == ">>=" || (cursor.offset != 0 && spelling == ">=");
        }

        [[nodiscard]] inline SourceRange currentRange() const {
            auto range = tokenAt(0).range;
            range.begin += cursor.offset;
            return range;
        }

        [[nodiscard]] inline SourceRange tokenRange(std::size_t lookahead) const { return tokenAt(lookahead).range; }
        [[nodiscard]] inline SourceRange previousRange() const { return previous; }
        [[nodiscard]] inline std::size_t previousEnd() const { return previous.end; }
        inline void restorePrevious(SourceRange range) { previous = range; }

        [[nodiscard]] inline bool lineBreakBefore() const {
            return source.bytes().substr(previous.end, currentRange().begin - previous.end).find_first_of("\r\n")
                != std::string_view::npos;
        }

        [[nodiscard]] inline std::string_view previousText() const {
            return source.bytes().substr(previous.begin, previous.end - previous.begin);
        }

        [[nodiscard]] inline std::size_t diagnosticCount() const { return diagnostics.size(); }

        inline void bump() {
            if (cursor.token == lexed.tokens.size()) return;
            consumeThrough(tokenAt(0).range.end);
        }

        inline bool eat(std::string_view spelling) {
            if (!at(spelling)) return false;
            bump();
            return true;
        }

        inline bool expect(std::string_view spelling) {
            if (eat(spelling)) return true;
            if (spelling == ";") {
                const auto insertion = previous.end;
                diagnostics.push_back({"parse.expected-token", "Expected `;`.", {source.id(), insertion, insertion}});
                append({CSTKind::Missing, {}, std::nullopt, insertion});
            }
            else {
                error("parse.expected-token", "Expected " + diagnosticCode(spelling) + ".");
                missing(spelling);
            }
            return false;
        }

        inline void labelSeparator() {
            if (at(":") && !adjacent()) {
                error("parse.label-adjacency", "A label must touch its `:` separator.");
                const SourceRange gap{source.id(), previous.end, currentRange().begin};
                const auto trivia = source.bytes().substr(gap.begin, gap.end - gap.begin);
                if (trivia.find_first_not_of(" \t\r\n") == std::string_view::npos)
                    diagnostics.back().fixes.push_back({"Remove whitespace before `:`", {{gap, ""}}, true});
            }
            expect(":");
        }

        // Keep both leaves of op<<T> on the original token, just like a
        // nested closing >>. Only op<<(...) and op<<<...> name a shift.
        inline void bumpOperatorSymbol() {
            if (at("<<") && text(1) != "(" && text(1) != "<") consumeThrough(currentRange().begin + 1);
            else bump();
        }

        inline bool takeGreater() {
            if (!hasGreater()) return false;
            consumeThrough(currentRange().begin + 1);
            return true;
        }

        [[nodiscard]] inline Mark mark() const { return forestSize; }

        struct Nesting {
            Nesting(const Nesting&) = delete;
            inline ~Nesting() { --parser.openNesting; }

            inline NodeID finish(CSTKind kind) { return parser.finishBranch(start, kind, 1); }

        private:
            friend struct ParserCore;
            ParserCore& parser;
            Mark start;

            inline Nesting(ParserCore& parser, Mark start) : parser(parser), start(start) {
                ++parser.openNesting;
            }
        };

        [[nodiscard]] inline Nesting nest(Mark from) {
            if (openNesting == maxNestingDepth) throw NestingDepth{currentRange()};
            // A postfix or binary operator encloses a subtree already built on its left.
            auto id = forestEnd;
            for (auto size = forestSize; size > from; --size) {
                if (openNesting + subtrees[id].depth >= maxNestingDepth) throw NestingDepth{currentRange()};
                id = subtrees[id].precedingSibling;
            }
            return Nesting(*this, from);
        }

        [[nodiscard]] inline Nesting nest() { return nest(mark()); }

        inline NodeID finish(Mark from, CSTKind kind) { return finishBranch(from, kind, 0); }

        inline void missing(std::string_view /*expected*/) {
            append({CSTKind::Missing, {}, std::nullopt, currentRange().begin});
        }

        [[nodiscard]] inline Checkpoint checkpoint() const {
            return {cursor, previous, nodes.size(), diagnostics.size(), guardedDiagnostics.size(), relaxedLexicalBlocks.size(), forestSize, forestEnd};
        }

        inline void restore(Checkpoint point) {
            cursor = point.cursor;
            previous = point.previous;
            nodes.resize(point.nodeCount);
            diagnostics.resize(point.diagnosticCount);
            guardedDiagnostics.resize(point.guardedCount);
            relaxedLexicalBlocks.resize(point.lexicalBlockCount);
            subtrees.resize(point.nodeCount);
            forestSize = point.forestSize;
            forestEnd = point.forestEnd;
        }

        [[nodiscard]] inline bool inLookAhead() const { return lookAheadDepth != 0; }

        inline void postfixSpacing() {
            const SourceRange gap{source.id(), previousEnd(), currentRange().begin};
            diagnostics.push_back(postfixAdjacency(source.bytes(), gap, text()));
        }

        template<typename Probe>
        inline bool lookAhead(Probe probe) {
            const auto saved = checkpoint();
            ++lookAheadDepth;
            struct RestoreDepth {
                std::size_t& depth;
                ~RestoreDepth() { --depth; }
            } depth{lookAheadDepth};
            bool matched = false;
            try {
                matched = probe();
            } catch (const NestingDepth&) {
                // Only committed grammar can report the limit.
            }
            restore(saved);
            return matched;
        }

        inline void error(std::string code, std::string message, std::string help = {}) {
            error(std::move(code), std::move(message), currentRange(), std::move(help));
        }

        inline void error(std::string code, std::string message, SourceRange at, std::string help = {}) {
            diagnostics.push_back({std::move(code), std::move(message), at, {}, DiagnosticSeverity::Error, {}, std::move(help)});
        }

        inline void modifierWarning(std::string_view code, std::string message, SourceRange at) {
            guardedDiagnostics.push_back({{std::string(code), std::move(message), at, {}, DiagnosticSeverity::Warning}, {}});
        }

        inline void deferDiagnostics(Checkpoint start) {
            for (std::size_t i = start.diagnosticCount; i < diagnostics.size(); ++i)
                guardedDiagnostics.push_back({std::move(diagnostics[i]), {}});
            diagnostics.resize(start.diagnosticCount);
        }

        inline void guardDiagnostics(Checkpoint start, SourceRange branch) {
            for (std::size_t i = start.guardedCount; i < guardedDiagnostics.size(); ++i)
                if (!guardedDiagnostics[i].branch) guardedDiagnostics[i].branch = branch;
        }

        inline ParseResult complete(CSTKind kind) {
            if (eof()) bump();
            const auto root = finish(0, kind);
            return {std::move(nodes), root, std::move(diagnostics), std::move(guardedDiagnostics), std::move(relaxedLexicalBlocks)};
        }

        [[nodiscard]] inline std::span<const CSTNode> nodesSince(Checkpoint point) const {
            return std::span(nodes).subspan(point.nodeCount);
        }

        inline void markOpaque(NodeID node, std::size_t first, std::size_t end) {
            nodes[node].opaqueTokens.emplace(first, end);
        }

        inline void markRelaxedLexicalBlock(SourceRange at, bool runtimeBody) {
            relaxedLexicalBlocks.push_back({at, runtimeBody});
        }

    private:
        Cursor cursor{0, 0};
        SourceRange previous;
        std::vector<CSTNode> nodes;
        struct Subtree {
            NodeID precedingSibling;
            std::size_t depth;
        };
        // Wrapping a subtree can pop it from the forest without destroying a checkpoint.
        std::vector<Subtree> subtrees;
        std::size_t openNesting = 0;
        Mark forestSize = 0;
        NodeID forestEnd = 0;
        std::vector<Diagnostic> diagnostics;
        std::vector<GuardedSyntaxDiagnostic> guardedDiagnostics;
        std::vector<RelaxedLexicalBlock> relaxedLexicalBlocks;

        [[nodiscard]] inline const Token& tokenAt(std::size_t lookahead) const {
            const auto remaining = lexed.tokens.size() - cursor.token;
            return lookahead < remaining ? lexed.tokens[cursor.token + lookahead] : lexed.tokens.back();
        }

        inline NodeID finishBranch(Mark from, CSTKind kind, std::size_t levels) {
            std::vector<NodeID> children(forestSize - from);
            std::size_t depth = 0;
            for (auto index = children.size(); index != 0; --index) {
                children[index - 1] = forestEnd;
                const auto subtree = subtrees[forestEnd];
                if (subtree.depth > depth) depth = subtree.depth;
                forestEnd = subtree.precedingSibling;
            }
            forestSize = from;
            return append({kind, std::move(children), std::nullopt, std::nullopt}, depth + levels);
        }

        inline NodeID append(CSTNode node, std::size_t depth = 0) {
            const auto id = nodes.size();
            nodes.push_back(std::move(node));
            subtrees.push_back({forestEnd, depth});
            forestEnd = id;
            ++forestSize;
            return id;
        }

        inline void consumeThrough(std::size_t end) {
            const auto& token = tokenAt(0);
            const auto start = token.range.begin + cursor.offset;
            const auto file = token.range.file;
            const bool first = cursor.offset == 0;
            const bool last = end == token.range.end;
            previous = {file, start, end};
            const CSTLeaf leaf{
                cursor.token,
                previous,
                first ? token.leadingTrivia : SourceRange{file, start, start},
                last ? token.trailingTrivia : SourceRange{file, end, end},
            };
            append({CSTKind::Token, {}, leaf, std::nullopt});
            if (last) cursor = {cursor.token + 1, 0};
            else cursor.offset = end - token.range.begin;
        }
    };
} // namespace AOO::Frontend::detail