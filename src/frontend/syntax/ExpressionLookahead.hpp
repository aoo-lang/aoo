#pragma once

#include <initializer_list>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include "ParserCore.hpp"
#include "CompilerIdentifiers.hpp"

namespace AOO::Frontend::detail {
    enum struct ExpressionPrecedence {
        None,
        Assignment,
        Unwrap,
        If,
        Iteration,
        Range,
        LogicalOr,
        LogicalAnd,
        BitOr,
        BitXor,
        BitAnd,
        Equality,
        Relational,
        Shift,
        Add,
        Multiply,
        Cast
    };

    struct ExpressionLookahead : ParserCore {
        using ParserCore::ParserCore;

        inline bool moduleRoot(std::size_t offset = 0) const {
            return text(offset) == "module" && text(offset + 1) == ":" && adjacent(offset + 1) && adjacent(offset + 2);
        }

    protected:
        inline bool directPathSeparator(std::size_t lookahead = 0) const {
            return text(lookahead) == ":" && adjacent(lookahead) && adjacent(lookahead + 1);
        }

        struct CompilerPath {
            std::size_t end;
            std::size_t definitionEnd;
            SourceRange range;
            const CompilerIdentifier* definition;
            CompilerIdentifierOrigin origin;
            bool modifierPath;
        };

        inline CompilerPath compilerPath(std::size_t offset = 0) const {
            auto end = offset + 1;
            bool modifierPath = true;
            while (directPathSeparator(end) && (kind(end + 1) == TokenKind::Identifier || kind(end + 1) == TokenKind::Keyword)) {
                modifierPath &= kind(end + 1) == TokenKind::Identifier;
                end += 2;
            }
            const bool qualified = end > offset + 1;
            const auto definitionEnd = offset + (qualified ? 3 : 1);
            const auto root = text(offset);
            const auto* item = compilerIdentifier(root, qualified ? text(offset + 2) : std::string_view{});
            if (end > definitionEnd && item && item->form == CompilerIdentifierForm::Call) item = nullptr;
            return {end, definitionEnd, {source.id(), tokenRange(offset).begin, tokenRange(end - 1).end}, item,
                compilerIdentifierOrigin(root, qualified), modifierPath};
        }

        inline void unavailableCompilerPath(const CompilerPath& path) {
            error("parse.compiler-declaration", "The compiler does not provide "
                + diagnosticCode(source.bytes().substr(path.range.begin, path.range.end - path.range.begin)) + ".", path.range);
        }

        inline bool compilerType(const CompilerPath& path) const {
            if (!path.definition) return false;
            using enum CompilerIdentifierForm;
            if (path.definition->form == Type) return true;
            if (path.definition->form == Value && path.end > path.definitionEnd) return true;
            // A path can continue from the result of a compiler call.
            if (path.definition->form != Call || text(path.end) != "(" || !adjacent(path.end)) return false;
            const auto after = afterGroup(path.end);
            return after && directPathSeparator(after);
        }

        inline void consumeCompilerPath(const CompilerPath& path) {
            for (std::size_t i = 0; i < path.end; ++i) bump();
        }

        inline bool recoveredCompilerArguments() const {
            return kind() == TokenKind::Invalid && adjacent() && text().starts_with('(');
        }

        inline bool consumeCompilerArguments() {
            if (recoveredCompilerArguments()) {
                bump();
                return false;
            }
            if (!at("(") || !adjacent()) return true;
            if (const auto end = afterGroup(0)) {
                for (std::size_t i = 0; i < end; ++i) bump();
                return true;
            }
            const auto lineEnd = source.bytes().find('\n', currentRange().begin);
            bump();
            while (!eof() && !oneOf(text(), {";", "}", "]", ")"}) && currentRange().begin < lineEnd) bump();
            return false;
        }

        inline void invalidCompilerPath(const CompilerPath& path, bool modifierSite) {
            const auto start = mark();
            const auto first = position().token;
            if (!path.definition) unavailableCompilerPath(path);
            else {
                const auto name = diagnosticCode(source.bytes().substr(path.range.begin, path.range.end - path.range.begin));
                error("parse.compiler-declaration", name + (modifierSite ? " is neither a type nor a modifier." : " isn't a type."), path.range);
            }
            consumeCompilerPath(path);
            const bool paired = consumeCompilerArguments();
            const auto node = finish(start, modifierSite ? CSTKind::IgnoredCompilerModifier : CSTKind::Error);
            // Conditional blocks can retain their parsed bodies when this whole path was recovered.
            if (paired) markOpaque(node, first, position().token);
        }

        enum struct ModifierSite { Statement, ParameterOrCapture, Member, TopLevel };

