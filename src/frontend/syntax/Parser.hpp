#pragma once

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "SyntaxChecks.hpp"
#include "builtinNames.hpp"
#include "expressionParser.hpp"

namespace AOO::detail {
    struct Parser : ExpressionParser<Parser> {
        inline Parser(const SourceFile& source, const LexResult& lexed) : ExpressionParser<Parser>(source, lexed) {}

        inline ParseResult parseFile() {
            if (moduleDeclaration()) moduleDecl();
            while (!eof()) {
                const auto item = checkpoint();
                try {
                    topLevelItem();
                    advanceOnFailure(item.cursor);
                } catch (const NestingDepth& failure) {
                    restore(item);
                    recoverDeepItem(failure.at, RecoveryEnd::Declaration);
                }
            }
            auto result = complete(CSTKind::File);
            SyntaxChecks{source, result}.run();
            return result;
        }

        inline void block() {
            const auto start = mark();
            blockContents();
            finish(start, CSTKind::Block);
        }

        inline void parameters() {
            parameterList(ReceiverPosition::None);
        }

        inline void ifHead(bool parenthesized, bool inLoop = false) {
            const auto start = mark();
            if (beginsDeclaration()) {
                typeExpression();
                declarationName();
                expect("=");
                if (inLoop) loopCondition(!parenthesized);
                else expression(!parenthesized);
                finish(start, CSTKind::UnwrapHead);
                return;
            }
            expression(!parenthesized);
            finish(start, CSTKind::IfHead);
        }

        inline void matchBody() {
            const auto start = mark();
            if (expect("{")) {
                bool sawElse = false;
                while (!eof() && !at("}")) {
                    const auto before = position();
                    const auto arm = mark();
                    if (sawElse) error("parse.match-else-order", "An `else` arm must be the final arm of a `match`.");
                    if (eat("else")) {
                        sawElse = true;
                    }
                    else {
                        pattern();
                        while (eat("|")) pattern();
                    }
                    if (eat("=>")) {
                        expression();
                        expect(";");
                    }
                    else {
                        block();
                    }
                    advanceOnFailure(before);
                    finish(arm, CSTKind::MatchArm);
                }
                expect("}");
            }
            finish(start, CSTKind::MatchBody);
        }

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

    private:
        enum struct DeclContext {
            Top,
            Type,
            Enum,
            Trait,
            Impl
        };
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

