#pragma once

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

#ifndef _WIN32
    #include <unicode/uchar.h>
    #include <unicode/unorm2.h>
    #include <unicode/ustring.h>
#endif

#include "builtinNames.hpp"
#include "CompilerIdentifiers.hpp"
#include "literals.hpp"
#include "source.hpp"
#include "utf8.hpp"

namespace AOO::Frontend::detail {

    inline char byteAt(std::string_view input, std::size_t pos) {
        return pos < input.size() ? input[pos] : '\0';
    }

    inline bool isDecimal(char c) {
        return c >= '0' && c <= '9';
    }

    inline int digitValue(char c) {
        if (isDecimal(c)) return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    }

    inline bool isDigit(char c, int base) {
        const auto value = digitValue(c);
        return value >= 0 && value < base;
    }

    inline constexpr std::string_view keywords[] = {
        "as",
        "auto",
        "break",
        "continue",
        "dup",
        "else",
        "enum",
        "export",
        "for",
        "if",
        "import",
        "in",
        "match",
        "module",
        "op",
        "private",
        "public",
        "return",
        "self",
        "trait",
        "type",
        "void",
        "yield",
    };

    struct Symbol {
        std::string_view spelling;
        TokenKind kind = TokenKind::Operator;
    };

    // Check longer spellings first to preserve the maximal token at every boundary.
    inline constexpr Symbol symbols[] = {
        {"<<="},
        {">>="},
        {"..="},
        {"..."},
        {"++"},
        {"--"},
        {"<<"},
        {">>"},
        {"<="},
        {">="},
        {"=="},
        {"!="},
        {"&&"},
        {"||"},
        {"~>"},
        {"+="},
        {"-="},
        {"*="},
        {"/="},
        {"%="},
        {"&="},
        {"^="},
        {"|="},
        {"??"},
        {"->"},
        {".."},
        {":=", TokenKind::Punctuation},
        {"=>", TokenKind::Punctuation},
        {"+"},
        {"-"},
        {"*"},
        {"/"},
        {"%"},
        {"<"},
        {">"},
        {"&"},
        {"|"},
        {"^"},
        {"!"},
        {"~"},
        {"="},
        {"?"},
        {"."},
        {"(", TokenKind::Punctuation},
        {")", TokenKind::Punctuation},
        {"[", TokenKind::Punctuation},
        {"]", TokenKind::Punctuation},
        {"{", TokenKind::Punctuation},
        {"}", TokenKind::Punctuation},
        {",", TokenKind::Punctuation},
        {";", TokenKind::Punctuation},
        {":", TokenKind::Punctuation},
    };

    inline std::size_t identifierEnd(std::string_view input, std::size_t start) {
        if (start == input.size()) return start;
        const auto first = decodeUTF8(input, start);
        if (first.value != '_' && !u_hasBinaryProperty(first.value, UCHAR_XID_START)) return start;

        auto end = start + first.width;
        while (end < input.size()) {
            const auto next = decodeUTF8(input, end);
            if (!u_hasBinaryProperty(next.value, UCHAR_XID_CONTINUE)) break;
            end += next.width;
        }
        return end;
    }

    struct Scanner {
        explicit inline Scanner(const SourceFile& source) : file(source.id()), input(source.bytes()) {}

        inline LexResult scan() {
            for (std::size_t offset = 0; offset < input.size();) {
                const auto scalar = decodeUTF8(input, offset);
                if (scalar.value < 0) {
                    error("lex.invalid-utf8", "Invalid UTF-8 at byte offset " + std::to_string(offset) + ".", offset, offset + 1);
                }
                else if (scalar.value == 0xfeff) {
                    if (offset == 0) pos = scalar.width;
                    else error("lex.misplaced-bom", "A byte order mark is only allowed at the start of the file.", offset, offset + scalar.width);
                }
                offset += scalar.width;
            }

            while (pos < input.size() || !formats.empty()) {
                if (!formats.empty()) scanFormat();
                else {
                    skipTrivia();
                    if (pos < input.size()) scanToken();
                }
            }
            emit(TokenKind::End, input.size(), input.size());
            return std::move(result);
        }