        inline void modifiers(ModifierSite site) {
            if (kind() != TokenKind::CompilerIdentifier && kind() != TokenKind::Invalid) return;
            const auto preceding = previousRange();
            for (;;) {
                if (kind() == TokenKind::Invalid && at("#")) {
                    // The lexer has already reported the missing name.
                    const auto start = mark();
                    bump();
                    finish(start, CSTKind::IgnoredCompilerModifier);
                    continue;
                }
                if (kind() != TokenKind::CompilerIdentifier) break;
                const auto path = compilerPath();
                const bool foreign = path.modifierPath && !path.definition && path.origin == CompilerIdentifierOrigin::Foreign;
                if (!foreign && (site == ModifierSite::Statement || compilerType(path)
                    || (site == ModifierSite::TopLevel && path.definition && path.definition->topLevelStatement))) break;
                if (!foreign) {
                    invalidCompilerPath(path, true);
                    if (site == ModifierSite::Member || site == ModifierSite::TopLevel) eat(";");
                    continue;
                }
                const auto start = mark();
                const auto first = position().token;
                consumeCompilerPath(path);
                const auto arguments = currentRange();
                const bool diagnosed = recoveredCompilerArguments();
                if (!consumeCompilerArguments()) {
                    if (!diagnosed) error("parse.compiler-modifier-brackets", "An argument list here needs matching brackets.", arguments);
                    finish(start, CSTKind::IgnoredCompilerModifier);
                    continue;
                }
                const auto node = finish(start, CSTKind::IgnoredCompilerModifier);
                markOpaque(node, first, position().token);
                modifierWarning(ignoredCompilerIdentifier, "Ignoring the compiler extension "
                    + diagnosticCode(source.bytes().substr(path.range.begin, path.range.end - path.range.begin)) + ".",
                    {source.id(), path.range.begin, previousEnd()});
            }
            // Missing-token diagnostics refer to the last token of the retained syntax.
            restorePrevious(preceding);
        }

        inline bool itemAfterModifiers(ModifierSite site, std::initializer_list<std::string_view> ends) {
            modifiers(site);
            return !eof() && !oneOf(text(), ends);
        }

        using Precedence = ExpressionPrecedence;
        using enum ExpressionPrecedence;

        enum struct UnwrapPosition { Ordinary, Unbraced, Head, DeclarationHead, ValueIfBranch };

        struct Context {
            bool beforeBlock = false;
            bool comptime = false;
            bool beforeDeclarationBody = false;
            bool beforeLoopIn = false;
            UnwrapPosition unwrapPosition = UnwrapPosition::Ordinary;
        };

        mutable std::vector<std::optional<std::size_t>> groupEnds;

        static inline bool oneOf(std::string_view word, std::initializer_list<std::string_view> choices) {
            for (const auto choice : choices) {
                if (word == choice) return true;
            }
            return false;
        }

        inline void required(std::string_view spelling, std::string_view message) {
            error("parse.expected-token", std::string(message));
            missing(spelling);
        }

        inline bool boundary() const {
            return eof()
                || kind() == TokenKind::InterpolationEnd
                || kind() == TokenKind::FormatEnd
                || oneOf(text(), {")", "]", "}", ";", ",", "else", "=>"});
        }

        inline void name(bool path = false) {
            if (kind() == TokenKind::Identifier || (path && oneOf(text(), {"type", "trait", "enum", "module"}))) {
                bump();
            } else {
                required("identifier", "Expected a name.");
            }
        }

        template<typename Item, typename Done>
        inline void list(Item item, Done done, std::optional<ModifierSite> site = {}) {
            for (;;) {
                if (site) modifiers(*site);
                if (eof() || done()) return;
                const auto prior = position();
                item();
                if (done()) return;
                if (eat(",")) continue;
                if (boundary() || hasGreater()) return;
                if (prior == position()) {
                    const auto bad = mark();
                    bump();
                    finish(bad, CSTKind::Error);
                }
                else {
                    required(",", "Expected `,` between list items.");
                }
            }
        }

        inline bool typeStart(std::size_t offset = 0) const {
            const auto token = text(offset);
            return kind(offset) == TokenKind::Identifier
                || kind(offset) == TokenKind::CompilerIdentifier
                || token == "\"C\""
                || moduleRoot(offset)
                || oneOf(token, {"void", "auto", "^", "type", "(", "["});
        }

        inline bool operandStart(Context context) const {
            const auto token = text();
            if (context.beforeBlock && token == "{") return false;
            const auto category = kind();
            return typeStart()
                || category == TokenKind::Integer
                || category == TokenKind::Float
                || category == TokenKind::String
                || category == TokenKind::Character
                || category == TokenKind::Label
                || category == TokenKind::CompilerIdentifier
                || category == TokenKind::FormatStart
                || oneOf(token, {"+", "-", "!", "~", "*", "&", "dup", "self", "match", "if", "in", "{"});
        }

        inline std::string_view labelTarget() const {
            if (kind() == TokenKind::Label && text(1) == ":") return text(2);
            return {};
        }

        inline void label() {
            if (kind() != TokenKind::Label) return;
            const auto start = mark();
            bump();
            labelSeparator();
            finish(start, CSTKind::Label);
        }