        inline void topLevelItem() {
            if (kind() == TokenKind::CompilerIdentifier) {
                compilerDeclaration();
                return;
            }
            if (at("import")) {
                importDecl(false);
                return;
            }
            if (moduleDeclaration()) {
                error("parse.module-position", "A `module` declaration must be the first item in the file.");
                moduleDecl();
                return;
            }
            if (!at("export") && !visibility()) {
                declaration(DeclContext::Top);
                return;
            }

            const auto start = mark();
            const bool exported = at("export");
            bump();
            bool repeated = false;
            while (visibility() || at("export")) {
                if (!repeated) error("parse.top-level-visibility", "A top-level declaration can have only one visibility keyword.");
                repeated = true;
                bump();
            }
            if (at(":")) {
                error("parse.top-level-visibility-section", "Visibility sections are allowed only inside a type.");
                bump();
                finish(start, CSTKind::Error);
                return;
            }
            if (moduleDeclaration() || at("import")) {
                if (exported) error("parse.invalid-export", "Only declarations or import paths can follow `export`.");
                else error("parse.top-level-visibility-context", "A module declaration or an import cannot have a visibility keyword.");
                if (moduleDeclaration()) moduleDecl();
                else importDecl(false);
            }
            else if (cRoot() && !directPathSeparator(1)) {
                if (!exported && !repeated) error("parse.top-level-visibility-context", "A C export cannot have another visibility keyword.");
                bump();
                declaration(DeclContext::Top, true);
            }
            else if ((kind() == TokenKind::Identifier || cRoot() || moduleRoot()) && directPathSeparator(1) && !beginsDeclaration(true)) {
                if (!exported) error("parse.top-level-visibility-context", "A re-export must be written with `export`.");
                importDecl(true);
            }
            else {
                declaration(DeclContext::Top, false, exported, !exported);
            }
            finish(start, exported ? CSTKind::Export : CSTKind::TopLevelVisibility);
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

        inline void declaration(DeclContext context, bool cExport = false, bool exported = false, bool explicitVisibility = false) {
            if (context == DeclContext::Top) {
                const bool typeBody = at("type") && text(1) != "(";
                if (cExport && (typeBody || at("enum") || at("trait"))) {
                    error("parse.c-export-context", "Only a top-level function can be exported to C.");
                }
                if (typeBody) {
                    typeDecl(false, true);
                    return;
                }
                if (at("enum")) {
                    enumDecl();
                    return;
                }
                if (at("trait")) {
                    traitDecl(false, exported, true, explicitVisibility);
                    return;
                }
            }
            if (context == DeclContext::Type || context == DeclContext::Enum || context == DeclContext::Trait) {
                member(context);
                return;
            }
            typedDeclaration(context, cExport);
        }

        inline void typedDeclaration(DeclContext context, bool cExport = false, bool explicitVisibility = false) {
            if (kind() == TokenKind::CompilerIdentifier) {
                compilerDeclaration();
                return;
            }
            const auto start = mark();
            if (at("op")) {
                if (explicitVisibility) error("parse.operator-visibility", "Operator functions have no visibility.");
                operatorDecl(start, context, false);
                return;
            }
            typeExpression();
            if (at("op")) {
                if (explicitVisibility) error("parse.operator-visibility", "Operator functions have no visibility.");
                operatorDecl(start, context, true);
                return;
            }
            const auto name = mark();
            if (!declarationName()) return;
            const bool topLevel = context == DeclContext::Top;
            const bool completeComptimeParameters = declarationComptimeParameters(topLevel);
            if (at("(")) {
                const auto header = [&] {
                    parameterList(topLevel ? ReceiverPosition::None : ReceiverPosition::First);
                    voidContracts();
                    declCondition();
                };
                if (topLevel) {
                    if (!completeComptimeParameters) skipDeepItem(currentRange().begin, RecoveryEnd::Declaration);
                    else if (recoverDeepTail(RecoveryEnd::Declaration, header))
                        recoverDeepTail(at("{") ? RecoveryEnd::Body : RecoveryEnd::Semicolon, [&] { functionBody(false); });
                } else {
                    header();
                    functionBody(context == DeclContext::Trait);
                }
                finish(start, CSTKind::FunctionDecl);
                return;
            }
            if (cExport) error("parse.c-export-context", "Only a top-level function can be exported to C.");
            switch (context) {
                case DeclContext::Top:
                    if (declaratorList_afterName(name, true, true, completeComptimeParameters)) expect(";");
                    finish(start, CSTKind::VariableDecl);
                    break;
                case DeclContext::Type:
                    fieldList_afterName();
                    expect(";");
                    finish(start, CSTKind::FieldDecl);
                    break;
                case DeclContext::Enum:
                    error("parse.enum-field", "An enum body cannot declare fields.");
                    fieldList_afterName();
                    expect(";");
                    finish(start, CSTKind::FieldDecl);
                    break;
                case DeclContext::Trait:
                    expect(";");
                    finish(start, CSTKind::FieldRequirement);
                    break;
                case DeclContext::Impl:
                    error("parse.impl-member", "A trait implementation may only contain functions and operators.");
                    fieldList_afterName();
                    expect(";");
                    finish(start, CSTKind::Error);
                    break;
            }
        }

        inline void typeDecl(bool local, bool topLevel = false) {
            const auto start = mark();
            expect("type");
            declarationName();
            const bool completeComptimeParameters = declarationComptimeParameters(topLevel);
            if (eat("=")) {
                const auto target = [&] {
                    typeExpression();
                    expect(";");
                };
                if (!completeComptimeParameters) skipDeepItem(currentRange().begin, RecoveryEnd::Semicolon);
                else if (topLevel) recoverDeepTail(RecoveryEnd::Semicolon, target);
                else target();
                finish(start, CSTKind::TypeAlias);
                return;
            }
            if (local) error("parse.local-type-body", "Only a type alias can be declared in a block.");
            const auto header = [&] { declCondition(true); };
            const auto body = [&] { memberBody(DeclContext::Type, at("[") ? "[" : "{", at("[") ? "]" : "}"); };
            if (topLevel) {
                if (!completeComptimeParameters) skipDeepItem(currentRange().begin, RecoveryEnd::TypeDeclaration);
                else if (recoverDeepTail(RecoveryEnd::TypeDeclaration, header))
                    recoverDeepTail(RecoveryEnd::TypeDeclaration, body);
            } else {
                header();
                body();
            }
            finish(start, CSTKind::TypeDecl);
        }

        inline void enumDecl() {
            const auto start = mark();
            expect("enum");
            declarationName();
            recoverDeepTail(RecoveryEnd::Declaration, [&] { enumTail(); });
            finish(start, CSTKind::EnumDecl);
        }

        inline void enumTail() {
            if (at("<") && adjacent()) comptimeParameters();
            if (eat("as")) typeExpression();
            if (eat("for")) {
                traitExpression();
                if (at("as")) {
                    error("parse.enum-clause-order", "Write `as` before `for` in an enum declaration.");
                    bump();
                    typeExpression();
                }
            }
            declCondition();
            if (at("as") || at("for")) {
                error("parse.enum-clause-order", "Write the tag type and traits before the enum condition.");
                if (eat("as")) typeExpression();
                if (eat("for")) traitExpression();
            }
            const auto body = mark();
            if (!recoverDeepTail(RecoveryEnd::Body, [&] { enumBody(); })) finish(body, CSTKind::EnumBody);
        }

        inline void enumBody() {
            auto body = nest();
            if (expect("{")) {
                if (at("...") && text(1) == "}") {
                    takeHole();
                }
                else {
                    enumVariants();
                    members(DeclContext::Enum, "}");
                }
                expect("}");
            }
            body.finish(CSTKind::EnumBody);
        }

        inline void enumVariants() {
            bool sawFailureSection = false;
            while (!eof() && !at("}")) {
                if (at("else") && text(1) == ":") {
                    if (sawFailureSection) error("parse.enum-failure-section", "An enum has at most one failure section.");
                    sawFailureSection = true;
                    const auto marker = mark();
                    bump();
                    bump();
                    finish(marker, CSTKind::FailureSection);
                }
                if (kind() != TokenKind::Identifier || beginsEnumMember()) break;
                const auto variant = mark();
                declarationName();
                // A separated parenthesis can be the return type of a method
                // starting immediately after this variant.
                const bool groupedReturn = at("(") && !adjacent() && beginsEnumMember();
                if (!groupedReturn && eat("(")) {
                    typeExpression();
                    expect(")");
                }
                if (eat("=")) expression();
                finish(variant, CSTKind::VariantDecl);
                if (!eat(",")) break;
            }
        }

        inline bool beginsEnumMember() {
            return lookAhead([&] {
                const auto count = diagnosticCount();
                typeExpression();
                if (diagnosticCount() != count) return false;
                if (at("op")) return true;
                if (kind() != TokenKind::Identifier) return false;
                // A variant and the return type of the next method can be
                // adjacent. A type and a name alone do not make a member.
                bump();
                if (at("<") && adjacent()) comptimeParameters();
                return at("(") ? enumFunctionTail() : at("=") || at(",") || at(";");
            });
        }

        inline bool enumFunctionTail() {
            std::size_t depth = 0;
            do {
                if (kind() == TokenKind::Punctuation) {
                    if (at("(")) ++depth;
                    else if (at(")")) --depth;
                }
                bump();
            } while (depth != 0 && !eof());
            return depth == 0 && (at("{") || at("=>") || at(";") || at("~") || at("if"));
        }

        inline void traitDecl(bool local, bool exported = false, bool topLevel = false, bool explicitVisibility = false) {
            const auto start = mark();
            expect("trait");
            const auto header = checkpoint();
            traitReference();
            if (at("in")) {
                if (exported) error("parse.export-trait-impl", "A trait implementation cannot be exported.");
                else if (explicitVisibility) error("parse.trait-impl-visibility", "A trait implementation has no visibility.");
                traitImplementationBody(start, false);
                return;
            }
            restore(header);
            declarationName();
            if (at("<") && adjacent()) comptimeParameters();
            if (eat("=")) {
                const auto target = [&] {
                    traitExpression();
                    expect(";");
                };
                if (topLevel) recoverDeepTail(RecoveryEnd::Semicolon, target);
                else target();
                finish(start, CSTKind::TraitAlias);
                return;
            }
            if (at("{")) {
                if (local) error("parse.local-trait-body", "Only a trait alias can be declared in a block.");
                const auto body = [&] { memberBody(DeclContext::Trait, "{", "}"); };
                if (topLevel) recoverDeepTail(RecoveryEnd::Body, body);
                else body();
                finish(start, CSTKind::TraitDecl);
                return;
            }
            restore(header);
            if (exported) error("parse.export-trait-impl", "A trait implementation cannot be exported.");
            else if (explicitVisibility) error("parse.trait-impl-visibility", "A trait implementation has no visibility.");
            traitReference();
            traitImplementationBody(start, false);
        }

        inline void traitReference() {
            if (moduleRoot()) bump();
            else identifier();
            if (at("<") && adjacent()) traitArguments();
            while (directPathSeparator()) {
                bump();
                identifier();
                if (at("<") && adjacent()) traitArguments();
            }
        }

        inline void traitImplementationBody(std::size_t start, bool nested) {
            if (!nested) {
                expect("in");
                if (at("type") && text(1) != "(") {
                    error("parse.trait-impl-type", "A trait implementation must name the type it implements.");
                    comptimeParameter();
                }
                else {
                    implementationType();
                }
            }
            declCondition();
            memberBody(DeclContext::Impl, "{", "}");
            finish(start, nested ? CSTKind::InlineTraitImpl : CSTKind::TraitImpl);
        }

        inline void memberBody(DeclContext context, std::string_view open, std::string_view close) {
            auto nesting = nest();
            if (expect(open)) {
                if (at("...") && text(1) == close) takeHole();
                else members(context, close);
                expect(close);
            }
            nesting.finish(CSTKind::MemberBody);
        }

        inline void members(DeclContext context, std::string_view close) {
            while (!eof() && !at(close)) {
                const auto before = position();
                declaration(context);
                advanceOnFailure(before);
            }
        }

        inline void member(DeclContext context) {
            const auto start = mark();
            if (at("export")) {
                error("parse.export-member", "A member cannot be exported.", "Use `public` visibility.");
                bump();
                if (cRoot() && !directPathSeparator(1)) bump();
            }
            const bool explicitVisibility = visibility();
            if (explicitVisibility) {
                bump();
                if (eat(":")) {
                    finish(start, CSTKind::VisibilitySection);
                    return;
                }
            }
            if ((at("type") && text(1) != "(") || at("enum") || (context == DeclContext::Trait && at("trait"))) {
                error("parse.member-declaration", "A type, enum, or trait declaration cannot appear as a member.");
                if (at("type")) typeDecl(false);
                else if (at("enum")) enumDecl();
                else traitDecl(false);
                finish(start, CSTKind::Error);
                return;
            }
            if (context != DeclContext::Trait) {
                if (at("dup")) {
                    bump();
                    expect("=");
                    if (!eat("void")) expect("auto");
                    declCondition();
                    expect(";");
                    finish(start, CSTKind::DupDecl);
                    return;
                }
                if (at("~")) {
                    bump();
                    if (at("self") && !adjacent()) error("parse.receiver-adjacency", "The destructor marker `~` must touch `self`.");
                    expect("self");
                    if (at("!") && adjacent()) bump();
                    block();
                    finish(start, CSTKind::Destructor);
                    return;
                }
                if (eat("trait")) {
                    traitReference();
                    traitImplementationBody(start, true);
                    return;
                }
            }
            typedDeclaration(context, false, explicitVisibility);
            finish(start, CSTKind::Member);
        }

        inline void fieldList_afterName() {
            if (eat("=")) expression();
            while (eat(",")) {
                declarationName();
                if (eat("=")) expression();
            }
        }

        inline void functionBody(bool requiredAllowed) {
            const auto start = mark();
            if (eat("=>")) {
                expression();
                expect(";");
                finish(start, CSTKind::ExpressionBody);
                return;
            }
            if (at(";")) {
                if (!requiredAllowed) error("parse.function-body", "A function outside a trait needs a body.");
                bump();
                return;
            }
            block();
        }

        inline void operatorDecl(std::size_t start, DeclContext context, bool hasReturnType) {
            if (context == DeclContext::Top) error("parse.operator-context", "An operator must be declared as a member.");
            expect("op");
            constexpr std::string_view binaryOperators[] = {
                "+",
                "-",
                "*",
                "/",
                "%",
                "<<",
                ">>",
                "|",
                "&",
                "^",
                "==",
                "<",
                ">",
            };
            const bool binary = std::ranges::find(binaryOperators, text()) != std::end(binaryOperators);
            std::size_t bracketEnd = text(1) == ".." ? 2 : 1;
            const bool closedBrackets = at("[") && text(bracketEnd) == "]";
            if (text(bracketEnd + 1) == "!") ++bracketEnd;
            const bool bracketOperator = closedBrackets && (hasReturnType || text(1) == ".." || text(bracketEnd + 1) == "(" || text(bracketEnd + 1) == "<");
            if (at("if") && context != DeclContext::Type && context != DeclContext::Enum)
                error("parse.condition-context", "Only a type or enum can declare `op if`.");
            const bool symbolic = bracketOperator || at("if") || at("in") || binary || at("++") || at("--") || at("!");
            if (symbolic && !hasReturnType) {
                error("parse.operator-return-type", "This operator declaration needs a return type.");
                missing("return type");
            }
            if (bracketOperator) {
                bump();
                eat("..");
                expect("]");
                eat("!");
            }
            else if (eat("in")) {
                eat("!");
            }
            else {
                if (symbolic) bumpOperatorSymbol();
                else conversionType();
            }
            if (at("<") && adjacent()) comptimeParameters();
            parameterList(binary ? ReceiverPosition::EitherOperand : ReceiverPosition::First);
            declCondition();
            functionBody(context == DeclContext::Trait);
            finish(start, CSTKind::OperatorDecl);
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

        inline void declarator_afterName(bool allowUnwrap, bool beforeBlock = false) {
            if (eat("=")) {
                const auto start = mark();
                ifLevel(beforeBlock);
                if (allowUnwrap && at("else")) unwrap(start);
            }
            else if (eat(":=")) {
                expression(beforeBlock);
            }
            else if (!beforeBlock && at("{")) {
                initializer();
            }
            else {
                error("parse.declarator-initializer", "A variable declaration needs `=`, `:=` or a braced initializer.");
                missing("initializer");
            }
        }

        inline bool declaratorList_afterName(Mark start, bool allowUnwrap, bool topLevel = false, bool completeComptimeParameters = true, bool beforeBlock = false) {
            for (;;) {
                bool complete = completeComptimeParameters;
                if (!completeComptimeParameters) {
                    skipDeepItem(currentRange().begin, RecoveryEnd::Declarator);
                } else if (topLevel) {
                    complete = recoverDeepTail(RecoveryEnd::Declarator, [&] { declarator_afterName(allowUnwrap); });
                } else {
                    declarator_afterName(allowUnwrap, beforeBlock);
                }
                finish(start, CSTKind::Declarator);
                if (!eat(",")) return complete || at(";");
                start = mark();
                declarationName();
                completeComptimeParameters = declarationComptimeParameters(topLevel);
            }
        }

        inline void variableDecl(bool allowUnwrap, bool semicolon = true, bool beforeBlock = false) {
            const auto start = mark();
            typeExpression();
            const auto name = mark();
            declarationName();
            if (at("<") && adjacent()) comptimeParameters();
            declaratorList_afterName(name, allowUnwrap, false, true, beforeBlock);
            if (semicolon) expect(";");
            finish(start, CSTKind::VariableDecl);
        }

        inline bool beginsDestructuring() const {
            if (!at("auto")) return false;
            const std::size_t next = text(1) == "!" && adjacent(1) ? 2 : 1;
            return text(next) == "{" || (text(next) == "[" && !adjacent(next));
        }

        inline void aliasedBinding() {
            const auto start = mark();
            declarationName();
            expect("=");
            if (kind() == TokenKind::Identifier && (text(1) == "," || text(1) == "}")) bump();
            else {
                error("parse.destructuring-field", "Expected a single field name after `=`.");
                if (at(",") || at("}") || at(";") || eof()) missing("field name");
                else {
                    const auto invalid = mark();
                    expression();
                    finish(invalid, CSTKind::Error);
                }
            }
            finish(start, CSTKind::AliasedBinding);
        }

        inline void destructuring() {
            const auto start = mark();
            expect("auto");
            if (at("!") && adjacent()) bump();
            const std::string_view close = eat("[") ? "]" : "}";
            if (close == "}") expect("{");
            bool hasBinding = false;
            bool hasSkip = false;
            while (!eof() && !at(close)) {
                if (at("void")) {
                    if (close == "}") error("parse.named-destructuring-void", "`void` cannot appear in named destructuring.", "Leave the field out.");
                    bump();
                    hasSkip = true;
                }
                else {
                    if (close == "}" && kind() == TokenKind::Identifier && text(1) == "=") aliasedBinding();
                    else if (!declarationName()) break;
                    hasBinding = true;
                }
                if (!eat(",")) break;
            }
            if (!hasBinding && (!hasSkip || close == "]") && at(close)) {
                error("parse.empty-destructuring", "Destructuring must bind at least one name.");
            }
            expect(close);
            expect("=");
            expression();
            expect(";");
            finish(start, CSTKind::Destructuring);
        }

        inline void unwrap(std::size_t start) {
            auto nesting = nest(start);
            expect("else");
            const auto handler = mark();
            if (at("match") && text(1) == "{") {
                bump();
                matchBody();
            }
            else if (eat("return")) {
                if (!at(";") && !at(",") && !at("}")) ifLevel();
            }
            else if (eat("break")) {
                if (kind() == TokenKind::Label) bump();
                if (!at(";") && !at(",") && !at("}")) ifLevel();
            }
            else if (eat("continue")) {
                if (kind() == TokenKind::Label) bump();
            }
            else if (at("{")) {
                if (kind(1) == TokenKind::Identifier && (text(2) == "=" || text(2) == "," || text(2) == "}")) {
                    const auto fields = lookAhead([&] {
                        const auto count = diagnosticCount();
                        initializer();
                        return diagnosticCount() == count;
                    });
                    if (fields) error("parse.unwrap-initializer", "After `else`, `{` starts a block.", "To use a field initializer as the fallback, write its type name before `{`.");
                }
                block();
            }
            else {
                ifLevel();
            }
            finish(handler, CSTKind::UnwrapHandler);
            nesting.finish(CSTKind::UnwrapExpression);
        }

        inline void blockContents() {
            if (!expect("{")) return;
            if (at("...") && text(1) == "}") {
                takeHole();
            }
            else {
                while (!eof() && !at("}")) {
                    if (at("import") || at("export") || visibility() || moduleDeclaration() || at("enum") || beginsFunction()) break;
                    const auto before = position();
                    statement();
                    advanceOnFailure(before);
                }
            }
            expect("}");
        }

        inline void statement(bool allowUnwrap = true) {
            const auto start = mark();
            if (kind() == TokenKind::Label && text(1) == ":" && text(2) != "match") {
                bump();
                labelSeparator();
                if (!at("if") && !at("for")) {
                    error("parse.label-target", "A label must name an `if`, `for`, or `match`.");
                }
            }
            if (at("{")) {
                auto nesting = nest();
                blockContents();
                nesting.finish(CSTKind::Block);
            }
            else if (at("if")) {
                ifStatement(start);
            }
            else if (at("for")) {
                forStatement(start);
            }
            else if (at("return") || at("yield") || at("break") || at("continue")) {
                jumpStatement(start);
            }
            else if (at("type") && text(1) != "(") {
                typeDecl(true);
            }
            else if (at("trait")) {
                traitDecl(true);
            }
            else if (beginsDestructuring()) {
                destructuring();
            }
            else if (beginsDeclaration()) {
                variableDecl(allowUnwrap);
            }
            else {
                statementExpression(allowUnwrap);
                expect(";");
                finish(start, CSTKind::ExprStmt);
            }
        }

        inline void statementExpression(bool allowUnwrap) {
            if (!allowUnwrap) {
                expression();
                return;
            }
            const auto start = mark();
            ifLevel();
            if (assignmentOperator(text())) {
                auto nesting = nest(start);
                bump();
                const auto right = mark();
                ifLevel();
                if (at("else")) unwrap(right);
                nesting.finish(CSTKind::AssignmentExpression);
            }
            else if (at("else")) {
                unwrap(start);
            }
        }

        inline void jumpStatement(std::size_t start) {
            const auto keyword = text();
            bump();
            if ((keyword == "break" || keyword == "continue") && kind() == TokenKind::Label) bump();
            if (keyword != "continue" && !at(";") && !at("}") && !at("else") && !eof()) expression();
            expect(";");
            if (keyword == "return") finish(start, CSTKind::ReturnStmt);
            else if (keyword == "yield") finish(start, CSTKind::YieldStmt);
            else if (keyword == "break") finish(start, CSTKind::BreakStmt);
            else finish(start, CSTKind::ContinueStmt);
        }

        inline void controlledStatement() {
            if (at("{")) block();
            else statement(false);
        }

        inline void ifStatement(std::size_t start) {
            auto nesting = nest(start);
            bump();
            const bool parenthesized = eat("(");
            ifHead(parenthesized);
            if (parenthesized) {
                expect(")");
                controlledStatement();
            }
            else {
                block();
            }
            if (eat("else")) controlledStatement();
            nesting.finish(CSTKind::IfStmt);
        }

        inline void forInitializer(bool beforeBlock) {
            if (at(";")) return;
            if (beginsDeclaration()) variableDecl(false, false, beforeBlock);
            else loopCondition(beforeBlock);
        }

        inline bool beginsForBinding() {
            return lookAhead([&] {
                if (at("~")) bump();
                if (!eat("type") && !eat("trait") && !eat("enum")) typeExpression();
                if (kind() != TokenKind::Identifier) return false;
                bump();
                return at("in") || (at("!") && text(1) == "in");
            });
        }

        inline void iteratorForHead(bool beforeBlock, bool typed) {
            if (at("~")) {
                error("parse.loop-binding-transfer", "A loop variable cannot be declared with a transfer marker.");
                bump();
            }
            if (at("void") && (text(1) == "in" || (text(1) == "!" && text(2) == "in"))) {
                bump();
                if (at("!")) {
                    error("parse.loop-discard-mutability", "A discarded loop value cannot be declared mutable.");
                    bump();
                }
            } else if (!typed) {
                error("parse.loop-binding-type", "An iterator loop binding needs a type.");
                missing("type");
                if (kind() == TokenKind::Identifier && text(1) == "in") declarationName();
                else loopCondition(beforeBlock);
            } else {
                if (!eat("type") && !eat("trait") && !eat("enum")) typeExpression();
                declarationName();
                if (at("!") && text(1) == "in") {
                    error("parse.loop-binding-mutability", "Write mutability on the type of a loop variable.");
                    bump();
                }
            }
            expect("in");
            inLevel(beforeBlock);
        }

        inline void forStatement(std::size_t start) {
            auto nesting = nest(start);
            const auto keyword = currentRange();
            bump();
            if (at("{")) {
                block();
                nesting.finish(CSTKind::ForStmt);
                return;
            }
            const auto head = mark();
            const bool parenthesized = eat("(");
            const bool beforeBlock = !parenthesized;
            const bool cStyle = lookAhead([&] { forInitializer(beforeBlock); return at(";"); });
            const bool construction = !parenthesized && !cStyle
                && lookAhead([&] { forInitializer(true); return at("{"); })
                && lookAhead([&] {
                    const auto diagnostics = diagnosticCount();
                    forInitializer(false);
                    if (!eat(";") || diagnosticCount() != diagnostics) return false;
                    loopCondition(true);
                    return at(";") && diagnosticCount() == diagnostics;
                });
            bool continued = false;
            if (cStyle || construction) {
                if (construction) error("parse.for-head-construction", "Parenthesize a loop head that contains a braced value construction.", keyword);
                forInitializer(beforeBlock && !construction);
                if (!parenthesized && lookAhead([&] { return eat(";") && beginsDeclaration(); })) {
                    error("parse.expected-token", "Expected a loop condition and a block.");
                    bump();
                    missing("condition");
                    finish(head, CSTKind::CStyleForHead);
                    const auto body = mark();
                    missing("{");
                    finish(body, CSTKind::Block);
                    nesting.finish(CSTKind::ForStmt);
                    return;
                }
                expect(";");
                if (beginsDeclaration()) {
                    const auto invalid = mark();
                    error("parse.for-condition-declaration", "A C-style loop condition must be an expression.");
                    typeExpression();
                    bump();
                    expect("=");
                    loopCondition(beforeBlock);
                    finish(invalid, CSTKind::Error);
                } else loopCondition(beforeBlock);
                expect(";");
                if (!(parenthesized ? at(")") : at("{"))) expression(beforeBlock);
                finish(head, CSTKind::CStyleForHead);
            } else {
                const bool typed = beginsForBinding();
                const bool iterator = typed || lookAhead([&] {
                    if (at("~")) bump();
                    loopCondition(beforeBlock);
                    return at("in");
                });
                if (iterator) {
                    iteratorForHead(beforeBlock, typed);
                    finish(head, CSTKind::IteratorForHead);
                } else if (beginsDeclaration()) {
                    ifHead(parenthesized, true);
                } else {
                    const auto value = mark();
                    const auto range = loopCondition(beforeBlock);
                    static constexpr std::string_view continuing[] = {"<", ">", "<=", ">=", "==", "!=", "&&", "||", "..", "..=", "in"};
                    continued = parenthesized && at(")") && std::ranges::find(continuing, text(1)) != std::end(continuing);
                    if (continued) {
                        error("parse.for-head-parentheses", "The closing parenthesis ends the loop head. Group the complete head.");
                        finish(value, CSTKind::Error);
                    }
                    finish(head, range && !continued ? CSTKind::RangeForHead : CSTKind::IfHead);
                }
            }
            if (parenthesized) {
                expect(")");
                if (continued) {
                    const auto invalid = mark();
                    bump();
                    loopCondition(true);
                    finish(invalid, CSTKind::Error);
                    block();
                } else controlledStatement();
            } else {
                block();
            }
            nesting.finish(CSTKind::ForStmt);
        }
    };
} // namespace AOO::detail