    private:
        FileID file;
        std::string_view input;
        std::size_t pos = 0;
        std::size_t previousEnd = 0;
        bool nonRawInterpolation = false;
        bool foreignArguments = false;
        bool probingForeignFormat = false;
        LexResult result;
        std::unordered_set<std::size_t> unclosedForeignGroups;

        struct Interpolation {
            std::size_t begin;
            std::size_t braces = 0;
            bool hasTokens = false;
        };
        struct Format {
            std::size_t begin, fence, textStart;
            bool raw, cString, enclosingRestriction;
            std::optional<Interpolation> interpolation{};
        };
        std::vector<Format> formats;

        inline void emit(TokenKind kind, std::size_t begin, std::size_t end) {
            result.tokens.push_back({kind, {file, begin, end}, {file, previousEnd, begin}, {file, end, end}});
            previousEnd = end;
        }

        inline void error(std::string code, std::string message, std::size_t begin, std::size_t end, std::string help = {}) {
            if (foreignArguments && code != "lex.unterminated-literal" && code != "lex.unterminated-comment") return;
            result.diagnostics.push_back({std::move(code), std::move(message), {file, begin, end}, {}, DiagnosticSeverity::Error, {}, std::move(help)});
        }

        inline void skipTrivia(bool interpolation = false, bool allowLineBreak = true) {
            while (pos < input.size()) {
                const auto width = lineBreakWidth(input, pos);
                if (width != 0) {
                    if (!allowLineBreak) {
                        error("lex.interpolation-line-break", "A line break is only allowed in a raw formatted string interpolation.", pos, pos + width);
                    }
                    pos += width;
                    continue;
                }
                if (input[pos] == ' ' || input[pos] == '\t' || input[pos] == '\r') {
                    ++pos;
                    continue;
                }
                const auto tail = input.substr(pos);
                if (!tail.starts_with("//") && !tail.starts_with("/*")) break;

                const auto commentStart = pos;
                pos += 2;
                if (tail.starts_with("//")) {
                    while (pos < input.size() && lineBreakWidth(input, pos) == 0) ++pos;
                    if (!foreignArguments && tail.starts_with("///") && !tail.starts_with("////"))
                        result.documentation.push_back({file, commentStart, pos});
                }
                else {
                    const auto close = input.find("*/", pos);
                    if (close == std::string_view::npos) {
                        pos = input.size();
                        error("lex.unterminated-comment", "Unterminated block comment.", commentStart, pos);
                    }
                    else {
                        pos = close + 2;
                    }
                }
                if (interpolation) {
                    error("lex.interpolation-comment", "Comments are not allowed in an interpolation.", commentStart, pos);
                }
                if (!allowLineBreak) {
                    for (auto offset = commentStart; offset < pos;) {
                        const auto commentWidth = lineBreakWidth(input, offset);
                        if (commentWidth != 0) {
                            error("lex.interpolation-line-break", "A line break is only allowed in a raw formatted string interpolation.", offset, offset + commentWidth);
                            offset += commentWidth;
                        }
                        else {
                            ++offset;
                        }
                    }
                }
            }
        }

        inline void scanToken() {
            if (scanLiteral()) return;

            const auto begin = pos;
            if (isDecimal(input[pos])) {
                scanNumber();
                return;
            }

            const bool compilerIdentifier = input[pos] == '#';
            const auto nameBegin = begin + static_cast<std::size_t>(compilerIdentifier);
            const auto nameEnd = identifierEnd(nameBegin);
            if (nameEnd > nameBegin) {
                checkIdentifier(nameBegin, nameEnd);
                const auto word = input.substr(nameBegin, nameEnd - nameBegin);
                const auto kind = compilerIdentifier ?
                    TokenKind::CompilerIdentifier
                    : isKeyword(word) ?
                        TokenKind::Keyword
                        : TokenKind::Identifier;
                pos = nameEnd;
                emit(kind, begin, pos);
                if (compilerIdentifier && !foreignArguments) scanForeignCall(input.substr(begin, pos - begin));
                return;
            }

            const auto tail = input.substr(begin);
            for (const auto& symbol : symbols) {
                if (tail.starts_with(symbol.spelling)) {
                    pos += symbol.spelling.size();
                    emit(symbol.kind, begin, pos);
                    return;
                }
            }

            const auto scalar = decodeUTF8(input, begin);
            pos += scalar.width;
            if (input[begin] == '@' || input[begin] == '$' || input[begin] == '`') {
                error("lex.reserved-character", "This character is reserved for macros.", begin, pos);
            }
            else if (compilerIdentifier) {
                error("lex.compiler-identifier", "Expected an identifier immediately after `#`.", begin, pos);
            }
            else if (scalar.value >= 0 && scalar.value != 0xfeff) {
                error("lex.unexpected-character", "Unexpected character outside a comment or literal.", begin, pos);
            }
            emit(TokenKind::Invalid, begin, pos);
        }