        inline std::size_t afterGroup(std::size_t opening) const {
            const auto first = position().token;
            if (groupEnds.empty()) groupEnds.resize(lexed.tokens.size());
            if (const auto cached = groupEnds[first + opening]) return *cached ? *cached - first : 0;
            std::vector<std::pair<std::size_t, char>> closers;
            for (auto i = opening; kind(i) != TokenKind::End; ++i) {
                const auto category = kind(i);
                if (category == TokenKind::FormatStart) {
                    std::size_t formats = 1;
                    while (kind(++i) != TokenKind::End) {
                        if (kind(i) == TokenKind::FormatStart) ++formats;
                        if (kind(i) == TokenKind::FormatEnd && --formats == 0) break;
                    }
                    if (kind(i) == TokenKind::End) break;
                    continue;
                }
                if (category != TokenKind::Punctuation) continue;
                const auto token = text(i);
                if (token == "(") closers.emplace_back(first + i, ')');
                else if (token == "[") closers.emplace_back(first + i, ']');
                else if (token == "{") closers.emplace_back(first + i, '}');
                else if (oneOf(token, {")", "]", "}"})) {
                    if (closers.empty() || closers.back().second != token.front()) break;
                    groupEnds[closers.back().first] = first + i + 1;
                    closers.pop_back();
                    if (closers.empty()) return i + 1;
                }
            }
            for (const auto& [start, close] : closers) groupEnds[start] = 0;
            return 0;
        }

        inline bool beginsValueComptimeArguments() const {
            return valueComptimeArgs({});
        }

        static inline bool assignmentOperator(std::string_view token) {
            return oneOf(token, {"=", ":=", "+=", "-=", "*=", "/=", "%=", "<<=", ">>=", "&=", "^=", "|="});
        }

        static inline Precedence precedence(std::string_view token) {
            if (token == "as") return Cast;
            if (oneOf(token, {"*", "/", "%"})) return Multiply;
            if (oneOf(token, {"+", "-"})) return Add;
            if (oneOf(token, {"<<", ">>"})) return Shift;
            if (oneOf(token, {"<", "<=", ">", ">=", "in"})) return Relational;
            if (oneOf(token, {"==", "!="})) return Equality;
            if (token == "&") return BitAnd;
            if (token == "^") return BitXor;
            if (token == "|") return BitOr;
            if (token == "&&") return LogicalAnd;
            if (token == "||") return LogicalOr;
            if (oneOf(token, {"..", "..="})) return Range;
            return assignmentOperator(token) ? Assignment : None;
        }

        static inline bool comptimeFollower(std::string_view next, bool nested) {
            if (nested && (next.starts_with('>') || next == "..." || next == "?")) return true;
            const auto level = precedence(next);
            return level >= Range
                || oneOf(
                    next,
                    {
                        "(",
                        ")",
                        "[",
                        "]",
                        "{",
                        "}",
                        ".",
                        ":",
                        "->",
                        ";",
                        ",",
                        "=>",
                        "!",
                        "?",
                        "??",
                        "else"
                    }
                );
        }

        inline bool valueComptimeArgs(Context context) const {
            if (!at("<") || !adjacent()) return false;
            std::size_t depth = 1;
            std::vector<std::size_t> named;
            for (std::size_t i = 1; kind(i) != TokenKind::End; ++i) {
                const auto token = text(i);
                if (kind(i) == TokenKind::FormatStart) return false;
                if (oneOf(token, {"(", "[", "{"})) {
                    const auto after = afterGroup(i);
                    if (after == 0) return false;
                    i = after - 1;
                }
                else if (token == "..." && adjacent(i + 1) && foldOperator(text(i + 1))) ++i;
                else if (token == "<") ++depth;
                else if (token.starts_with('>')) {
                    if (depth == 1 && (oneOf(token, {">>", ">>=", ">="}) && !context.comptime)) {
                        if (token == ">>=") return false;
                        continue;
                    }
                    std::size_t part = 0;
                    while (part < token.size() && token[part] == '>') {
                        ++part;
                        if (!named.empty() && named.back() == depth) named.pop_back();
                        if (--depth == 0) {
                            return comptimeFollower(
                                part == token.size() ? text(i + 1) : token.substr(part),
                                context.comptime
                            );
                        }
                    }
                }
                else if (
                    (token == ":=" || token == "=")
                    && kind(i - 1) == TokenKind::Identifier
                    && i >= 2
                    && oneOf(text(i - 2), {"<", ","})
                ) {
                    if (named.empty() || named.back() != depth) named.push_back(depth);
                }
                else if (token == "," && !named.empty() && named.back() == depth) named.pop_back();
                else if (token == ";" && !named.empty() && named.back() == depth) continue;
                else if (assignmentOperator(token) || oneOf(token, {";", "=>", "&&", "||", ")", "]", "}"})) {
                    return false;
                }
            }
            return false;
        }

        static inline bool foldOperator(std::string_view token) {
            return oneOf(token, {"+", "-", "*", "/", "%", "<<", ">>", "&", "|", "^", "&&", "||"});
        }
    };
} // namespace AOO::Frontend::detail