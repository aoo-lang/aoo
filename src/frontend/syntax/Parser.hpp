#pragma once

#include <algorithm>
#include <iterator>

#include "DeclarationParser.hpp"
#include "SyntaxChecks.hpp"

namespace AOO::Frontend::detail {
    struct Parser : DeclarationParser {
        inline Parser(const SourceFile& source, const LexResult& lexed) : DeclarationParser(source, lexed) {}

        inline ParseResult parseFile() {
            if (moduleDeclaration()) moduleDecl();
            while (itemAfterModifiers(ModifierSite::TopLevel, {})) {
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

        inline void branchBlock() {
            conditionalBlock(CSTKind::Block, CSTKind::ExprStmt, [this] { blockContents(); });
        }

        inline void parameters() {
            parameterList(ReceiverPosition::None);
        }

        inline void ifHead(bool parenthesized, bool inLoop = false) {
            const auto start = mark();
            const auto position = parenthesized ? UnwrapPosition::Ordinary : UnwrapPosition::Head;
            if (beginsDeclaration()) {
                typeExpression();
                declarationName();
                expect("=");
                if (inLoop) loopCondition(!parenthesized, true);
                else expression(!parenthesized, UnwrapPosition::DeclarationHead);
                finish(start, CSTKind::UnwrapHead);
                return;
            }
            expression(!parenthesized, position);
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
                        branchBlock();
                    }
                    advanceOnFailure(before);
                    finish(arm, CSTKind::MatchArm);
                }
                expect("}");
            }
            finish(start, CSTKind::MatchBody);
        }

    private:
        enum struct DeclContext {
            Top,
            Type,
            Enum,
            Trait,
            Impl
        };

        inline std::vector<std::size_t> unavailableIdentifiers(std::size_t end) const {
            std::vector<std::size_t> unavailable;
            for (std::size_t i = 1; i < end; ++i) {
                if (kind(i) != TokenKind::CompilerIdentifier) continue;
                const auto path = compilerPath(i);
                if (!path.definition) unavailable.push_back(position().token + i);
                i = path.end - 1;
            }
            return unavailable;
        }

        // Parse nested candidates first so each unsupported identifier is checked
        // when its own arm is selected.
        template<typename Body>
        inline void conditionalBlock(CSTKind block, CSTKind statement, Body body) {
            const auto start = mark();
            const auto saved = checkpoint();
            const auto end = at("{") ? afterGroup(0) : 0;
            const auto unavailable = unavailableIdentifiers(end);
            std::optional<std::size_t> opaque;
            bool recoverable = false;
            if (unavailable.empty()) body();
            else {
                try {
                    body();
                    const auto nested = nodesSince(saved);
                    for (const auto token : unavailable) {
                        if (std::ranges::none_of(nested, [&](const auto& node) {
                            return node.opaqueTokens && token >= node.opaqueTokens->first && token < node.opaqueTokens->second;
                        })) {
                            opaque = token;
                            break;
                        }
                    }
                    if (!opaque && diagnosticCount() != saved.diagnosticCount) {
                        if (position().token == saved.cursor.token + end) {
                            recoverable = true;
                            deferDiagnostics(saved);
                        } else opaque = unavailable.front();
                    }
                } catch (const NestingDepth&) {
                    opaque = unavailable.front();
                }
            }
            if (opaque) {
                restore(saved);
                const auto stop = saved.cursor.token + end;
                while (position().token < *opaque) bump();
                const auto stmt = mark();
                const auto path = compilerPath();
                for (std::size_t i = 0; i < path.end; ++i) bump();
                finish(stmt, CSTKind::NameExpression);
                finish(stmt, statement);
                while (position().token < stop) bump();
            }
            const auto node = finish(start, block);
            const auto first = saved.cursor.token;
            if (!unavailable.empty()) markRelaxedLexicalBlock(
                {source.id(), lexed.tokens[first].range.begin, lexed.tokens[first + end - 1].range.end}, block == CSTKind::Block);
            if (opaque || recoverable) markOpaque(node, saved.cursor.token, saved.cursor.token + end);
            if (block == CSTKind::Block)
                guardDiagnostics(saved, {source.id(), lexed.tokens[saved.cursor.token].range.begin, previousEnd()});
        }

        inline void topLevelBlock() {
            conditionalBlock(CSTKind::TopLevelBlock, CSTKind::CompilerStatement, [&] {
                if (!expect("{")) return;
                while (itemAfterModifiers(ModifierSite::TopLevel, {"}"})) {
                    const auto before = position();
                    topLevelItem();
                    advanceOnFailure(before);
                }
                expect("}");
            });
        }

