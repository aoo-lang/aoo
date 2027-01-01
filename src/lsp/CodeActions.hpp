#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "SourceLocations.hpp"

namespace AOO::LSP {
    struct DocumentDiagnostics {
        json::Array items;

        struct Fix {
            json::Object diagnostic;
            std::string title;
            json::Array edits;
            bool preferred;
            bool documentWide;
        };
        std::vector<Fix> fixes;

        inline void addFixes(SourceLocations& locations, const std::string& uri, json::Object& item, const Frontend::Diagnostic& diagnostic) {
            const auto doc = locations.workspace.documents.find(uri);
            if (doc == locations.workspace.documents.end() || !doc->second.isAOO || locations.session.imports.origin(diagnostic.range)) return;
            const auto& file = locations.session.sources.file(diagnostic.range.file);
            if (file.bytes() != *doc->second.text) return;
            item["data"] = json::Object{{"version", doc->second.version}};
            for (const auto& fix : diagnostic.fixes) {
                // An alternative is atomic. Order insertions before a
                // replacement at the same offset, preserving their order.
                auto ordered = fix.edits;
                std::ranges::stable_sort(ordered, {}, &Frontend::DiagnosticEdit::range);
                json::Array edits;
                std::size_t previousEnd = 0;
                for (const auto& edit : ordered) {
                    const auto at = edit.range;
                    if (at.file != diagnostic.range.file || at.begin < previousEnd || at.begin > at.end || at.end > file.bytes().size()) break;
                    edits.push_back(json::Object{{"range", range(file, at.begin, at.end)}, {"newText", edit.replacement}});
                    previousEnd = at.end;
                }
                if (!edits.empty() && edits.size() == fix.edits.size())
                    fixes.push_back({item, fix.title, std::move(edits), fix.preferred, fix.documentWide});
            }
        }

        using Position = std::pair<std::int64_t, std::int64_t>;

        static inline std::optional<Position> endpoint(const json::Object& span, llvm::StringRef key) {
            const auto* p = span.getObject(key);
            if (!p) return {};
            const auto line = p->getInteger("line"), column = p->getInteger("character");
            if (!line || !column || *line < 0 || *column < 0) return {};
            return Position{*line, *column};
        }

        inline json::Array actions(const std::string& uri, std::int64_t version, const json::Object& params) const {
            json::Array result;
            const auto* context = params.getObject("context");
            const auto* span = params.getObject("range");
            if (!context || !span || fixes.empty()) return result;
            if (const auto* only = context->getArray("only"))
                if (std::ranges::none_of(*only, [](const auto& kind) { return kind.getAsString() == "quickfix"; })) return result;
            const auto* diagnostics = context->getArray("diagnostics");
            const auto start = endpoint(*span, "start"), end = endpoint(*span, "end");
            if (!diagnostics || !start || !end || *start > *end) return result;
            for (const auto& fix : fixes) {
                const auto& d = fix.diagnostic;
                if (d.getObject("data")->getInteger("version") != version) continue;
                const auto selected = [&](const json::Object& at) {
                    const auto first = *endpoint(at, "start"), last = *endpoint(at, "end");
                    return *start == *end ? *start >= first && *start <= last : *start < last && *end > first;
                };
                // The client may omit diagnostic data. Never take edits from
                // the request, even when it echoes a diagnostic verbatim.
                if (std::ranges::none_of(*diagnostics, [&](const auto& value) {
                    const auto* sent = value.getAsObject();
                    if (!sent || sent->getString("source") != "aoo" || sent->getString("code") != d.getString("code")) return false;
                    const auto* range = sent->getObject("range");
                    const auto* data = sent->getObject("data");
                    if (!range || (data && data->getInteger("version") != version)) return false;
                    if (!fix.documentWide) return *range == *d.getObject("range") && selected(*range);
                    return std::ranges::any_of(items, [&](const auto& value) {
                        const auto* published = value.getAsObject();
                        return published && published->getString("code") == d.getString("code")
                            && *published->getObject("range") == *range && selected(*range);
                    });
                })) continue;
                json::Object change{
                    {"textDocument", json::Object{{"uri", uri}, {"version", version}}},
                    {"edits", json::Array(fix.edits)}
                };
                result.push_back(json::Object{
                    {"title", fix.title}, {"kind", "quickfix"}, {"isPreferred", fix.preferred},
                    {"diagnostics", json::Array{json::Object(d)}},
                    {"edit", json::Object{{"documentChanges", json::Array{std::move(change)}}}}
                });
            }
            return result;
        }
    };
} // namespace AOO::LSP