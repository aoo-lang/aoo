#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "builtinNames.hpp"
#include "expressionParser.hpp"

namespace AOO::Frontend::detail {
    struct Parser;

    struct DeclarationParser : ExpressionParser<Parser> {
    protected:
        inline DeclarationParser(const SourceFile& source, const LexResult& lexed) : ExpressionParser<Parser>(source, lexed) {}

    public:
        inline void comptimeParameter() {
            const auto start = mark();
            if ((at("type") && text(1) != "(") || at("trait") || at("enum")) bump();
            else traitExpression();
            const bool pack = at("...") && adjacent();
            if (pack) bump();
            declarationName();
            if (takeDefaultMarker()) {
                comptimeArgument();
                while (pack && eat(";")) comptimeArgument();
            }
            finish(start, CSTKind::ComptimeParameter);
        }

        inline bool declarationName() {
            if (kind() == TokenKind::Keyword) {
                error("parse.keyword-name", "A keyword cannot be used as a declaration name.");
                bump();
                return true;
            }
            if (kind() == TokenKind::Identifier && (isPrimitiveTypeName(text()) || at("true") || at("false"))) {
                error("parse.builtin-name", "A built-in name cannot be redeclared.");
            }
            return identifier();
        }

    protected:

        enum struct ReceiverPosition {
            None,
            First,
            EitherOperand
        };

        enum struct RecoveryEnd { Declaration, TypeDeclaration, Declarator, ComptimeParameters, Semicolon, Body };
        enum struct ConditionalBlock { If, Match };
        bool reportedDepth = false;

        template<typename ParseTail>
        inline bool recoverDeepTail(RecoveryEnd end, ParseTail parseTail) {
            const auto prefix = checkpoint();
            try {
                parseTail();
                return true;
            } catch (const NestingDepth& failure) {
                restore(prefix);
                recoverDeepItem(failure.at, end);
                return false;
            }
        }

        inline void recoverDeepItem(SourceRange failure, RecoveryEnd end) {
            if (!reportedDepth) {
                error("parse.nesting-depth", "The code is nested more than " + std::to_string(maxNestingDepth) + " levels deep.", failure);
                reportedDepth = true;
            }
            skipDeepItem(failure.begin, end);
        }

        inline void skipDeepItem(std::size_t failureOffset, RecoveryEnd end) {
            auto start = mark();
            const bool typeDeclaration = end == RecoveryEnd::TypeDeclaration;
            std::optional<Mark> typeBody;
            bool conditionalBody = false;
            bool endsWithSemicolon = end == RecoveryEnd::Semicolon || end == RecoveryEnd::Declarator;
            bool body = false;
            std::vector<char> closers;
            std::vector<ConditionalBlock> conditionBlocks;
            std::size_t formats = 0;
            while (!eof()) {
                if (kind() == TokenKind::FormatStart) ++formats;
                if (formats != 0) {
                    if (kind() == TokenKind::FormatEnd) --formats;
                    bump();
                    continue;
                }
                if (kind() != TokenKind::Punctuation && kind() != TokenKind::Operator && !at("if") && !at("else") && !at("match")) {
                    bump();
                    continue;
                }
                const auto token = text();
                if (closers.empty()) {
                    if (currentRange().begin >= failureOffset
                        && (token == ";" || (end == RecoveryEnd::Declarator && token == ","))) {
                        if (end != RecoveryEnd::Declarator) bump();
                        break;
                    }
                    bool branchBlock = false;
                    if ((end == RecoveryEnd::Declaration || typeDeclaration) && !endsWithSemicolon) {
                        if (token == "if") {
                            if (conditionalBody) conditionBlocks.push_back(ConditionalBlock::If);
                            conditionalBody = true;
                        } else if (conditionalBody && token == "match") {
                            conditionBlocks.push_back(ConditionalBlock::Match);
                        } else if (conditionalBody && token == "else" && !conditionBlocks.empty()
                            && conditionBlocks.back() == ConditionalBlock::If) {
                            conditionBlocks.pop_back();
                        } else if (conditionalBody && token == "{") {
                            // Branch blocks belong to the condition, including a match
                            // used in an if arm or an if used as the subject of a match.
                            branchBlock = previousText() == "else" || !conditionBlocks.empty();
                            if (previousText() != "else" && !conditionBlocks.empty() && conditionBlocks.back() == ConditionalBlock::Match)
                                conditionBlocks.pop_back();
                        }
                    }
                    if ((!conditionalBody && (token == "=" || token == ":=")) || token == "=>") endsWithSemicolon = true;
                    body = !endsWithSemicolon && !branchBlock
                        && (token == "{" || (typeDeclaration && token == "[" && (!conditionalBody || !adjacent())));
                    if (typeDeclaration && body && (!conditionalBody || currentRange().begin >= failureOffset)) {
                        // Keep the layout visible to other declaration blocks of the same type.
                        if (mark() != start) finish(start, CSTKind::Error);
                        typeBody = mark();
                        closers.push_back(token == "[" ? ']' : '}');
                        bump();
                        start = mark();
                        continue;
                    }
                }
                if (token == "(") closers.push_back(')');
                else if (token == "[") closers.push_back(']');
                else if (token == "{") closers.push_back('}');
                else if (token == "<" && adjacent()
                    && ((!closers.empty() && closers.back() == '>')
                        || (closers.empty() && ((!endsWithSemicolon && !conditionalBody)
                            || ((end == RecoveryEnd::Declarator || conditionalBody) && beginsValueComptimeArguments())))))
                    closers.push_back('>');
                else if (!closers.empty() && closers.back() == '>' && takeGreater()) {
                    closers.pop_back();
                    if (closers.empty() && end == RecoveryEnd::ComptimeParameters) break;
                    continue;
                }
                else if (!closers.empty() && token.size() == 1 && token.front() == closers.back()) {
                    closers.pop_back();
                    if (closers.empty() && body && currentRange().end > failureOffset) {
                        if (typeBody) break;
                        bump();
                        if (!at(",")) {
                            eat(";");
                            break;
                        }
                        continue;
                    }
                }
                bump();
            }
            // Keep the skipped tokens in a flat CST node for dumps and editing.
            if (!typeBody || mark() != start) finish(start, CSTKind::Error);
            if (typeBody) {
                if (!eof()) bump();
                finish(*typeBody, CSTKind::MemberBody);
            }
        }