        inline void scanForeignCall(std::string_view root) {
            if (byteAt(input, pos) != ':' || compilerIdentifierOrigin(root, true) != CompilerIdentifierOrigin::Foreign) return;
            auto end = pos;
            while (byteAt(input, end) == ':') {
                const auto start = end + 1;
                end = identifierEnd(start);
                if (end == start || isKeyword(input.substr(start, end - start))) return;
            }
            if (byteAt(input, end) != '(') return;
            while (pos < end) scanToken();
            scanForeignArguments();
        }

        inline void scanForeignArguments() {
            const auto opening = pos;
            const auto firstToken = result.tokens.size();
            const auto firstDiagnostic = result.diagnostics.size();
            std::vector<std::pair<char, std::size_t>> groups;
            std::optional<std::size_t> mismatch;
            foreignArguments = true;
            if (!unclosedForeignGroups.contains(opening)) {
                while (pos < input.size()) {
                    skipTrivia();
                    if (pos == input.size()) break;
                    scanToken();
                    const auto& token = result.tokens.back();
                    if (token.kind != TokenKind::Punctuation || token.range.end - token.range.begin != 1) continue;
                    const auto byte = input[token.range.begin];
                    if (byte == '(') groups.emplace_back(')', token.range.begin);
                    else if (byte == '[') groups.emplace_back(']', token.range.begin);
                    else if (byte == '{') groups.emplace_back('}', token.range.begin);
                    else if (byte == ')' || byte == ']' || byte == '}') {
                        if (groups.back().first != byte) {
                            mismatch = token.range.begin;
                            break;
                        }
                        groups.pop_back();
                        if (groups.empty()) {
                            foreignArguments = false;
                            return;
                        }
                    }
                }
            }
            foreignArguments = false;

            if (result.diagnostics.size() == firstDiagnostic && !mismatch)
                for (const auto& group : groups) unclosedForeignGroups.insert(group.second);

            // Recover locally after an unfinished group, leaving later source for the ordinary scanner.
            auto lineEnd = opening + 1;
            while (lineEnd < input.size() && lineBreakWidth(input, lineEnd) == 0) ++lineEnd;
            pos = lineEnd;
            if (mismatch && *mismatch < lineEnd) {
                auto close = *mismatch;
                while (close < lineEnd && std::string_view{"]} \t"}.contains(input[close])) ++close;
                if (close < lineEnd && input[close] == ')') pos = close + 1;
                else if (groups.size() == 1) pos = *mismatch;
            }
            result.tokens.resize(firstToken);
            previousEnd = opening;
            emit(TokenKind::Invalid, opening, pos);
            // The ordinary scanner will report issues beyond the recovered range.
            const auto first = result.diagnostics.begin() + firstDiagnostic;
            result.diagnostics.erase(std::remove_if(first, result.diagnostics.end(), [&](const auto& issue) { return issue.range.begin >= pos; }),
                result.diagnostics.end());
            if (result.diagnostics.size() == firstDiagnostic)
                error("parse.compiler-modifier-brackets", "An argument list here needs matching brackets.", opening, opening + 1);
        }

        inline bool scanForeignFormat(std::size_t begin, std::size_t quoteAt, bool raw, std::size_t fence) {
            const auto firstToken = result.tokens.size();
            const auto firstDiagnostic = result.diagnostics.size();
            const auto outerFormats = formats.size();
            const auto outerRestriction = nonRawInterpolation;
            pos = quoteAt + 1;
            emit(TokenKind::FormatStart, begin, pos);
            formats.push_back({begin, fence, pos, raw, false, outerRestriction});
            probingForeignFormat = true;
            bool closed = false;
            while (formats.size() > outerFormats) {
                const bool outerText = formats.size() == outerFormats + 1 && !formats.back().interpolation;
                scanFormat();
                closed = outerText && formats.size() == outerFormats && result.tokens.back().kind == TokenKind::FormatEnd;
            }
            probingForeignFormat = false;
            result.tokens.resize(firstToken);
            result.diagnostics.resize(firstDiagnostic);
            previousEnd = firstToken ? result.tokens.back().range.end : 0;
            if (closed) emit(TokenKind::String, begin, pos);
            else pos = begin;
            return closed;
        }

