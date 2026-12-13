#pragma once

#include <algorithm>
#include <cstddef>
#include <exception>
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <utility>

#include "AnalysisSession.hpp"
#include "Workspace.hpp"
#include "locations.hpp"
#include "protocol.hpp"

namespace AOO::LSP {
    using Diagnostics = std::map<std::string, json::Array>;

    struct DiagnosticWriter {
        const Workspace& workspace;
        const Boot::AnalysisSession& session;
        const std::string& primary;
        Diagnostics results;
        SourceManager headers;
        std::map<std::filesystem::path, const SourceFile*> headerFiles;

        struct Location {
            std::string uri;
            json::Object range;
        };

        inline Location header(const CLocation& at) {
            if (at.file.empty() || at.file.starts_with('<')) return {primary, point()};
            const auto path = SourceInputs::filesystemPath(at.file);
            auto [it, fresh] = headerFiles.try_emplace(path, nullptr);
            if (fresh) {
                if (const auto* text = SourceInputs::replacement(workspace.edits, path)) it->second = &headers.add(at.file, *text);
                else it->second = headers.load(path);
            }
            const auto* file = it->second;
            const auto line = at.line ? at.line - 1 : 0, column = at.column ? at.column - 1 : 0;
            const auto uri = workspace.uriFor(path);
            if (!file) return {uri, point(line, column)};
            // Clang columns count bytes. Convert both ends using the actual header.
            auto offset = std::min(file->lineStart(line) + column, file->bytes().size());
            auto end = offset;
            if (offset < file->bytes().size() && !lineBreakWidth(file->bytes(), offset)) end += decodeUTF8(file->bytes(), offset).width;
            return {uri, range(*file, offset, end)};
        }

        inline Location location(SourceRange at) {
            if (auto* origin = session.imports.origin(at)) return header(*origin);
            const auto& file = session.sources.file(at.file);
            auto uri = file.path().starts_with('<') ? primary : workspace.uriFor(SourceInputs::filesystemPath(file.path()));
            return {uri, range(file, at.begin, at.end)};
        }

        inline void add(Location at, int severity, const std::string& code, const std::string& message, const Diagnostic* diagnostic = nullptr) {
            json::Object item{
                {"range", std::move(at.range)},
                {"severity", severity},
                {"source", "aoo"},
                {"code", code},
                {"message", json::fixUTF8(message)}
            };
            if (diagnostic && diagnostic->previous) {
                auto previous = location(*diagnostic->previous);
                item["relatedInformation"] = json::Array{
                    json::Object{
                        {"location", json::Object{{"uri", previous.uri}, {"range", std::move(previous.range)}}},
                        {"message", code == "type.declaration-condition" ? "Declaration condition" : "Previous binding"}
                    }
                };
            }
            results[at.uri].push_back(std::move(item));
        }

        inline Diagnostics write() {
            for (const auto& error : session.paths.errors) {
                const auto prefix = error.path.empty() ? std::string{} : SourceInputs::utf8(error.path) + ": ";
                add({primary, point()}, 1, "input.file", prefix + error.message);
            }
            session.forEachDiagnostic(
                [&](const Diagnostic& d) {
                    add(location(d.range), d.severity == DiagnosticSeverity::Error ? 1 : 2, d.code, session.message(d), &d);
                },
                [&] {
                    for (const auto& d : session.headerDiagnostics.items) {
                        using Level = clang::DiagnosticsEngine;
                        int severity = 3;
                        if (d.level >= Level::Error) severity = 1;
                        else if (d.level == Level::Warning) severity = 2;
                        add(d.location ? header(*d.location) : Location{primary, point()}, severity, "c." + std::to_string(d.id), d.message);
                    }
                }
            );
            return std::move(results);
        }
    };

    // Check each active program once. A shared open document only receives
    // diagnostics from the program chosen for that document.
    inline Diagnostics analyze(Workspace& workspace, const std::filesystem::path& executable) {
        workspace.refresh();
        Diagnostics result;
        std::map<std::string, const Program*> owners;
        std::map<const Program*, std::string> active;
        std::map<std::string, Program> singles;
        for (const auto& [uri, doc] : workspace.documents) {
            if (doc.path.extension() == ".h") continue;
            const auto* owner = workspace.selected(doc);
            if (!owner) owner = &singles.emplace(uri, Program::single(doc)).first->second;
            owners.emplace(uri, owner);
            active.try_emplace(owner, uri);
        }
        auto check = [&](const Program& program) {
            auto focus = active.find(&program);
            if (focus == active.end()) return;
            try {
                Boot::AnalysisSession session(program.options, executable, program.paths, workspace.edits);
                session.analyze(Boot::Stage::MIR);
                DiagnosticWriter writer{workspace, session, focus->second, {}, {}, {}};
                for (auto& [uri, items] : writer.write()) {
                    if (auto it = owners.find(uri); it != owners.end() && it->second != &program) continue;
                    result.try_emplace(uri, std::move(items));
                }
            } catch (const std::exception& error) {
                showError("AOO analysis failed for " + focus->second + " (" + error.what() + ")");
            }
        };
        for (const auto& program : workspace.programs) check(program);
        for (const auto& [uri, program] : singles) check(program);
        for (const auto& [uri, doc] : workspace.documents) result.try_emplace(uri);
        return result;
    }

    inline void publish(const Workspace& workspace, Diagnostics results, std::set<std::string>& previous) {
        for (const auto& uri : previous) results.try_emplace(uri);
        previous.clear();
        for (auto& [uri, items] : results) {
            if (!items.empty() || workspace.documents.contains(uri)) previous.insert(uri);
            json::Object params{{"uri", uri}, {"diagnostics", std::move(items)}};
            if (auto it = workspace.documents.find(uri); it != workspace.documents.end()) params["version"] = it->second.version;
            notify("textDocument/publishDiagnostics", std::move(params));
        }
    }
} // namespace AOO::LSP