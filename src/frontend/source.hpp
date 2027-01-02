#pragma once

#include <algorithm>
#include <cstddef>
#include <deque>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "utf8.hpp"

namespace AOO::Frontend {
    using FileID = std::size_t;
    using DeclarationSite = std::pair<FileID, std::size_t>;

    struct SourceRange {
        FileID file;
        std::size_t begin;
        std::size_t end;

        inline auto operator<=>(const SourceRange&) const = default;
    };

    struct SourceLocation {
        std::size_t line;
        std::size_t column;
    };

    struct SourceFile {
        inline SourceFile(FileID id, std::string path, std::string bytes) :
            fileID(id),
            sourcePath(std::move(path)),
            sourceBytes(std::move(bytes)),
            lineStarts{0}
        {
            for (std::size_t offset = 0; offset < sourceBytes.size();) {
                if (const auto width = lineBreakWidth(sourceBytes, offset)) {
                    offset += width;
                    lineStarts.push_back(offset);
                }
                else ++offset;
            }
        }

        [[nodiscard]] inline FileID id() const noexcept {
            return fileID;
        }

        [[nodiscard]] inline std::string_view bytes() const noexcept {
            return sourceBytes;
        }

        [[nodiscard]] inline std::string_view path() const noexcept {
            return sourcePath;
        }

        [[nodiscard]] inline std::size_t lineStart(std::size_t line) const noexcept {
            return line < lineStarts.size() ? lineStarts[line] : sourceBytes.size();
        }

        [[nodiscard]] inline std::size_t lineIndex(std::size_t offset) const noexcept {
            const auto lineEnd = std::upper_bound(lineStarts.begin(), lineStarts.end(), offset);
            return static_cast<std::size_t>(lineEnd - lineStarts.begin()) - 1;
        }

        [[nodiscard]] inline SourceLocation location(std::size_t offset) const noexcept {
            offset = std::min(offset, sourceBytes.size());
            const auto line = lineIndex(offset);
            std::size_t position = lineStart(line);
            if (position == 0 && sourceBytes.starts_with("\xef\xbb\xbf")) position = 3;
            std::size_t column = 1;
            while (position < offset) {
                if (lineBreakWidth(sourceBytes, position)) break;
                const auto length = utf8ScalarLength(sourceBytes, position);
                if (length > offset - position) break;
                position += length == 0 ? 1 : length;
                ++column;
            }
            return {line + 1, column};
        }

    private:
        FileID fileID;
        std::string sourcePath;
        std::string sourceBytes;
        std::vector<std::size_t> lineStarts;
    };

    struct SourceManager {
        inline const SourceFile& add(std::string path, std::string bytes) {
            return files.emplace_back(files.size(), std::move(path), std::move(bytes));
        }

        inline const SourceFile* load(const std::filesystem::path& path) {
            std::ifstream input(path, std::ios::binary);
            if (!input) return nullptr;

            std::string bytes;
            char buffer[16384];
            while (input.read(buffer, sizeof(buffer))) {
                bytes.append(buffer, static_cast<std::size_t>(input.gcount()));
            }
            if (input.bad() || !input.eof()) return nullptr;
            bytes.append(buffer, static_cast<std::size_t>(input.gcount()));

            const auto utf8Path = path.u8string();
            return &add(std::string(utf8Path.begin(), utf8Path.end()), std::move(bytes));
        }

        [[nodiscard]] inline const SourceFile& file(FileID id) const {
            return files.at(id);
        }

    private:
        std::deque<SourceFile> files;
    };

    enum struct TokenKind {
        Identifier,
        Keyword,
        CompilerIdentifier,
        Label,
        Integer,
        Float,
        String,
        Character,
        Operator,
        Punctuation,
        FormatStart,
        FormatText,
        InterpolationStart,
        InterpolationEnd,
        FormatEnd,
        Invalid,
        End
    };

    struct Token {
        TokenKind kind;
        SourceRange range;
        SourceRange leadingTrivia;
        SourceRange trailingTrivia;
    };

    struct CLocation {
        std::string file;
        unsigned line, column;

        inline std::string spelling() const {
            return file + ":" + std::to_string(line) + ":" + std::to_string(column);
        }
    };