        inline bool scanForeignLiteral(std::size_t begin, std::size_t quoteAt, char quote, bool raw, bool formatted, std::size_t fence) {
            const auto close = raw ? std::string_view::npos : literals::findQuoteOnLine(input, quoteAt + 1, quote);
            if (formatted && (raw || close != std::string_view::npos) && scanForeignFormat(begin, quoteAt, raw, fence)) return true;
            if (raw) {
                pos = quoteAt + 1;
                scanQuoted(begin, quote, true, false, fence);
                return true;
            }
            if (close != std::string_view::npos) {
                pos = close + 1;
                emit(quote == '\'' ? TokenKind::Character : TokenKind::String, begin, pos);
                return true;
            }
            if (begin != quoteAt) return false;
            pos = quoteAt + 1;
            emit(TokenKind::Invalid, begin, pos);
            return true;
        }

        inline bool scanLiteral() {
            const auto begin = pos;
            auto quoteAt = pos;

            while (quoteAt < input.size() && literals::isPrefix(input[quoteAt])) ++quoteAt;
            const auto prefix = input.substr(begin, quoteAt - begin);
            const auto afterFence = prefix.empty() ? quoteAt : literals::fenceEnd(input, quoteAt);
            if (afterFence == input.size()) return false;

            const char quote = input[afterFence];
            const auto fence = afterFence - quoteAt;
            if (foreignArguments && !probingForeignFormat && (quote == '\'' || quote == '"'))
                return scanForeignLiteral(begin, afterFence, quote, quote == '"' && prefix.contains('r'), quote == '"' && prefix.contains('f'), fence);

            if (quote == '\'' && fence == 0) {
                const auto name = afterFence + 1;
                const auto end = identifierEnd(name);
                if (end != name && (end == input.size() || input[end] != '\'')) {
                    if (!prefix.empty()) return false;
                    pos = end;
                    checkIdentifier(name, end);
                    if (isKeyword(input.substr(name, end - name))) {
                        error("lex.keyword-label", "A keyword cannot be used as a label.", begin, end);
                    }
                    emit(TokenKind::Label, begin, end);
                    return true;
                }

                pos = name;
                if (!prefix.empty()) {
                    error("lex.character-prefix", "A character literal cannot have a prefix.", begin, pos);
                }
                scanQuoted(begin, quote, false, false, 0);
                return true;
            }

            if (quote != '"') return false;

            const bool raw = prefix.contains('r');
            const bool cString = prefix.contains('c');
            const bool formatted = prefix.contains('f');
            pos = afterFence + 1;

            if (!(prefix.empty() || prefix == "c" || prefix == "f" || prefix == "r" || prefix == "cr" || prefix == "fr")) {
                error("lex.string-prefix", "A string prefix must be `c`, `f`, `r`, `cr`, or `fr`.", begin, pos);
            }
            else if (fence != 0 && !raw) {
                error("lex.string-fence", "Only a raw string can have a fence.", quoteAt, afterFence);
            }

            if (formatted) {
                emit(TokenKind::FormatStart, begin, pos);
                formats.push_back({begin, fence, pos, raw || fence != 0, cString, nonRawInterpolation});
            } else scanQuoted(begin, quote, raw || fence != 0, cString, fence);
            return true;
        }

