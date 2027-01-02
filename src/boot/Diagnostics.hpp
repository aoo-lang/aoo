#pragma once

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <format>
#include <map>
#include <ostream>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <variant>

#include <llvm/ADT/StringRef.h>
#include <llvm/Support/Unicode.h>

#include "AnalysisSession.hpp"

namespace AOO::Boot {
    struct DiagnosticWriter {
        inline DiagnosticWriter(std::ostream& output, const AnalysisSession& session) : output(output), session(session) {}

        inline void write() {
            // Two diagnostics may link to each other (e.g. a generic body and its use).
            // Keep both links, but show each primary excerpt only under its own message.
            std::map<std::string, std::size_t, std::less<>> extensions;
            session.forEachDiagnostic([&](const Frontend::Diagnostic& d) {
                primaryRanges.insert(d.range);
                if (d.code == Frontend::ignoredCompilerIdentifier) ++extensions[d.message];
            }, [](auto&&...) {});
            session.forEachDiagnostic([&](const Frontend::Diagnostic& d) {
                if (d.code != Frontend::ignoredCompilerIdentifier) return writeDiagnostic(d);
                const auto extension = extensions.extract(d.message);
                if (extension.empty()) return;
                if (extension.mapped() == 1) return writeDiagnostic(d);
                auto summary = d;
                summary.message.pop_back();
                summary.message += " in " + std::to_string(extension.mapped()) + " places.";
                writeDiagnostic(summary);
            },
                [&](const HeaderDiagnostic& header, std::string_view formatted, Frontend::DiagnosticSeverity severity) {
                    if (header.level == clang::DiagnosticsEngine::Warning && severity == Frontend::DiagnosticSeverity::Error) {
                        if (const auto prefix = formatted.find("warning: "); prefix != formatted.npos) {
                            output << formatted.substr(0, prefix) << "error[c." << header.id << "]: " << formatted.substr(prefix + 9);
                            return;
                        }
                    }
                    output << formatted;
                });
        }

    private:
        inline void writeDiagnostic(const Frontend::Diagnostic& diagnostic) {
            const auto primary = locate(diagnostic.range, false);
            output << primary.location
                << (diagnostic.severity == Frontend::DiagnosticSeverity::Error ? ": error[" : ": warning[")
                << diagnostic.code << "]: " << safeText(diagnostic.message, true) << '\n';
            if (!diagnostic.context.empty()) output << "  " << safeText(diagnostic.context) << '\n';
            writeSnippet(primary);
            if (!diagnostic.help.empty()) output << "help: " << safeText(diagnostic.help) << '\n';
            for (const auto& related : diagnostic.related) {
                const auto note = std::visit([&](const auto& location) { return locate(location, true); }, related.location);
                output << "note: " << safeText(session.relatedMessage(related)) << " at " << note.location << ".\n";
                const auto* range = std::get_if<Frontend::SourceRange>(&related.location);
                if (!range || !primaryRanges.contains(*range)) writeSnippet(note);
            }
        }

        struct Snippet {
            std::string location;
            const Frontend::SourceFile* source = nullptr;
            std::size_t begin = 0;
            std::size_t end = 0;
        };

        struct Character {
            std::size_t bytes;
            std::size_t columns;
            std::string replacement = {};
        };

        std::ostream& output;
        const AnalysisSession& session;
        std::set<Frontend::SourceRange> primaryRanges;
        Frontend::SourceManager headers;
        std::map<std::filesystem::path, const Frontend::SourceFile*> headerFiles;

        static inline Character displayCharacter(std::string_view text, std::size_t offset, std::size_t column) {
            const auto byte = static_cast<unsigned char>(text[offset]);
            if (byte >= ' ' && byte <= '~') return {1, 1};
            if (byte == '\t') {
                const auto spaces = 4 - column % 4;
                return {1, spaces, std::string(spaces, ' ')};
            }
            const auto scalar = Frontend::decodeUTF8(text, offset);
            if (scalar.value >= 0) {
                const int width = llvm::sys::unicode::columnWidthUTF8(llvm::StringRef(text.data() + offset, scalar.width));
                if (width >= 0 && scalar.value != 0x00AD) return {scalar.width, static_cast<std::size_t>(width)};
            }
            auto escaped = scalar.value >= 0x80 ? std::format("\\u{{{:X}}}", static_cast<unsigned>(scalar.value))
                : std::format("\\x{:02X}", static_cast<unsigned>(byte));
            return {scalar.width, escaped.size(), std::move(escaped)};
        }

        static inline std::string safeText(std::string_view text, bool multiline = false) {
            std::string result;
            for (std::size_t offset = 0; offset < text.size();) {
                if (multiline && text[offset] == '\n') {
                    result += '\n';
                    ++offset;
                    continue;
                }
                const auto character = displayCharacter(text, offset, 0);
                result += character.replacement.empty() ? text.substr(offset, character.bytes) : std::string_view(character.replacement);
                offset += character.bytes;
            }
            return result;
        }