        inline void advanceOnFailure(const Cursor& before) {
            if (eof() || position() != before) return;
            const auto start = mark();
            error("parse.unexpected-token", "Unexpected token.");
            bump();
            finish(start, CSTKind::Error);
        }

        inline bool visibility() const {
            return at("public") || at("private");
        }

        inline bool identifier() {
            if (kind() == TokenKind::Identifier) {
                bump();
                return true;
            }
            error("parse.expected-name", "Expected an identifier.");
            missing("identifier");
            return false;
        }

        inline bool beginsDeclaration(bool couldReexport = false) {
            return lookAhead([&] {
                const auto start = checkpoint();
                try {
                    typeExpression();
                } catch (const NestingDepth&) {
                    if (!couldReexport) throw;
                    // A long import path is flat even when the same tokens would form a deep type.
                    restore(start);
                    importDecl(true);
                    return diagnosticCount() != start.diagnosticCount;
                }
                const bool hasName = kind() == TokenKind::Identifier || (kind() == TokenKind::Keyword && (text(1) == "=" || text(1) == ":=" || (text(1) == "{" && !at("else"))));
                return hasName && position() != start.cursor && diagnosticCount() == start.diagnosticCount;
            });
        }

        inline bool beginsFunction() {
            if (kind() != TokenKind::Identifier && !at("auto") && !at("void") && !at("^") && !at("(") && !at("[") && !(at("type") && text(1) == "(") && !cRoot() && !moduleRoot()) {
                return false;
            }
            return lookAhead([&] {
                const auto count = diagnosticCount();
                typeExpression();
                if (kind() != TokenKind::Identifier || diagnosticCount() != count) return false;
                bump();
                if (at("<") && adjacent()) comptimeParameters();
                return at("(");
            });
        }

        inline bool moduleDeclaration() const {
            return at("module") && text(1) != ":";
        }

        inline void moduleDecl() {
            const auto start = mark();
            expect("module");
            identifier();
            while (directPathSeparator()) {
                bump();
                identifier();
            }
            expect(";");
            finish(start, CSTKind::ModuleDecl);
        }

        inline bool directPathSeparator(std::size_t lookahead = 0) const {
            return text(lookahead) == ":" && adjacent(lookahead) && adjacent(lookahead + 1);
        }

        inline bool cRoot(std::size_t lookahead = 0) const {
            return kind(lookahead) == TokenKind::String && text(lookahead) == "\"C\"";
        }