        inline bool scanEscape(bool formattedText) {
            const auto begin = pos++;
            if (pos == input.size() || lineBreakWidth(input, pos) != 0) {
                error("lex.incomplete-escape", "A backslash must be followed by an escape character.", begin, pos);
                return false;
            }

            switch (input[pos]) {
                case '0':
                    ++pos;
                    return true;
                case 'n':
                case 'r':
                case 't':
                case '\\':
                case '"':
                case '\'':
                    ++pos;
                    return false;
                case 'x': {
                    ++pos;
                    const auto digits = pos;
                    unsigned value = 0;
                    while (pos < input.size() && pos - digits < 2 && literals::hexValue(input[pos]) >= 0) {
                        value = 16 * value + static_cast<unsigned>(literals::hexValue(input[pos++]));
                    }
                    if (pos - digits == 2) return value == 0;
                    error("lex.byte-escape", "A byte escape requires exactly two hexadecimal digits.", begin, pos);
                    return false;
                }
                case 'u': {
                    ++pos;
                    if (pos == input.size() || input[pos] != '{') {
                        error("lex.unicode-escape", "Write the hexadecimal digits of a Unicode escape inside `{` and `}`.", begin, pos);
                        return false;
                    }
                    const auto digits = ++pos;
                    unsigned value = 0;
                    while (pos < input.size() && literals::hexValue(input[pos]) >= 0) {
                        if (pos - digits < 6) value = 16 * value + static_cast<unsigned>(literals::hexValue(input[pos]));
                        ++pos;
                    }
                    const auto count = pos - digits;
                    if (pos == input.size() || input[pos] != '}') {
                        error(
                            "lex.unicode-escape",
                            "A Unicode escape requires one to six hexadecimal digits and a closing `}`.",
                            begin,
                            pos
                        );
                    }
                    else {
                        ++pos;
                        if (count == 0 || count > 6) {
                            error("lex.unicode-escape", "A Unicode escape requires one to six hexadecimal digits.", begin, pos);
                        }
                        else if (value > 0x10FFFF || (value >= 0xD800 && value <= 0xDFFF)) {
                            error("lex.unicode-scalar", "A Unicode escape must name a Unicode scalar value.", begin, pos);
                        }
                        else {
                            return value == 0;
                        }
                    }
                    return false;
                }
                default: {
                    const auto byte = input[pos];
                    pos += scalarWidth(pos);
                    if (formattedText && (byte == '{' || byte == '}')) {
                        const bool opening = byte == '{';
                        const std::string replacement = opening ? "{{" : "}}";
                        error("lex.unknown-escape", "Unknown escape sequence.", begin, pos, opening
                            ? "Write `{{` for a literal opening brace in a formatted string."
                            : "Write `}}` for a literal closing brace in a formatted string.");
                        result.diagnostics.back().fixes.push_back({"Replace " + diagnosticCode(input.substr(begin, pos - begin))
                            + " with " + diagnosticCode(replacement), {{{file, begin, pos}, replacement}}, true});
                    }
                    else error("lex.unknown-escape", "Unknown escape sequence.", begin, pos);
                    return false;
                }
            }
        }

        // Return true when formatted text pauses at the start of an interpolation.
        inline bool scanQuoted(std::size_t begin, char quote, bool raw, bool cString, std::size_t fence, std::optional<std::size_t> textStart = {}) {
            const bool character = quote == '\'';
            const auto kind = character ? TokenKind::Character : TokenKind::String;
            std::size_t units = 0;

            while (pos < input.size()) {
                const char byte = input[pos];
                if (byte == quote) {
                    const auto close = raw ? literals::fenceEnd(input, pos + 1) : pos + 1;
                    if (close - (pos + 1) == fence) {
                        if (textStart) {
                            emit(TokenKind::FormatText, *textStart, pos);
                            emit(TokenKind::FormatEnd, pos, close);
                        }
                        else {
                            if (character && units != 1) {
                                error(
                                    "lex.character-size",
                                    "A character literal must hold exactly one character or escape.",
                                    begin,
                                    close
                                );
                            }
                            emit(kind, begin, close);
                        }
                        pos = close;
                        return false;
                    }

                    pos = close;
                    continue;
                }

                if (const auto lineBreak = lineBreakWidth(input, pos); !raw && lineBreak != 0) {
                    const auto next = pos + lineBreak;
                    error("lex.literal-line-break", "A line break in a non-raw literal must be written as an escape.", pos, next);
                    // Recover across the next line only when its first unescaped
                    // quote looks like the end of this literal.
                    const auto closing = literals::findQuoteOnLine(input, next, quote);
                    if (closing == std::string_view::npos || !literals::looksLikeLiteralEnd(input, closing + 1)) {
                        if (textStart) emit(TokenKind::FormatText, *textStart, pos);
                        else emit(kind, begin, pos);
                        return false;
                    }
                    pos = next;
                    continue;
                }
                else if (lineBreak != 0 && nonRawInterpolation) {
                    error(
                        "lex.interpolation-line-break",
                        "A line break is allowed in an interpolation only inside a raw formatted string.",
                        pos,
                        pos + lineBreak
                    );
                    pos += lineBreak;
                    continue;
                }

                if (textStart && (byte == '{' || byte == '}')) {
                    if (pos + 1 < input.size() && input[pos + 1] == byte) {
                        pos += 2;
                    }
                    else if (byte == '{') {
                        emit(TokenKind::FormatText, *textStart, pos);
                        emit(TokenKind::InterpolationStart, pos, pos + 1);
                        ++pos;
                        return true;
                    }
                    else {
                        error("lex.format-brace", "A literal `}` must be escaped in formatted text.", pos, pos + 1, "Write `}}` for a literal closing brace.");
                        ++pos;
                    }
                    continue;
                }

                const auto unitStart = pos;
                bool nul = byte == '\0';
                if (!raw && byte == '\\') nul = scanEscape(textStart.has_value());
                else pos += scalarWidth(pos);
                if (cString && nul) {
                    error("lex.c-string-nul", "A C string cannot contain U+0000.", unitStart, pos);
                }
                if (character) ++units;
            }

            error("lex.unterminated-literal", "Unterminated literal.", begin, pos);
            if (textStart) emit(TokenKind::FormatText, *textStart, pos);
            else emit(kind, begin, pos);
            return false;
        }

