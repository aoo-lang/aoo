#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cst.hpp"
#include "source.hpp"

namespace AOO::detail {
    struct ParserCore {
        using Mark = std::size_t;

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
                diagnostics.push_back({"parse.expected-token", "Expected ';'.", {source.id(), insertion, insertion}});
                append({CSTKind::Missing, {}, std::nullopt, insertion});
            }
            else {
                error("parse.expected-token", "Expected '" + std::string(spelling) + "'.");
                missing(spelling);
            }
            return false;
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

        inline NodeID finish(Mark from, CSTKind kind) {
            std::vector<NodeID> children(forestSize - from);
            for (auto index = children.size(); index != 0; --index) {
                children[index - 1] = forestEnd;
                forestEnd = precedingSiblings[forestEnd];
            }
            forestSize = from;
            return append({kind, std::move(children), std::nullopt, std::nullopt});
        }

        inline void missing(std::string_view /*expected*/) {
            append({CSTKind::Missing, {}, std::nullopt, currentRange().begin});
        }

        [[nodiscard]] inline Checkpoint checkpoint() const {
            return {cursor, previous, nodes.size(), diagnostics.size(), forestSize, forestEnd};
        }

        inline void restore(Checkpoint point) {
            cursor = point.cursor;
            previous = point.previous;
            nodes.resize(point.nodeCount);
            diagnostics.resize(point.diagnosticCount);
            precedingSiblings.resize(point.nodeCount);
            forestSize = point.forestSize;
            forestEnd = point.forestEnd;
        }

        inline void error(std::string code, std::string message) {
            diagnostics.push_back({std::move(code), std::move(message), currentRange()});
        }

        inline ParseResult complete(CSTKind kind) {
            if (eof()) bump();
            const auto root = finish(0, kind);
            return {std::move(nodes), root, std::move(diagnostics)};
        }

    private:
        Cursor cursor{0, 0};
        SourceRange previous;
        std::vector<CSTNode> nodes;
        // Each append records its preceding sibling. Wrapping a subtree can
        // pop it from the current forest without destroying a checkpoint.
        std::vector<NodeID> precedingSiblings;
        Mark forestSize = 0;
        NodeID forestEnd = 0;
        std::vector<Diagnostic> diagnostics;

        [[nodiscard]] inline const Token& tokenAt(std::size_t lookahead) const {
            const auto remaining = lexed.tokens.size() - cursor.token;
            return lookahead < remaining ? lexed.tokens[cursor.token + lookahead] : lexed.tokens.back();
        }

        inline NodeID append(CSTNode node) {
            const auto id = nodes.size();
            nodes.push_back(std::move(node));
            precedingSiblings.push_back(forestEnd);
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
} // namespace AOO::detail