        inline void compilerDeclaration() {
            const auto start = mark();
            const auto lineEnd = source.bytes().find('\n', currentRange().begin);
            error("parse.compiler-declaration", "A compiler identifier cannot begin a declaration.");
            bump();
            while (!eof() && !at("}") && currentRange().begin < lineEnd) {
                if (eat(";")) break;
                bump();
            }
            finish(start, CSTKind::Error);
        }

        inline void importDecl(bool reexport) {
            const auto start = mark();
            if (!reexport) expect("import");
            if (at("module") && text(1) == ":") {
                error("parse.current-module-import", "An import or re-export must use the module's full path instead of `module:`.");
                bump();
                importSeparator();
                importTail(reexport, false);
                expect(";");
                finish(start, reexport ? CSTKind::ReExport : CSTKind::ImportDecl);
                return;
            }
            const bool module = !reexport && eat("module");
            const bool fromC = cRoot();
            if (fromC) {
                if (module) error("parse.c-module-import", "C declarations cannot be imported with `import module`.");
                bump();
            }
            else {
                identifier();
            }
            if (module && plainModulePath()) {
                while (directPathSeparator()) {
                    bump();
                    identifier();
                }
            }
            else if (!module || at(":")) {
                importSeparator();
                importTail(reexport, fromC);
            }
            else {
                importAlias(false);
            }
            if (at(":")) {
                const auto recovery = mark();
                error("parse.import-path", "An import list can appear only at the end of a path.");
                while (!eof() && !at(";")) bump();
                finish(recovery, CSTKind::Error);
            }
            expect(";");
            finish(start, reexport ? CSTKind::ReExport : CSTKind::ImportDecl);
        }

        inline bool plainModulePath() const {
            std::size_t lookahead = 0;
            while (directPathSeparator(lookahead) && kind(lookahead + 1) == TokenKind::Identifier) {
                lookahead += 2;
            }
            return text(lookahead) == ";";
        }

        inline void importSeparator() {
            if (at(":") && !directPathSeparator()) {
                error("parse.path-adjacency", "The path separator `:` must touch both parts of the path.");
            }
            expect(":");
        }

        inline void importTail(bool reexport, bool fromC) {
            const auto start = mark();
            if (at("*")) {
                if (fromC) error("parse.c-wildcard", "C declarations cannot be imported with `*` or `**`.");
                bump();
                if (at("*") && adjacent()) {
                    if (reexport) error("parse.recursive-reexport", "A re-export cannot use `**`.");
                    bump();
                }
                if (at("as")) {
                    const auto alias = mark();
                    error("parse.wildcard-alias", "A wildcard import cannot have an `as` alias.");
                    bump();
                    declarationName();
                    finish(alias, CSTKind::Error);
                }
                finish(start, CSTKind::ImportWildcard);
                return;
            }
            if (at("{")) {
                auto nesting = nest(start);
                bump();
                std::size_t count = 0;
                while (!eof() && !at("}") && !at(";")) {
                    const auto before = position();
                    if (at("*")) {
                        error("parse.wildcard-branch", "An import list branch must start with a name.");
                        importTail(reexport, fromC);
                    }
                    else {
                        importNamedBranch(reexport, fromC);
                    }
                    ++count;
                    if (!eat(",")) break;
                    advanceOnFailure(before);
                }
                if (count < 2) error("parse.import-list-size", "An import list must contain at least two items.");
                expect("}");
                nesting.finish(CSTKind::ImportList);
                return;
            }
            importNamedBranch(reexport, fromC);
        }

        inline void importNamedBranch(bool reexport, bool fromC) {
            const auto start = mark();
            if (identifier()) {
                while (at(":") && kind(1) == TokenKind::Identifier) {
                    importSeparator();
                    identifier();
                }
                if (at(":")) {
                    importSeparator();
                    importTail(reexport, fromC);
                }
                else {
                    importAlias(reexport);
                }
            }
            finish(start, CSTKind::ImportBranch);
        }

        inline void importAlias(bool reexport) {
            if (!at("as")) return;
            if (reexport) error("parse.reexport-alias", "A re-export must keep the original name.");
            bump();
            declarationName();
        }