        inline void closeFormat() {
            nonRawInterpolation = formats.back().enclosingRestriction;
            formats.pop_back();
        }

        inline void scanFormat() {
            // A nested formatted string pushes another frame when scanToken reads its opening quote.
            auto& format = formats.back();
            if (format.interpolation) scanInterpolation(format);
            else if (scanQuoted(format.begin, '"', format.raw, format.cString, format.fence, format.textStart)) {
                format.interpolation.emplace(pos - 1);
                nonRawInterpolation = !format.raw || format.enclosingRestriction;
            } else closeFormat();
        }

        inline void resumeFormat(Format& format) {
            format.textStart = pos;
            format.interpolation.reset();
            nonRawInterpolation = format.enclosingRestriction;
        }

        inline void scanInterpolation(Format& format) {
            auto& interpolation = *format.interpolation;
            skipTrivia(true, !nonRawInterpolation);
            if (pos == input.size()) {
                error("lex.unterminated-interpolation", "Unterminated formatted string interpolation.", interpolation.begin, pos);
                closeFormat();
                return;
            }
            if (input[pos] == '"') {
                // An ordinary quoted token in an interpolation needs its own
                // closing quote on the same line. Otherwise a matching outer
                // fence can recover a missing interpolation brace.
                const auto close = format.raw ? literals::fenceEnd(input, pos + 1) : pos + 1;
                if (close - pos - 1 == format.fence && literals::looksLikeLiteralEnd(input, close) && literals::findQuoteOnLine(input, pos + 1, '"') == std::string_view::npos) {
                    error(
                        "lex.unterminated-interpolation",
                        "Expected a closing `}` before the formatted string ends.",
                        interpolation.begin,
                        close
                    );
                    resumeFormat(format);
                    return;
                }
            }
            if (input[pos] == '}') {
                if (interpolation.braces == 0) {
                    if (!interpolation.hasTokens) {
                        error(
                            "lex.empty-interpolation",
                            "A formatted string interpolation must contain an expression.",
                            interpolation.begin,
                            pos + 1
                        );
                    }
                    emit(TokenKind::InterpolationEnd, pos, pos + 1);
                    ++pos;
                    resumeFormat(format);
                    return;
                }
                --interpolation.braces;
            }
            else if (input[pos] == '{') ++interpolation.braces;

            interpolation.hasTokens = true;
            scanToken();
        }

