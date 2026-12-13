#pragma once

#include <algorithm>
#include <cstddef>
#include <map>
#include <optional>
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
        Parameter,
        Variable,
        Property,
        EnumMember,
        Function,
        Method,
        Operator,
        Macro,
        Label
    };

    inline json::Object semanticTokensProvider() {
        json::Array types{
            "namespace",
            "type",
            "struct",
            "enum",
            "interface",
            "typeParameter",
            "parameter",
            "variable",
            "property",
            "enumMember",
            "function",
            "method",
            "operator",
            "macro",
            "label"
        };
        json::Object legend{{"tokenTypes", std::move(types)}, {"tokenModifiers", json::Array{"declaration", "defaultLibrary"}}};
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
            bool declaration = false;
            bool builtin = false;
        };

        struct Hover {
            SourceRange range;
            std::string code;
            std::string documentation;
        };

        struct Lexeme : SourceRange {
            bool name;
        };

        SourceFile source;
        bool markdown;
        // Hover-only ranges (keywords and built-ins) never change the semantic
        // tokens or the definition selected at the boundary between two names.
        std::map<std::size_t, Hover> hovers{};
        std::map<std::size_t, Item> items{};
        std::vector<Lexeme> tokens{};
        std::vector<std::pair<SourceRange, std::string>> expressions{};

        inline json::Value query(llvm::StringRef method, const json::Object& params) const {
            if (method == "textDocument/semanticTokens/full") return semanticTokens();
            const auto* where = params.getObject("position");
            const auto offset = byteOffset(source, where);
            if (!offset || source.lineIndex(*offset) != static_cast<std::size_t>(*where->getInteger("line"))) return nullptr;
            // The caret can be just past the last character, even at EOF.
            // Prefer a name starting here over the one ending here.
            const auto right = std::ranges::lower_bound(tokens, *offset, {}, &SourceRange::begin);
            const auto* left = right == tokens.begin() ? nullptr : &*std::prev(right);
            const bool starts = right != tokens.end() && right->begin == *offset;
            const bool startsName = starts && right->name;
            if (method == "textDocument/hover") {
                auto it = hovers.upper_bound(*offset);
                if (it != hovers.begin()) {
                    const auto& value = std::prev(it)->second;
                    const auto at = value.range;
                    if (*offset < at.end || (*offset == at.end && !startsName && left && left->name))
                        return hover(at, value.code, value.documentation);
                }
            }
            const auto it = items.upper_bound(*offset);
            if (it != items.begin()) {
                const auto& item = std::prev(it)->second;
                const bool name = item.kind != SymbolKind::Operator || source.bytes().substr(item.range.begin).starts_with("op");
                if (*offset < item.range.end || (*offset == item.range.end && name && !startsName)) {
                    if (method == "textDocument/definition") {
                        if (!item.definition) return nullptr;
                        return json::Object{{"uri", item.definition->uri}, {"range", json::Object(item.definition->range)}};
                    }
                    if (const auto it = hovers.find(item.range.begin); it != hovers.end())
                        return hover(item.range, it->second.code, it->second.documentation);
                    return nullptr;
                }
            }
            if (method != "textDocument/hover") return nullptr;
            const bool endsName = !startsName && left && left->end == *offset && left->name;
            const auto* token = starts && !endsName ? &*right : left;
            if (!token || (!endsName && token->end <= *offset)) return nullptr;

            // Prefer the smallest enclosing expression, including on an operator
            // or a call's parentheses. Trivia inside its range isn't a use.
            // An unresolved identifier must not inherit the type of a call,
            // lambda or match surrounding it. Only use its own recorded type.
            const std::pair<SourceRange, std::string>* best = nullptr;
            for (const auto& entry : expressions) {
                const auto at = entry.first;
                if (token->name) {
                    if (at.begin == token->begin && at.end == token->end) return hover(at, entry.second);
                    continue;
                }
                if (at.begin <= *offset && *offset < at.end && (!best || at.end - at.begin < best->first.end - best->first.begin))
                    best = &entry;
            }
            if (best) return hover(best->first, best->second);
            return nullptr;
        }

    private:
        inline json::Value hover(SourceRange at, const std::string& code, const std::string& documentation = {}) const {
            if (code.empty()) return nullptr;
            std::string text = code;
            if (markdown) {
                std::string fence = "```";
                while (code.contains(fence)) fence += '`';
                text = fence + "aoo\n" + code + "\n" + fence;
            }
            if (!documentation.empty()) text += (markdown ? "\n\n---\n\n" : "\n\n") + documentation;
            json::Object contents{{"kind", markdown ? "markdown" : "plaintext"}, {"value", json::fixUTF8(text)}};
            return json::Object{{"range", range(source, at.begin, at.end)}, {"contents", std::move(contents)}};
        }

        inline json::Object semanticTokens() const {
            json::Array data;
            std::size_t previousLine = 0, previousStart = 0, previousEnd = 0;
            for (const auto& [offset, item] : items) {
                const auto end = item.range.end;
                if (offset < previousEnd || end <= offset || source.lineIndex(offset) != source.lineIndex(end)) continue;
                const auto line = source.lineIndex(offset);
                const auto length = utf16Length(source, offset, end);
                if (!length) continue;
                data.push_back(line - previousLine);
                data.push_back(utf16Length(source, line == previousLine ? previousStart : source.lineStart(line), offset));
                data.push_back(length);
                data.push_back(static_cast<unsigned>(item.kind));
                data.push_back((item.declaration ? 1 : 0) | (item.builtin ? 2 : 0));
                previousLine = line;
                previousStart = offset;
                previousEnd = end;
            }
            return json::Object{{"data", std::move(data)}};
        }
    };
} // namespace AOO::LSP