    enum struct DiagnosticSeverity { Error, Warning };

    struct DiagnosticRelated {
        std::variant<SourceRange, CLocation> location;
        std::string message;
        bool includeSource = false;
    };

    struct DiagnosticEdit {
        SourceRange range;
        std::string replacement;
    };

    struct DiagnosticFix {
        std::string title;
        std::vector<DiagnosticEdit> edits;
        bool preferred = false;
        bool documentWide = false;
    };

    struct Diagnostic {
        std::string code;
        std::string message;
        SourceRange range;
        std::vector<DiagnosticRelated> related = {};
        DiagnosticSeverity severity = DiagnosticSeverity::Error;
        std::string context = {};
        std::string help = {};
        std::vector<DiagnosticFix> fixes = {};
        std::optional<SourceRange> definitionOperation = {};
        std::optional<std::size_t> instantiation = {};
        std::optional<SourceRange> outerInstantiation = {};
        std::optional<SourceRange> originalRange = {};
        std::vector<DeclarationSite> traitImportCandidates = {};
    };

    inline Diagnostic postfixAdjacency(std::string_view source, SourceRange gap, std::string_view postfix) {
        const auto token = "`" + std::string(postfix) + "`";
        const auto explanation = postfix == "(" ? "The parentheses of a call must directly follow the function."
            : postfix == "[" ? "The brackets of an index must directly follow the operand."
            : "A postfix operator must directly follow its operand.";
        Diagnostic diagnostic{"parse.postfix-adjacency", "Remove the space before " + token + ". " + explanation, gap};
        const auto trivia = source.substr(gap.begin, gap.end - gap.begin);
        if (trivia.find_first_not_of(" \t") == std::string_view::npos)
            diagnostic.fixes.push_back({"Remove whitespace before " + token, {{gap, ""}}, true});
        return diagnostic;
    }

    inline std::string diagnosticCode(std::string_view text) {
        std::string quoted;
        quoted.reserve(text.size() + 2);
        quoted += '`';
        for (const char c : text) {
            switch (c) {
                case '`': quoted += "\\`"; break;
                case '\n': quoted += "\\n"; break;
                case '\r': quoted += "\\r"; break;
                case '\t': quoted += "\\t"; break;
                default: quoted += c; break;
            }
        }
        quoted += '`';
        return quoted;
    }

    inline std::string typeMismatch(std::string_view expected, std::string_view actual, std::string_view title = "Type mismatch.") {
        const auto nested = [](std::string_view type) { return std::ranges::count(type, '<') > 1; };
        if (expected.size() + actual.size() > 48 || nested(expected) || nested(actual))
            return std::string(title) + "\n  Expected: " + diagnosticCode(expected) + "\n  Got:      " + diagnosticCode(actual);
        return "Expected " + diagnosticCode(expected) + ", got " + diagnosticCode(actual) + ".";
    }

    struct LexResult {
        std::vector<Token> tokens;
        std::vector<Diagnostic> diagnostics;
        std::vector<SourceRange> documentation;
    };

    [[nodiscard]] inline std::string_view tokenKindName(TokenKind kind) noexcept {
        switch (kind) {
            case TokenKind::Identifier: return "Identifier";
            case TokenKind::Keyword: return "Keyword";
            case TokenKind::CompilerIdentifier: return "CompilerIdentifier";
            case TokenKind::Label: return "Label";
            case TokenKind::Integer: return "Integer";
            case TokenKind::Float: return "Float";
            case TokenKind::String: return "String";
            case TokenKind::Character: return "Character";
            case TokenKind::Operator: return "Operator";
            case TokenKind::Punctuation: return "Punctuation";
            case TokenKind::FormatStart: return "FormatStart";
            case TokenKind::FormatText: return "FormatText";
            case TokenKind::InterpolationStart: return "InterpolationStart";
            case TokenKind::InterpolationEnd: return "InterpolationEnd";
            case TokenKind::FormatEnd: return "FormatEnd";
            case TokenKind::Invalid: return "Invalid";
            case TokenKind::End: return "End";
        }
        return "Invalid";
    }
} // namespace AOO::Frontend