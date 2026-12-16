#pragma once

#include <cstddef>
#include <exception>
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <variant>

#include <llvm/TargetParser/Triple.h>

#include "AnalysisSession.hpp"
#include "CodeActions.hpp"
#include "NavigationBuilder.hpp"
#include "PerformanceLog.hpp"
#include "SourceLocations.hpp"
#include "WatchedInputs.hpp"
#include "Workspace.hpp"
#include "locations.hpp"
#include "protocol.hpp"

namespace AOO::LSP {
    using Diagnostics = std::map<std::string, DocumentDiagnostics>;

    struct DiagnosticWriter {
        SourceLocations& locations;
        Diagnostics results{};

        inline void add(SourceLocations::Location at, int severity, const std::string& code, std::string message, const Diagnostic* diagnostic = nullptr) {
            json::Object item{
                {"range", std::move(at.range)},
                {"severity", severity},
                {"source", "aoo"},
                {"code", code}
            };
            if (diagnostic) {
                if (code == "flow.unreachable") item["tags"] = json::Array{1}; // DiagnosticTag.Unnecessary
                if (!diagnostic->context.empty()) message += "\n" + diagnostic->context;
                if (!diagnostic->help.empty()) message += "\nhelp: " + diagnostic->help;
                json::Array related;
                for (const auto& note : diagnostic->related) {
                    const auto* source = std::get_if<SourceRange>(&note.location);
                    auto target = source ? locations.location(*source) : locations.header(std::get<CLocation>(note.location));
                    related.push_back(json::Object{
                        {"location", json::Object{{"uri", target.uri}, {"range", std::move(target.range)}}},
                        {"message", json::fixUTF8(locations.session.relatedMessage(note))}
                    });
                }
                if (!related.empty()) item["relatedInformation"] = std::move(related);
            }
            item["message"] = json::fixUTF8(message);
            auto& document = results[at.uri];
            if (diagnostic && !diagnostic->fixes.empty()) document.addFixes(locations, at.uri, item, *diagnostic);
            document.items.push_back(std::move(item));
        }

        inline Diagnostics write() {
            const auto& session = locations.session;
            const auto& primary = locations.primary;
            for (const auto& error : session.paths.errors) {
                const auto prefix = error.path.empty() ? std::string{} : SourceInputs::utf8(error.path) + ": ";
                add({primary, point()}, 1, "input.file", prefix + error.message);
            }
            session.forEachDiagnostic(
                [&](const Diagnostic& d) {
                    add(locations.location(d.range), d.severity == DiagnosticSeverity::Error ? 1 : 2, d.code, d.message, &d);
                },
                [&] {
                    for (const auto& d : session.headerDiagnostics.items) {
                        using Level = clang::DiagnosticsEngine;
                        int severity = 3;
                        if (d.level >= Level::Error) severity = 1;
                        else if (d.level == Level::Warning) severity = 2;
                        add(d.location ? locations.header(*d.location) : SourceLocations::Location{primary, point()}, severity, "c." + std::to_string(d.id), d.message);
                    }
                }
            );
            return std::move(results);
        }
    };

    struct Analysis {
        std::size_t programs = 0;
        std::size_t files = 0;
        WatchedInputs inputs;
        Diagnostics diagnostics;
        std::map<std::string, Navigation> navigation;
    };

    // Check each active program once. A shared open document only receives
    // diagnostics from the program chosen for that document.
    inline Analysis analyze(Workspace& workspace, const std::filesystem::path& executable, bool markdown, const PerformanceLog& logger, AnalysisLog* log) {
        auto phase = [log](const char* name) { log->stage(name); };
        if (log) phase("workspace inputs");
        workspace.refresh();
        Analysis result;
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
                if (log) phase("source files");
                Boot::AnalysisSession session(program.options, executable, program.paths, workspace.edits);
                session.headerDiagnostics.lookups.emplace();
                if (log) {
                    ++result.programs;
                    result.files += session.inputs.size();
                }
                session.analyze(Boot::Stage::MIR, false, true, log ? llvm::function_ref<void(const char*)>(phase) : nullptr);
                result.inputs.add(session);
                if (log) phase("editor diagnostics");
                SourceLocations locations{workspace, session, focus->second};
                for (auto& [uri, items] : DiagnosticWriter{locations}.write()) {
                    if (auto it = owners.find(uri); it != owners.end() && it->second != &program) continue;
                    result.diagnostics.try_emplace(uri, std::move(items));
                }
                if (!session.index) return;
                if (log) phase("navigation and editor hints");
                Declarations declarations(session);
                const auto pointerBits = llvm::Triple(program.options.target).getArchPointerBitWidth();
                for (const auto& syntax : session.syntax) {
                    const auto path = syntax.source.path();
                    // Only an untitled buffer owns the program's literal input.
                    if (path.starts_with('<') && !focus->second.starts_with("untitled:")) continue;
                    auto uri = path.starts_with('<') ? focus->second : workspace.uriFor(SourceInputs::filesystemPath(path));
                    auto it = owners.find(uri);
                    if (it == owners.end() || it->second != &program) continue;
                    result.navigation.emplace(uri, NavigationBuilder(declarations, locations, syntax, markdown, pointerBits).build());
                }
            } catch (const std::exception& error) {
                result.inputs.incomplete = true;
                if (logger.enabled(PerformanceLog::Error)) logger.write("error", std::format("Program analysis failed for {}", focus->second));
                showError("AOO analysis failed for " + focus->second + " (" + error.what() + ")");
            }
        };
        for (const auto& program : workspace.programs) check(program);
        for (const auto& [uri, program] : singles) check(program);
        for (const auto& [uri, doc] : workspace.documents) result.diagnostics.try_emplace(uri);
        if (log) phase(nullptr);
        return result;
    }

    inline void publish(const Workspace& workspace, Diagnostics& results, std::set<std::string>& previous) {
        for (const auto& uri : previous) results.try_emplace(uri);
        previous.clear();
        for (auto& [uri, document] : results) {
            auto& items = document.items;
            if (!items.empty() || workspace.documents.contains(uri)) previous.insert(uri);
            json::Object params{{"uri", uri}, {"diagnostics", std::move(items)}};
            if (auto it = workspace.documents.find(uri); it != workspace.documents.end()) params["version"] = it->second.version;
            notify("textDocument/publishDiagnostics", std::move(params));
        }
    }
} // namespace AOO::LSP