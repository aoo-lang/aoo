#pragma once

#include <algorithm>
#include <cstddef>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "SourceLocations.hpp"
#include "locations.hpp"

namespace AOO::LSP {
    enum struct SymbolKind {
        Namespace,
        Type,
        Struct,
        Enum,
        Interface,
        TypeParameter,
        Constant,
        Mutable,
        Self,
        OperatorName,
        Property,
        EnumMember,
        Function,
        Method,
        Operator,
        Macro,
        Label,
        Literal,
        Keyword
    };

    inline json::Object semanticTokensProvider() {
        json::Array types{
            "namespace",
            "type",
            "struct",
            "enum",
            "interface",
            "typeParameter",
            "aooConstant",
            "aooMutable",
            "aooSelf",
            "aooOperator",
            "property",
            "enumMember",
            "function",
            "method",
            "operator",
            "macro",
            "label",
            "aooLiteral",
            "keyword"
        };
        json::Object legend{{"tokenTypes", std::move(types)}, {"tokenModifiers", json::Array{"declaration", "defaultLibrary", "aooView", "aooModification"}}};
        // Header edits participate in analysis, but their own language server owns highlighting.
        return json::Object{
            {"documentSelector", json::Array{json::Object{{"language", "aoo"}}}},
            {"legend", std::move(legend)},
            {"full", true}
        };
    }

    // Keep just the editor results for open documents. No pointers into the
    // compiler or Clang survive the analysis that produced them.
    struct Navigation {
        struct Item {
            SourceRange range;
            SymbolKind kind;
            std::optional<SourceLocations::Location> definition{};
        };

        struct Highlight {
            SourceRange range;
            SymbolKind kind;
            bool view = false;
            bool modified = false;
            bool declaration = false;
            bool builtin = false;
        };

        struct Hover {
            SourceRange range;
            std::string code;
            std::string documentation;
            std::string prototype{};
            std::string details{};
            std::string expression{};
        };

        struct Lexeme : SourceRange {
            bool name;
            TokenKind kind;
        };

        struct InlayHint {
            std::size_t offset;
            std::string label;
        };

        SourceFile source;
        bool markdown;
        // Hover-only ranges (keywords and built-ins) never change the semantic
        // tokens or the definition selected at the boundary between two names.
        std::map<std::size_t, Hover> hovers{};
        // Prefixes can sit inside an independently hoverable folded literal.
        std::map<std::size_t, Hover> prefixHovers{};
        std::map<std::size_t, Item> items{};
        std::vector<Lexeme> tokens{};
        std::vector<InlayHint> hints{};
        using HighlightGroup = std::pair<CSTKind, std::string>;
        std::map<HighlightGroup, std::vector<SourceRange>> symbols{};
        struct SymbolSite : SourceRange {
            HighlightGroup group;
        };
        std::vector<SymbolSite> symbolSites{};
        struct ComparisonSite {
            SourceRange range;
            std::vector<SourceRange> targets;
        };
        std::map<std::size_t, ComparisonSite> comparisonSites{};
        std::map<SourceRange, std::set<SourceRange>> comparisonReferences{};
        std::map<std::size_t, std::size_t> folds{};
        // Syntax colors can span several tokens or sit directly after a name.
        // Neither changes which declaration the caret selects.
        std::map<std::size_t, Highlight> highlights{};

