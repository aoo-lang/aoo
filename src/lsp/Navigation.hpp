#pragma once

#include <algorithm>
#include <cstddef>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <variant>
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
        Keyword,
        Visibility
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
            "keyword",
            "aooVisibility"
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
            Frontend::SourceRange range;
            SymbolKind kind;
            std::variant<std::monostate, Frontend::SourceRange, SourceLocations::Location> definition{};
            std::vector<SourceLocations::Location> definitions{};
        };

        struct Highlight {
            Frontend::SourceRange range;
            SymbolKind kind;
            bool view = false;
            bool modified = false;
            bool declaration = false;
            bool builtin = false;
        };

        struct Hover {
            Frontend::SourceRange range;
            std::string code;
            std::string documentation;
            std::string prototype{};
            std::string details{};
            std::string expression{};
        };

        struct Lexeme : Frontend::SourceRange {
            bool name;
            Frontend::TokenKind kind;
        };

        struct InlayHint {
            std::size_t offset;
            std::string label;
            Frontend::SourceRange expression;
        };

        Frontend::SourceFile source;
        bool markdown;
        std::string uri;
        // Hover-only ranges (keywords and built-ins) never change the semantic
        // tokens or the definition selected at the boundary between two names.
        std::map<std::size_t, Hover> hovers{};
        // Prefixes can sit inside an independently hoverable folded literal.
        std::map<std::size_t, Hover> prefixHovers{};
        std::map<std::size_t, Item> items{};
        std::vector<Lexeme> tokens{};
        using HighlightGroup = std::pair<Frontend::CSTKind, std::string>;
        std::map<HighlightGroup, std::vector<Frontend::SourceRange>> symbols{};
        struct SymbolSite : Frontend::SourceRange {
            HighlightGroup group;
        };
        std::vector<SymbolSite> symbolSites{};
        struct ReferenceSite {
            Frontend::SourceRange range;
            std::vector<Frontend::SourceRange> targets;
            bool topLevel = false;
        };
        std::map<std::size_t, ReferenceSite> referenceSites{};
        std::map<std::size_t, ReferenceSite> referenceBindings{};
        // These patterns already have a typed decision for reference collection.
        std::set<std::size_t> refinedPatternNames{};
        std::map<Frontend::SourceRange, std::set<Frontend::SourceRange>> referencesByDefinition{};
        std::map<std::size_t, std::size_t> folds{};
        // Syntax colors can span several tokens or sit directly after a name.
        // Neither changes which declaration the caret selects.
        std::map<std::size_t, Highlight> highlights{};

        inline const ReferenceSite* referenceSite(const json::Object* where) const {
            const auto offset = byteOffset(source, where);
            if (!offset || source.lineIndex(*offset) != static_cast<std::size_t>(*where->getInteger("line"))) return nullptr;
            const bool boundary = *offset == source.bytes().size()
                || std::string_view(" \t\r\n(){},;:").contains(source.bytes()[*offset]);
            const auto find = [&](const auto& sites) -> const ReferenceSite* {
                const auto it = sites.upper_bound(*offset);
                if (it == sites.begin()) return nullptr;
                const auto& site = std::prev(it)->second;
                if (*offset < site.range.end || (*offset == site.range.end && boundary)) return &site;
                return nullptr;
            };
            const auto* semantic = find(referenceSites);
            const auto* binding = find(referenceBindings);
            if (!semantic || (binding && binding->range.begin > semantic->range.begin)) return binding;
            return semantic;
        }

        inline bool ordinary(const json::Object& params) const {
            const auto offset = byteOffset(source, params.getObject("position"));
            if (!offset) return false;
            const auto it = items.upper_bound(*offset);
            return it != items.begin() && *offset < std::prev(it)->second.range.end;
        }

        inline bool cleanupQuery(const json::Object& params) const {
            const auto offset = byteOffset(source, params.getObject("position"));
            if (!offset) return false;
            const auto token = std::ranges::upper_bound(tokens, *offset, {}, &Lexeme::begin);
            if (token == tokens.begin()) return false;
            const auto& at = *std::prev(token);
            if (*offset >= at.end) return false;
            const auto word = source.bytes().substr(at.begin, at.end - at.begin);
            return word == "}" || word == ";" || word == "=>" || word == "return" || word == "break" || word == "continue" || word == "else";
        }

        inline json::Value query(llvm::StringRef method, const json::Object& params, bool definitionLinks,
            const std::map<std::size_t, Hover>* destruction = nullptr) const {
            if (method == "textDocument/semanticTokens/full") return semanticTokens();
            if (method == "textDocument/foldingRange") {
                json::Array result;
                for (const auto& [first, last] : folds)
                    result.push_back(json::Object{{"startLine", first}, {"endLine", last}});
                return result;
            }
            const auto* where = params.getObject("position");
            const auto offset = byteOffset(source, where);
            if (!offset || source.lineIndex(*offset) != static_cast<std::size_t>(*where->getInteger("line"))) {
                if (method == "textDocument/documentHighlight") return json::Array{};
                return nullptr;
            }
            // The caret can be just past the last character, even at EOF.
            // Prefer a name starting here over the one ending here.
            const auto right = std::ranges::lower_bound(tokens, *offset, {}, &Frontend::SourceRange::begin);
            const auto* left = right == tokens.begin() ? nullptr : &*std::prev(right);
            const bool starts = right != tokens.end() && right->begin == *offset;
            const bool startsName = starts && right->name;
            if (method == "textDocument/documentHighlight") {
                const bool separator = starts && left && (left->name || left->kind == Frontend::TokenKind::Keyword)
                    && right->kind == Frontend::TokenKind::Punctuation && std::string_view("(){},;:").contains(source.bytes()[*offset]);
                const bool atBoundary = separator || *offset == source.bytes().size()
                    || std::string_view(" \t\r\n").contains(source.bytes()[*offset]);
                const auto after = std::ranges::upper_bound(symbolSites, *offset, {}, &Frontend::SourceRange::begin);
                const bool startsSymbol = after != symbolSites.begin() && std::prev(after)->begin == *offset;
                const auto reference = referenceSites.upper_bound(*offset);
                if (reference != referenceSites.begin()) {
                    const auto& site = std::prev(reference)->second;
                    if (*offset < site.range.end || (*offset == site.range.end && atBoundary && (!site.topLevel || !startsSymbol))) {
                        std::set<Frontend::SourceRange> matches;
                        for (const auto& target : site.targets) {
                            const auto& references = referencesByDefinition.at(target);
                            matches.insert(references.begin(), references.end());
                        }
                        json::Array result;
                        for (const auto& match : matches)
                            result.push_back(json::Object{{"range", range(source, match.begin, match.end)}, {"kind", 1}});
                        return result;
                    }
                }
                if (after != symbolSites.begin()) {
                    const auto& at = *std::prev(after);
                    // At print|() the editor still selects print. A participating
                    // operator on the right already wins the symbol-site lookup.
                    if (*offset < at.end || (*offset == at.end && atBoundary)) {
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
                if (destruction) {
                    const auto after = destruction->upper_bound(*offset);
                    if (after != destruction->begin() && *offset < std::prev(after)->second.range.end)
                        return hover(std::prev(after)->second);
                }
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
                    auto location = [](const SourceLocations::Location& value) {
                        return json::Object{{"uri", value.uri}, {"range", json::Object(value.range)}};
                    };
                    // At the '+' in a+b the editor's word can be 'a'. Supply
                    // the exact source range for the definition underline.
                    auto link = [&](const SourceLocations::Location& value) {
                        return json::Object{
                            {"originSelectionRange", range(source, item.range.begin, item.range.end)},
                            {"targetUri", value.uri}, {"targetRange", json::Object(value.range)},
                            {"targetSelectionRange", json::Object(value.range)}
                        };
                    };
                    if (item.definitions.empty()) {
                        auto single = [&](const SourceLocations::Location& target) {
                            return definitionLinks ? json::Value(json::Array{link(target)}) : json::Value(location(target));
                        };
                        if (const auto* local = std::get_if<Frontend::SourceRange>(&item.definition))
                            return single({uri, range(source, local->begin, local->end)});
                        if (const auto* target = std::get_if<SourceLocations::Location>(&item.definition)) return single(*target);
                        return nullptr;
                    }
                    json::Array matches;
                    for (const auto& value : item.definitions) matches.push_back(definitionLinks ? link(value) : location(value));
                    if (!definitionLinks && matches.size() == 1) return std::move(matches.front());
                    return matches;
                }
            }
            return nullptr;
        }

        inline json::Array inlayHints(const json::Object* requested, const std::vector<InlayHint>& hints) const {
            json::Array result;
            if (!requested) return result;
            const auto begin = byteOffset(source, requested->getObject("start"));
            const auto end = byteOffset(source, requested->getObject("end"));
            if (!begin || !end || *begin >= *end) return result;
            auto it = std::ranges::lower_bound(hints, *begin, {}, &InlayHint::offset);
            for (; it != hints.end() && it->offset < *end; ++it)
                result.push_back(json::Object{{"position", position(source, it->offset)}, {"label", json::fixUTF8(it->label)},
                    {"data", json::Object{{"expression", range(source, it->expression.begin, it->expression.end)}}}});
            return result;
        }

    private:
        inline json::Value hover(const Hover& value) const {
            const auto& [at, code, documentation, prototype, details, expression] = value;
            if (code.empty() && expression.empty() && details.empty() && documentation.empty()) return nullptr;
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