        inline void scanNumber() {
            const auto begin = pos;
            int base = 10;
            if (input[pos] == '0') {
                const auto prefix = byteAt(input, pos + 1);
                int prefixedBase = 10;
                switch (prefix) {
                    case 'x':
                    case 'X': prefixedBase = 16; break;
                    case 'b':
                    case 'B': prefixedBase = 2; break;
                    case 'o':
                    case 'O': prefixedBase = 8; break;
                }
                if (prefixedBase != 10) {
                    const auto afterPrefix = pos + 2;
                    const auto next = byteAt(input, afterPrefix);
                    const auto identifier = identifierEnd(afterPrefix);
                    if (prefix >= 'A' && prefix <= 'Z') {
                        bool resemblesLiteral = identifier == afterPrefix;
                        if (prefix == 'X' && isDigit(next, 16)) {
                            auto hexEnd = afterPrefix + 1;
                            while (isDigit(byteAt(input, hexEnd), 16) || byteAt(input, hexEnd) == '\'') ++hexEnd;

                            const auto tail = input.substr(hexEnd);
                            const auto exponentStart = byteAt(input, hexEnd + 1);
                            const bool hasExponent = (tail.starts_with('p') || tail.starts_with('P')) && (isDecimal(exponentStart) || exponentStart == '+' || exponentStart == '-');
                            const bool hasSuffix = std::ranges::any_of(
                                integerSuffixes,
                                [&](std::string_view suffix) {
                                    return tail.starts_with(suffix);
                                }
                            );
                            resemblesLiteral = resemblesLiteral || hexEnd >= identifier || hasExponent || hasSuffix;
                        }
                        if (resemblesLiteral) {
                            error("lex.base-prefix-case", "Use a lowercase base prefix (`0x`, `0b` or `0o`).", pos, afterPrefix);
                        }
                    }
                    else if (isDigit(next, prefixedBase) || identifier == afterPrefix) {
                        base = prefixedBase;
                    }
                    else if (!isKeyword(input.substr(pos + 1, identifier - pos - 1))) {
                        // Keep the following identifier intact when the prefix has no digits.
                        error("lex.missing-base-digits", "A base prefix must be followed by a digit.", begin, afterPrefix);
                    }
                }
            }

            if (base != 10) pos += 2;
            const auto digitStart = pos;
            const auto integerDigits = scanDigits(base);
            if (integerDigits == 0) {
                error("lex.missing-base-digits", "A base prefix must be followed by a digit.", begin, pos);
            }
            else if (base == 10 && integerDigits > 1 && input[digitStart] == '0') {
                error("lex.leading-zero", "A multi-digit decimal literal cannot start with `0`.", begin, pos, "Use `0o` for an octal literal.");
            }

            const auto isExponent = [this](std::size_t offset, char marker) {
                if (byteAt(input, offset) != marker) return false;
                const auto afterMarker = offset + 1;
                return identifierEnd(afterMarker) == afterMarker || (byteAt(input, afterMarker) == '_' && isDecimal(byteAt(input, afterMarker + 1)));
            };

            bool floating = false;
            const auto current = byteAt(input, pos);
            const auto following = byteAt(input, pos + 1);
            const bool fractionalDigit = base == 16 ? isDigit(following, 16) : isDecimal(following);
            if (integerDigits != 0 && current == '.' && fractionalDigit) {
                if (base == 10) {
                    ++pos;
                    scanDigits(base);
                    floating = true;
                }
                else if (base == 16) {
                    // A hex fraction is part of a token only if an exponent follows it.
                    auto fractionEnd = pos + 1;
                    while (isDigit(byteAt(input, fractionEnd), base) || byteAt(input, fractionEnd) == '\'') ++fractionEnd;
                    if (isExponent(fractionEnd, 'p')) {
                        ++pos;
                        scanDigits(base);
                        floating = true;
                    }
                    else if (isExponent(fractionEnd, 'P')) {
                        error("lex.exponent-case", "Use the lowercase exponent marker `p`.", fractionEnd, fractionEnd + 1);
                    }
                    else if (isDecimal(following)) {
                        error("lex.hex-exponent", "A hexadecimal floating-point literal needs an exponent.", begin, fractionEnd, "Add an exponent such as `p0`.");
                    }
                }
                else {
                    error("lex.fraction-base", "Binary and octal floating-point literals are not supported.", begin, pos + 2);
                }
            }

            if ((base == 10 && isExponent(pos, 'e')) || (base == 16 && isExponent(pos, 'p'))) {
                const auto exponentBegin = pos++;
                const auto sign = byteAt(input, pos);
                if (sign == '+' || sign == '-') ++pos;
                if (scanDigits(10) == 0) {
                    error("lex.missing-exponent-digits", "An exponent must contain a decimal digit.", exponentBegin, pos);
                }
                floating = true;
            }
            else if ((base == 10 && isExponent(pos, 'E')) || (base == 16 && isExponent(pos, 'P'))) {
                error("lex.exponent-case", "Use a lowercase exponent marker (`e` or `p`).", pos, pos + 1);
            }

            const auto suffix = input.substr(pos);
            bool foundIntegerSuffix = false;
            for (const auto candidate : integerSuffixes) {
                if (!suffix.starts_with(candidate)) continue;
                if (floating) {
                    error("lex.integer-suffix-on-float", "A floating-point literal cannot have an integer suffix.", pos, pos + candidate.size());
                }
                else {
                    pos += candidate.size();
                }
                foundIntegerSuffix = true;
                break;
            }
            if (!foundIntegerSuffix) {
                for (const auto candidate : floatSuffixes) {
                    if (!suffix.starts_with(candidate)) continue;
                    if (base == 2 || base == 8) {
                        error("lex.float-suffix-base", "A floating-point suffix cannot follow a binary or octal literal.", pos, pos + candidate.size());
                    }
                    else {
                        pos += candidate.size();
                        floating = true;
                    }
                    break;
                }
            }
            if (byteAt(input, pos) == '_' && isDecimal(byteAt(input, pos + 1))) {
                error("lex.underscore-separator", "`_` cannot separate digits in a literal.", pos, pos + 1, "Use a single quote (`'`) to separate digits.");
            }

            emit(floating ? TokenKind::Float : TokenKind::Integer, begin, pos);
        }