        inline void topLevelIf() {
            auto nesting = nest();
            bump();
            const auto head = mark();
            expression(true);
            finish(head, CSTKind::IfHead);
            topLevelBlock();
            if (eat("else")) {
                if (at("if")) topLevelIf();
                else topLevelBlock();
            }
            nesting.finish(CSTKind::TopLevelIf);
        }

        inline void topLevelItem() {
            if (at("if")) {
                topLevelIf();
                return;
            }
            if (const auto* item = kind() == TokenKind::CompilerIdentifier ? compilerPath().definition : nullptr;
                item && item->topLevelStatement) {
                const auto start = mark();
                expression();
                expect(";");
                finish(start, CSTKind::CompilerStatement);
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
                if (exported) error("parse.export-section", "Write `export` before each declaration to export.");
                bump();
                finish(start, exported ? CSTKind::Error : CSTKind::VisibilitySection);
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

        inline void typedDeclaration(DeclContext context, bool cExport = false, bool explicitVisibility = false, SourceRange* nameSite = nullptr) {
            const auto start = mark();
            if (at("op")) {
                if (explicitVisibility) error("parse.operator-visibility", "Operator functions have no visibility.");
                operatorDecl(start, context, false);
                return;
            }
            typeExpression();
            if (nameSite && (kind() == TokenKind::Identifier || at("op"))) *nameSite = currentRange();
            if (at("op")) {
                if (explicitVisibility) error("parse.operator-visibility", "Operator functions have no visibility.");
                operatorDecl(start, context, true);
                return;
            }
            if (context == DeclContext::Type && at("...")) {
                if (!adjacent()) error("parse.field-pack", "The field pack marker must touch its type.");
                bump();
                if (declarationName()) fieldList_afterName();
                expect(";");
                finish(start, CSTKind::FieldDecl);
                return;
            }
            const auto name = mark();
            if (!declarationName()) {
                finish(start, CSTKind::Error);
                return;
            }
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
                    if (declaratorList_afterName(name, true, completeComptimeParameters)) expect(";");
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
                if (itemAfterModifiers(ModifierSite::Member, {"}"})) {
                    if (at("...") && text(1) == "}") takeHole();
                    else {
                        if (at("dup")) member(DeclContext::Enum);
                        enumBodyItems();
                    }
                }
                expect("}");
            }
            body.finish(CSTKind::EnumBody);
        }

        inline void enumBodyItems() {
            bool sawVariant = false, sawFailureSection = false;
            bool afterComma = enumVariants(sawVariant, sawFailureSection);
            bool afterMember = false, memberAfterComma = false, reportedOrder = false;
            std::optional<SourceRange> firstMember;
            while (itemAfterModifiers(ModifierSite::Member, {"}"})) {
                const auto before = position();
                if (afterMember && firstMember && beginsLateEnumVariant(!sawVariant || memberAfterComma)) {
                    if (!reportedOrder) {
                        error("parse.enum-member-order", "Write this member after the variants.", *firstMember);
                        reportedOrder = true;
                    }
                    afterComma = enumVariants(sawVariant, sawFailureSection);
                    afterMember = false;
                } else {
                    auto site = currentRange();
                    const auto start = position();
                    // Mark the member's name so the written type and body can still be checked.
                    member(DeclContext::Enum, firstMember ? nullptr : &site);
                    afterMember = position() != start;
                    if (!firstMember && afterMember) firstMember = site;
                    memberAfterComma = std::exchange(afterComma, false);
                }
                advanceOnFailure(before);
            }
        }

        inline bool enumVariants(bool& sawVariant, bool& sawFailureSection) {
            bool trailingComma = false;
            while (itemAfterModifiers(ModifierSite::Member, {"}"})) {
                if (at("else") && text(1) == ":") {
                    if (sawFailureSection) error("parse.enum-failure-section", "An enum has at most one failure section.");
                    sawFailureSection = true;
                    const auto marker = mark();
                    bump();
                    bump();
                    finish(marker, CSTKind::FailureSection);
                    if (!itemAfterModifiers(ModifierSite::Member, {"}"})) break;
                }
                if (kind() != TokenKind::Identifier || beginsEnumMember()) break;
                enumVariant();
                sawVariant = true;
                trailingComma = eat(",");
                if (!trailingComma) break;
            }
            return trailingComma;
        }

        inline void enumVariant() {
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
        }

        inline bool beginsLateEnumVariant(bool canEndAtBrace) {
            return lookAhead([&] {
                if (at("else") && text(1) == ":") {
                    bump();
                    bump();
                    modifiers(ModifierSite::Member);
                }
                if (kind() != TokenKind::Identifier || beginsEnumMember()) return false;
                const auto errors = diagnosticCount();
                enumVariant();
                return diagnosticCount() == errors && (at(",") || (canEndAtBrace && at("}")));
            });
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
                implementationType();
            }
            declCondition();
            if (nested || !eat(";")) memberBody(DeclContext::Impl, "{", "}");
            finish(start, nested ? CSTKind::InlineTraitImpl : CSTKind::TraitImpl);
        }