        inline void parameterList(ReceiverPosition receiverPosition) {
            const auto start = mark();
            if (expect("(")) {
                std::size_t index = 0;
                bool sawReceiver = false;
                while (!eof() && !at(")") && !at("{") && !at("=>") && !at(";")) {
                    const auto before = position();
                    if (at("self") || (at("~") && text(1) == "self")) {
                        if (receiverPosition == ReceiverPosition::None) {
                            error("parse.receiver-context", "A receiver is only allowed in a member function.");
                        }
                        else if (sawReceiver) {
                            error("parse.duplicate-receiver", "A function can have only one receiver.");
                        }
                        else if (receiverPosition == ReceiverPosition::First && index != 0) {
                            error("parse.receiver-position", "A receiver must be the first parameter.");
                        }
                        else if (receiverPosition == ReceiverPosition::EitherOperand && index > 1) {
                            error("parse.receiver-position", "A binary operator's receiver must be one of its two operands.");
                        }
                        sawReceiver = true;
                    }
                    parameter();
                    ++index;
                    if (!eat(",")) {
                        if (at(")") || !parameterClosesOnLine() || beginsFunction()) break;
                        expect(",");
                    }
                    advanceOnFailure(before);
                }
                expect(")");
            }
            finish(start, CSTKind::Parameters);
        }

        inline void parameter() {
            const auto start = mark();
            if (eat("~") && !adjacent()) {
                error("parse.parameter-adjacency", "A parameter's transfer marker must touch its type or receiver.");
            }
            if (eat("self")) {
                if (at("!") && adjacent()) bump();
                finish(start, CSTKind::Receiver);
                return;
            }
            typeExpression();
            const bool pack = at("...") && adjacent();
            if (pack) bump();
            declarationName();
            if (takeDefaultMarker()) {
                expression();
                while (at(";") && (pack || parameterClosesOnLine())) {
                    if (!pack) error("parse.parameter-default-count", "Only a parameter pack can have several defaults.");
                    bump();
                    if (beginsFunction()) break;
                    expression();
                }
            }
            finish(start, CSTKind::Parameter);
        }

        inline bool takeDefaultMarker() {
            if (at("=")) {
                error("parse.default-marker", "A default parameter value must follow `:=`.");
                bump();
                return true;
            }
            return eat(":=");
        }

        inline bool parameterClosesOnLine() const {
            const auto lineEnd = source.bytes().find('\n', currentRange().begin);
            std::size_t depth = 0;
            for (std::size_t i = 1; kind(i) != TokenKind::End; ++i) {
                if (lexed.tokens[position().token + i].range.begin >= lineEnd) return false;
                if (kind(i) != TokenKind::Punctuation) continue;
                const auto token = text(i);
                if (depth == 0 && token == ")") return true;
                if (depth == 0 && (token == "{" || token == "}")) return false;
                if (token == "(" || token == "[") ++depth;
                if (depth != 0 && (token == ")" || token == "]")) --depth;
            }
            return false;
        }

        inline void comptimeParameters() {
            auto nesting = nest();
            expect("<");
            while (!eof() && !hasGreater() && !at("{") && !at(";")) {
                const auto before = position();
                comptimeParameter();
                if (!eat(",")) break;
                advanceOnFailure(before);
            }
            if (!takeGreater()) expect(">");
            nesting.finish(CSTKind::ComptimeParameters);
        }

        inline bool declarationComptimeParameters(bool topLevel) {
            if (!at("<") || !adjacent()) return true;
            if (topLevel) return recoverDeepTail(RecoveryEnd::ComptimeParameters, [&] { comptimeParameters(); });
            comptimeParameters();
            return true;
        }

        inline void voidContracts() {
            if (!at("~")) return;
            const auto start = mark();
            for (;;) {
                const auto contract = mark();
                if (eat("~") && !adjacent()) {
                    error("parse.void-contract-adjacency", "The void marker `~` must touch the name in a void contract.");
                }
                if (!eat("self")) identifier();
                expect(".");
                identifier();
                while (eat(".")) identifier();
                finish(contract, CSTKind::PartialVoid);
                if (!eat(",")) break;
                if (!at("~")) {
                    expect("~");
                    break;
                }
            }
            finish(start, CSTKind::VoidContracts);
        }

        inline void declCondition(bool positionalBody = false) {
            if (!at("if")) return;
            const auto start = mark();
            bump();
            if (positionalBody) declarationConditionExpression();
            else expression(true);
            finish(start, CSTKind::DeclCondition);
        }
    };
} // namespace AOO::Frontend::detail