        inline json::Value query(llvm::StringRef method, const json::Object& params, bool definitionLinks) const {
            if (method == "textDocument/semanticTokens/full") return semanticTokens();
            if (method == "textDocument/foldingRange") {
                json::Array result;
                for (const auto& [first, last] : folds)
                    result.push_back(json::Object{{"startLine", first}, {"endLine", last}});
                return result;
            }
            if (method == "textDocument/inlayHint") return inlayHints(params.getObject("range"));
            const auto* where = params.getObject("position");
            const auto offset = byteOffset(source, where);
            if (!offset || source.lineIndex(*offset) != static_cast<std::size_t>(*where->getInteger("line"))) {
                if (method == "textDocument/documentHighlight") return json::Array{};
                return nullptr;
            }
            // The caret can be just past the last character, even at EOF.
            // Prefer a name starting here over the one ending here.
            const auto right = std::ranges::lower_bound(tokens, *offset, {}, &SourceRange::begin);
            const auto* left = right == tokens.begin() ? nullptr : &*std::prev(right);
            const bool starts = right != tokens.end() && right->begin == *offset;
            const bool startsName = starts && right->name;
            if (method == "textDocument/documentHighlight") {
                const auto comparison = comparisonSites.upper_bound(*offset);
                if (comparison != comparisonSites.begin()) {
                    const auto& site = std::prev(comparison)->second;
                    if (*offset < site.range.end || (*offset == site.range.end && !starts)) {
                        std::set<SourceRange> matches;
                        for (const auto& target : site.targets) {
                            const auto& references = comparisonReferences.at(target);
                            matches.insert(references.begin(), references.end());
                        }
                        json::Array result;
                        for (const auto& match : matches)
                            result.push_back(json::Object{{"range", range(source, match.begin, match.end)}, {"kind", 1}});
                        return result;
                    }
                }
                const auto after = std::ranges::upper_bound(symbolSites, *offset, {}, &SourceRange::begin);
                if (after != symbolSites.begin()) {
                    const auto& at = *std::prev(after);
                    // At print|() the editor still selects print. A participating
                    // operator on the right already wins the symbol-site lookup.
                    const bool separator = starts && left && (left->name || left->kind == TokenKind::Keyword)
                        && right->kind == TokenKind::Punctuation && std::string_view("(){},;:").contains(source.bytes()[*offset]);
                    const bool boundary = *offset == at.end && (separator || *offset == source.bytes().size()
                        || std::string_view(" \t\r\n").contains(source.bytes()[*offset]));
                    if (*offset < at.end || boundary) {
                        json::Array result;
                        for (const auto& match : symbols.at(at.group))
                            result.push_back(json::Object{{"range", range(source, match.begin, match.end)}, {"kind", 1}});
                        return result;
                    }
                }
                // Keep the provider authoritative even outside code so the
                // editor cannot fall back to raw textual matches.
                return json::Array{};
            }
            if (method == "textDocument/hover") {
                if (const auto prefix = prefixHovers.find(*offset); prefix != prefixHovers.end()) return hover(prefix->second);
                auto it = hovers.upper_bound(*offset);
                if (it != hovers.begin()) {
                    const auto& value = std::prev(it)->second;
                    const auto at = value.range;
                    if (*offset < at.end || (*offset == at.end && *offset == source.bytes().size() && left && left->name))
                        return hover(value);
                }
                return nullptr;
            }
            const auto it = items.upper_bound(*offset);
            if (it != items.begin()) {
                const auto& item = std::prev(it)->second;
                const bool name = item.kind != SymbolKind::Operator || source.bytes().substr(item.range.begin).starts_with("op");
                if (*offset < item.range.end || (*offset == item.range.end && name && !startsName)) {
                    if (!item.definition) return nullptr;
                    // At the '+' in a+b the editor's word can be 'a'. Supply
                    // the exact source range for the definition underline.
                    if (definitionLinks)
                        return json::Array{json::Object{
                            {"originSelectionRange", range(source, item.range.begin, item.range.end)},
                            {"targetUri", item.definition->uri},
                            {"targetRange", json::Object(item.definition->range)},
                            {"targetSelectionRange", json::Object(item.definition->range)}
                        }};
                    return json::Object{{"uri", item.definition->uri}, {"range", json::Object(item.definition->range)}};
                }
            }
            return nullptr;
        }

    private:
        inline json::Array inlayHints(const json::Object* requested) const {
            json::Array result;
            if (!requested) return result;
            const auto begin = byteOffset(source, requested->getObject("start"));
            const auto end = byteOffset(source, requested->getObject("end"));
            if (!begin || !end || *begin >= *end) return result;
            auto it = std::ranges::lower_bound(hints, *begin, {}, &InlayHint::offset);
            for (; it != hints.end() && it->offset < *end; ++it)
                result.push_back(json::Object{{"position", position(source, it->offset)}, {"label", json::fixUTF8(it->label)}});
            return result;
        }

        inline json::Value hover(const Hover& value) const {
            const auto& [at, code, documentation, prototype, details, expression] = value;
            if (code.empty() && expression.empty()) return nullptr;
            json::Array blocks;
            std::string text;
            auto fenced = [](std::string_view block, std::string_view language) {
                std::string fence = "```";
                while (block.contains(fence)) fence += '`';
                return fence + std::string(language) + "\n" + std::string(block) + "\n" + fence;
            };
            auto append = [&](const std::string& block, std::string_view language = {}) {
                if (block.empty()) return;
                if (markdown) {
                    // Each Markdown string becomes its own hover block in the editor.
                    blocks.push_back(json::fixUTF8(language.empty() ? block : fenced(block, language)));
                } else {
                    if (!text.empty()) text += "\n\n";
                    text += block;
                }
            };
            append(expression, "aoo");
            append(code, "aoo");
            append(prototype, "c");
            append(details, "aoo");
            append(documentation);
            json::Object result{{"range", range(source, at.begin, at.end)}};
            if (markdown) result["contents"] = std::move(blocks);
            else result["contents"] = json::Object{{"kind", "plaintext"}, {"value", json::fixUTF8(text)}};
            return result;
        }

        inline json::Object semanticTokens() const {
            json::Array data;
            std::size_t previousLine = 0, previousStart = 0, previousEnd = 0;
            for (const auto& [offset, item] : highlights) {
                const auto end = item.range.end;
                if (offset < previousEnd || end <= offset || source.lineIndex(offset) != source.lineIndex(end)) continue;
                const auto line = source.lineIndex(offset);
                const auto length = utf16Length(source, offset, end);
                if (!length) continue;
                data.push_back(line - previousLine);
                data.push_back(utf16Length(source, line == previousLine ? previousStart : source.lineStart(line), offset));
                data.push_back(length);
                data.push_back(static_cast<unsigned>(item.kind));
                data.push_back((item.declaration ? 1 : 0) | (item.builtin ? 2 : 0) | (item.view ? 4 : 0) | (item.modified ? 8 : 0));
                previousLine = line;
                previousStart = offset;
                previousEnd = end;
            }
            return json::Object{{"data", std::move(data)}};
        }
    };
} // namespace AOO::LSP