        inline void memberBody(DeclContext context, std::string_view open, std::string_view close) {
            auto nesting = nest();
            if (expect(open)) {
                modifiers(ModifierSite::Member);
                if (at("...") && text(1) == close) takeHole();
                else members(context, close);
                expect(close);
            }
            nesting.finish(CSTKind::MemberBody);
        }

        inline void members(DeclContext context, std::string_view close) {
            while (itemAfterModifiers(ModifierSite::Member, {close})) {
                const auto before = position();
                declaration(context);
                advanceOnFailure(before);
            }
        }

        inline void member(DeclContext context, SourceRange* nameSite = nullptr) {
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
                    if (nameSite) nameSite->end = previousEnd();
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
            typedDeclaration(context, false, explicitVisibility, nameSite);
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
            const bool symbolic = bracketOperator || at("if") || at("in") || binary || at("++") || at("--") || at("!") || at("..");
            if (symbolic && !hasReturnType) {
                error("parse.operator-return-type", "This operator declaration needs a return type.");
                missing("return type");
            }
            if (at("..=")) {
                error("parse.operator-name", "The end operator is written `op..`.");
                bump();
            }
            else if (bracketOperator) {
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

        inline void declarator_afterName(bool beforeBlock, UnwrapPosition position) {
            if (eat("=")) {
                unwrapLevel({.beforeBlock = beforeBlock, .unwrapPosition = position});
            }
            else if (eat(":=")) {
                expression(beforeBlock, position);
            }
            else if (at("[") || (!beforeBlock && at("{"))) {
                initializer();
            }
            else {
                error("parse.declarator-initializer", "A variable declaration needs `=`, `:=` or an initializer list.");
                missing("initializer");
            }
        }

        inline bool declaratorList_afterName(Mark start, bool topLevel, bool completeComptimeParameters,
            bool beforeBlock = false, UnwrapPosition position = UnwrapPosition::Ordinary) {
            for (;;) {
                bool complete = completeComptimeParameters;
                if (!completeComptimeParameters) {
                    skipDeepItem(currentRange().begin, RecoveryEnd::Declarator);
                } else if (topLevel) {
                    complete = recoverDeepTail(RecoveryEnd::Declarator, [&] { declarator_afterName(false, UnwrapPosition::Ordinary); });
                } else {
                    declarator_afterName(beforeBlock, position);
                }
                finish(start, CSTKind::Declarator);
                if (!eat(",")) return complete || at(";");
                start = mark();
                declarationName();
                completeComptimeParameters = declarationComptimeParameters(topLevel);
            }
        }

        inline void variableDecl(UnwrapPosition position, bool semicolon = true, bool beforeBlock = false) {
            const auto start = mark();
            typeExpression();
            const auto name = mark();
            declarationName();
            if (at("<") && adjacent()) comptimeParameters();
            declaratorList_afterName(name, false, true, beforeBlock, position);
            if (semicolon) expect(";");
            finish(start, CSTKind::VariableDecl);
        }

        inline bool beginsDestructuring() const {
            if (!at("auto")) return false;
            const std::size_t next = text(1) == "!" && adjacent(1) ? 2 : 1;
            if (text(next) == "{") return true;
            if (text(next) != "[") return false;
            if (!adjacent(next)) return true;
            const auto after = afterGroup(next);
            return after && text(after) == "=";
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

        inline void destructuring(UnwrapPosition position) {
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
            expression(false, position);
            expect(";");
            finish(start, CSTKind::Destructuring);
        }

        inline void blockContents() {
            if (!expect("{")) return;
            modifiers(ModifierSite::Statement);
            if (at("...") && text(1) == "}") {
                takeHole();
            }
            else {
                while (itemAfterModifiers(ModifierSite::Statement, {"}"})) {
                    if (at("import") || at("export") || visibility() || moduleDeclaration() || at("enum") || beginsFunction()) break;
                    const auto before = position();
                    statement();
                    advanceOnFailure(before);
                }
            }
            expect("}");
        }

        inline void statement(bool braced = true) {
            const auto position = braced ? UnwrapPosition::Ordinary : UnwrapPosition::Unbraced;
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
                jumpStatement(start, position);
            }
            else if (at("type") && text(1) != "(") {
                typeDecl(true);
            }
            else if (at("trait")) {
                traitDecl(true);
            }
            else if (expansionStatement(start)) {
                return;
            }
            else if (beginsDestructuring()) {
                destructuring(position);
            }
            else if (beginsDeclaration()) {
                variableDecl(position);
            }
            else {
                expression(false, position);
                expect(";");
                finish(start, CSTKind::ExprStmt);
            }
        }

        inline void jumpStatement(std::size_t start, UnwrapPosition position) {
            const auto keyword = text();
            bump();
            if ((keyword == "break" || keyword == "continue") && kind() == TokenKind::Label) bump();
            if (keyword != "continue" && !at(";") && !at("}") && !at("else") && !eof()) expression(false, position);
            expect(";");
            if (keyword == "return") finish(start, CSTKind::ReturnStmt);
            else if (keyword == "yield") finish(start, CSTKind::YieldStmt);
            else if (keyword == "break") finish(start, CSTKind::BreakStmt);
            else finish(start, CSTKind::ContinueStmt);
        }

        inline void controlledStatement(bool branch = false) {
            const auto start = checkpoint();
            modifiers(ModifierSite::Statement);
            const auto item = position();
            const auto begin = currentRange().begin;
            if (at("{")) {
                if (branch) branchBlock();
                else block();
            }
            else {
                if (beginsDeclaration() || beginsDestructuring() || at("trait") || (at("type") && text(1) != "("))
                    error("parse.unbraced-declaration", "A declaration used as the body needs braces.");
                statement(false);
            }
            if (branch && item != position()) guardDiagnostics(start, {source.id(), begin, previousEnd()});
        }

        inline void ifStatement(std::size_t start) {
            auto nesting = nest(start);
            bump();
            const bool parenthesized = eat("(");
            ifHead(parenthesized);
            if (parenthesized) {
                expect(")");
                controlledStatement(true);
            }
            else {
                branchBlock();
            }
            if (eat("else")) controlledStatement(true);
            nesting.finish(CSTKind::IfStmt);
        }

        inline void withForCallSpacing(bool enabled, auto parse) {
            const auto previous = std::exchange(forInitializerSpacing, enabled);
            struct Restore { bool& flag; bool previous; ~Restore() { flag = previous; } } restore{forInitializerSpacing, previous};
            parse();
        }

        inline void forInitializer(bool beforeBlock, bool recoverCallSpacing = false) {
            if (at(";")) return;
            withForCallSpacing(recoverCallSpacing, [&] {
                if (beginsDeclaration()) variableDecl(beforeBlock ? UnwrapPosition::Head : UnwrapPosition::Ordinary, false, beforeBlock);
                else loopCondition(beforeBlock);
            });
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
            // A categorized pack binding is unambiguous. An initializer trial
            // could recover to a semicolon inside the body of this loop.
            const bool packBinding = oneOf(text(at("~") ? 1 : 0), {"type", "trait", "enum"}) && beginsForBinding();
            const bool cStyle = !packBinding && (
                lookAhead([&] { forInitializer(beforeBlock); return at(";"); })
                || lookAhead([&] {
                    forInitializer(beforeBlock, true);
                    if (!eat(";")) return false;
                    withForCallSpacing(true, [&] { loopCondition(beforeBlock); });
                    return at(";");
                })
            );
            const bool construction = !packBinding && !parenthesized && !cStyle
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
                forInitializer(beforeBlock && !construction, cStyle);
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
                } else withForCallSpacing(cStyle, [&] { loopCondition(beforeBlock); });
                expect(";");
                if (!(parenthesized ? at(")") : at("{"))) expression(beforeBlock, beforeBlock ? UnwrapPosition::Head : UnwrapPosition::Ordinary);
                finish(head, CSTKind::CStyleForHead);
            } else {
                const bool typed = packBinding || beginsForBinding();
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
} // namespace AOO::Frontend::detail