        static inline std::string displayPath(std::string_view path, bool fullPath) {
            if (fullPath && !path.empty() && !path.starts_with('<')) {
                const auto file = SourceInputs::filesystemPath(path);
                if (!file.is_absolute()) {
                    std::error_code error;
                    const auto absolute = std::filesystem::absolute(file, error);
                    if (!error) return safeText(SourceInputs::utf8(absolute));
                }
            }
            return safeText(path);
        }

        inline Snippet locate(Frontend::SourceRange range, bool related) {
            if (const auto* header = session.imports.origin(range)) return locate(*header, related);
            const auto& source = session.sources.file(range.file);
            const auto start = source.location(range.begin);
            const auto end = source.location(range.end);
            auto location = std::format("{}:{}:{}", displayPath(source.path(), related), start.line, start.column);
            if (!related && end.line != start.line) location += std::format("-{}:{}", end.line, end.column);
            return {std::move(location), &source, range.begin, range.end};
        }

        inline Snippet locate(const Frontend::CLocation& location, bool related) {
            Snippet snippet{std::format("{}:{}:{}", displayPath(location.file, related), location.line, location.column)};
            if (location.file.empty() || location.file.starts_with('<') || !location.line || !location.column) return snippet;
            const auto path = SourceInputs::filesystemPath(location.file);
            auto [it, fresh] = headerFiles.try_emplace(path, nullptr);
            if (fresh) {
                std::error_code error;
                if (std::filesystem::is_regular_file(path, error)) it->second = headers.load(path);
            }
            if (const auto* source = it->second) {
                const auto line = location.line - 1;
                const auto start = source->lineStart(line);
                const auto column = location.column - 1;
                // Clang's columns count bytes in the header.
                if (column <= source->bytes().size() - start && source->lineIndex(start + column) == line) {
                    snippet.source = source;
                    snippet.begin = snippet.end = start + column;
                }
            }
            return snippet;
        }

        inline void writeSnippet(const Snippet& snippet) {
            if (!snippet.source) return;
            const auto& source = *snippet.source;
            const auto bytes = source.bytes();
            const auto begin = std::min(snippet.begin, bytes.size());
            const auto end = std::clamp(snippet.end, begin, bytes.size());
            const auto first = source.lineIndex(begin);
            const auto last = source.lineIndex(end > begin ? end - 1 : end);
            const auto gutter = std::to_string(last + 1).size();
            for (auto line = first; line <= last; ++line) {
                if (line - first == 2 && last - line > 1) {
                    output << std::string(gutter, ' ') << " | ...\n";
                    line = last - 1;
                }
                auto start = source.lineStart(line);
                auto stop = source.lineStart(line + 1);
                if (stop > start && bytes[stop - 1] == '\n') {
                    --stop;
                    if (stop > start && bytes[stop - 1] == '\r') --stop;
                }
                if (start == 0 && bytes.starts_with("\xef\xbb\xbf")) start = 3;
                const auto markBegin = std::clamp(begin, start, stop) - start;
                const auto markEnd = std::clamp(end, start, stop) - start;
                writeLine(bytes.substr(start, stop - start), line + 1, gutter, markBegin, markEnd);
            }
        }

        inline void writeLine(std::string_view line, std::size_t number, std::size_t gutter, std::size_t begin, std::size_t end) {
            constexpr std::size_t maxColumns = 120, maxBytes = 360;
            // Keep the original tab stops when the left part of the line is hidden.
            std::size_t anchor = 0, anchorColumn = 0;
            while (anchor < begin) {
                const auto character = displayCharacter(line, anchor, anchorColumn);
                if (character.bytes > begin - anchor) break;
                anchor += character.bytes;
                anchorColumn += character.columns;
            }
            std::size_t offset = 0, column = 0;
            if (anchorColumn > 90 || anchor > 270) {
                while (anchorColumn - column > 40 || anchor - offset > 80) {
                    const auto character = displayCharacter(line, offset, column);
                    offset += character.bytes;
                    column += character.columns;
                }
            }
            std::string excerpt = offset ? "..." : "";
            std::size_t displayed = excerpt.size();
            const auto caretBegin = displayed + anchorColumn - column;
            auto caretEnd = caretBegin;
            while (offset < line.size()) {
                const auto character = displayCharacter(line, offset, column);
                const auto text = character.replacement.empty() ? line.substr(offset, character.bytes) : std::string_view(character.replacement);
                if (displayed + character.columns > maxColumns || excerpt.size() + text.size() > maxBytes) {
                    excerpt += "...";
                    break;
                }
                excerpt += text;
                displayed += character.columns;
                if (end > begin && offset < end) caretEnd = std::max(caretEnd, displayed);
                offset += character.bytes;
                column += character.columns;
            }
            const auto label = std::to_string(number);
            const auto width = std::max<std::size_t>(1, caretEnd - caretBegin);
            output << std::string(gutter - label.size(), ' ') << label << " | " << excerpt << '\n'
                << std::string(gutter, ' ') << " | " << std::string(caretBegin, ' ') << '^' << std::string(width - 1, '~') << '\n';
        }
    };
} // namespace AOO::Boot