        inline std::size_t scanDigits(int base) {
            std::size_t count = 0;
            bool previousWasDigit = false;
            while (pos < input.size()) {
                const auto current = input[pos];
                if (isDigit(current, base)) {
                    ++count;
                    previousWasDigit = true;
                }
                else if (current == '\'') {
                    if (!previousWasDigit || !isDigit(byteAt(input, pos + 1), base)) {
                        error("lex.digit-separator", "A digit separator must be between two digits of the literal.", pos, pos + 1);
                    }
                    previousWasDigit = false;
                }
                else if (isDecimal(current)) {
                    error("lex.base-digit", "This digit is not valid for the base of the literal.", pos, pos + 1);
                    previousWasDigit = false;
                }
                else {
                    break;
                }
                ++pos;
            }
            return count;
        }

        inline std::size_t identifierEnd(std::size_t start) const {
            return detail::identifierEnd(input, start);
        }

        inline void checkIdentifier(std::size_t begin, std::size_t end) {
            const auto spelling = input.substr(begin, end - begin);
            if (std::ranges::all_of(spelling, [](unsigned char c) { return c < 0x80; })) return;

            if (spelling.size() > std::numeric_limits<int32_t>::max()) {
                error("lex.identifier-too-long", "This identifier exceeds the supported Unicode normalization length.", begin, end);
                return;
            }
            std::vector<UChar> utf16(spelling.size());
            int32_t length = 0;
            UErrorCode status = U_ZERO_ERROR;
            u_strFromUTF8(
                utf16.data(),
                static_cast<int32_t>(utf16.size()),
                &length,
                spelling.data(),
                static_cast<int32_t>(spelling.size()),
                &status
            );
            if (U_FAILURE(status)) {
                error("lex.identifier-normalization", "Could not decode the identifier for NFC validation.", begin, end);
                return;
            }
            const auto* nfc = unorm2_getNFCInstance(&status);
            const bool normalized = U_SUCCESS(status) && unorm2_isNormalized(nfc, utf16.data(), length, &status);
            if (U_FAILURE(status)) {
                error("lex.identifier-normalization", "Could not verify the identifier's Unicode normalization.", begin, end);
            }
            else if (!normalized) {
                error("lex.identifier-nfc", "An identifier must be in Unicode Normalization Form C (NFC).", begin, end);
            }
        }

        inline std::size_t scalarWidth(std::size_t start) const {
            return decodeUTF8(input, start).width;
        }

        static inline bool isKeyword(std::string_view word) {
            return std::ranges::find(keywords, word) != std::end(keywords);
        }
    };
} // namespace AOO::Frontend::detail