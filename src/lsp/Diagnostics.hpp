#pragma once

#include <cstddef>
#include <exception>
#include <filesystem>
#include <map>
#include <memory>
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

namespace AOO::LSP {
    using Diagnostics = std::map<std::string, DocumentDiagnostics>;

    struct DiagnosticWriter {
        SourceLocations& locations;
        Diagnostics results{};

        inline void add(SourceLocations::Location at, int severity, const std::string& code, std::string message, const Frontend::Diagnostic* diagnostic = nullptr) {
            json::Object item{
                {"range", std::move(at.range)},
                {"severity", severity},
                {"source", "aoo"},
                {"code", code}
            };
            if (diagnostic) {
                if (code == "flow.unreachable" || code == Frontend::ignoredCompilerIdentifier) item["tags"] = json::Array{1}; // DiagnosticTag.Unnecessary
                if (!diagnostic->context.empty()) message += "\n" + diagnostic->context;
                if (!diagnostic->help.empty()) message += "\nhelp: " + diagnostic->help;
                json::Array related;
                for (const auto& note : diagnostic->related) {
                    const auto* source = std::get_if<Frontend::SourceRange>(&note.location);
                    auto target = source ? locations.location(*source) : locations.header(std::get<Frontend::CLocation>(note.location));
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
                [&](const Frontend::Diagnostic& d) {
                    add(locations.location(d.range), d.severity == Frontend::DiagnosticSeverity::Error ? 1 : 2, d.code, d.message, &d);
                    if (d.severity == Frontend::DiagnosticSeverity::Error && d.outerInstantiation
                        && d.outerInstantiation->file != d.range.file) {
                        auto linked = d;
                        linked.related.insert(linked.related.begin(), {d.range, "Error in this instantiation"});
                        linked.fixes.clear();
                        add(locations.location(*d.outerInstantiation), 1, d.code, d.message, &linked);
                    }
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

    using NavigationMap = std::map<std::string, Navigation>;

    struct Analysis {
        std::size_t files = 0;
        std::size_t identities = 0, directoryScans = 0;
        WatchedInputs inputs;
        Diagnostics diagnostics;
        std::shared_ptr<const NavigationMap> navigation = std::make_shared<NavigationMap>();
        std::map<std::string, std::vector<Navigation::InlayHint>> hints;
        std::map<Frontend::SourceRange, std::map<Frontend::SourceRange, SourceLocations::Location>> references;
        std::vector<std::string> runFiles;
        std::string error;
    };

    struct AnalysisObsolete { const char* phase = nullptr; };

    inline Analysis analyze(const Program& program, const WorkspaceInputs& frozen,
        const std::vector<std::string>& documents, const std::filesystem::path& executable,
        bool markdown, Boot::HeaderCache& headers, AnalysisLog* log, llvm::function_ref<bool()> obsolete,
        llvm::function_ref<void(Boot::Stage, std::shared_ptr<const NavigationMap>)> publish) {
        const char* activePhase = "source files";
        auto check = [&] { if (obsolete()) throw AnalysisObsolete{activePhase}; };
        auto phase = [&](const char* name) {
            check();
            if (log) log->stage(name);
            activePhase = name;
        };
        Analysis result;
        const auto& primary = documents.front();
        try {
            phase("source files");
            Boot::PathIdentities identities;
            // The text belongs to the requested revision. An intervening disk
            // replacement may have changed which paths that text aliases.
            const auto workspace = WorkspaceInputs::freeze(frozen.documents, &identities);
            std::map<Frontend::FileID, std::string> openSources;
            std::map<std::string, std::vector<std::string>> owned;
            for (const auto& uri : documents) {
                const auto& input = workspace.documents.at(uri);
                const auto* preferred = input.identity ? workspace.uris.find(*input.identity) : nullptr;
                owned[preferred ? *preferred : uri].push_back(uri);
            }
            auto loaded = [&](const Frontend::SourceFile& source, const std::filesystem::path* path) {
                const auto* uri = path ? workspace.openURI(*path, identities) : &primary;
                if (uri) openSources.emplace(source.id(), *uri);
            };
            Boot::AnalysisSession session(program.options, executable, program.input->paths,
                workspace.edits, &headers, &identities, check, loaded);
            result.files = session.inputs.size();
            result.directoryScans = session.paths.directoryScans - program.input->paths.directoryScans;
            SourceLocations locations{workspace, session, primary, identities, std::move(openSources)};
            std::optional<Declarations> index;
            std::map<std::string, std::unique_ptr<NavigationBuilder>> builders;
            std::shared_ptr<const NavigationMap> names;
            const auto pointerBits = llvm::Triple(program.options.target).getArchPointerBitWidth();
            auto ready = [&](Boot::Stage stage) {
                check();
                auto snapshot = std::make_shared<NavigationMap>();
                if (stage == Boot::Stage::Names) {
                    phase("name navigation");
                    index.emplace(session);
                } else phase("typed navigation");
                for (const auto& syntax : session.syntax) {
                    check();
                    const auto path = syntax.source.path();
                    if (path.starts_with('<') && !primary.starts_with("untitled:")) continue;
                    const auto uri = locations.uris.find(syntax.source.id());
                    if (uri == locations.uris.end()) continue;
                    const auto group = owned.find(uri->second);
                    if (group == owned.end()) continue;
                    for (const auto& target : group->second) {
                        if (*workspace.documents.at(target).text != syntax.source.bytes()) continue;
                        if (snapshot->contains(target)) continue;
                        if (stage == Boot::Stage::Names) {
                            snapshot->emplace(target, ResolvedNavigation(*index, locations, syntax, markdown).ordinaryNames());
                        } else {
                            auto& builder = builders[target];
                            builder = std::make_unique<NavigationBuilder>(*index, locations, syntax, markdown, pointerBits);
                            snapshot->emplace(target, builder->build(names->at(target)));
                        }
                    }
                }
                if (stage == Boot::Stage::Names) names = snapshot;
                else {
                    result.navigation = snapshot;
                    names.reset();
                }
                check();
                if (!snapshot->empty()) publish(stage, std::move(snapshot));
            };
            session.analyze(Boot::Stage::MIR, false, true, phase, ready, check);
            phase("editor diagnostics");
            result.inputs.add(session, identities);
            Boot::PathIndex<bool> runInputs;
            for (const auto* list : {&session.paths.files, &session.paths.headers, &session.paths.standardHeaders, &session.paths.objects})
                for (const auto& path : *list) runInputs.add(identities.get(path), true);
            for (const auto& [uri, doc] : workspace.documents)
                if (doc.identity && (runInputs.find(*doc.identity) || result.inputs.headerIncluded(*doc.identity)))
                    result.runFiles.push_back(uri);
            result.diagnostics = DiagnosticWriter{locations}.write();
            if (index) {
                const auto& declarations = *index;
                phase("editor hints");
                for (auto& [uri, builder] : builders) {
                    check();
                    builder->hints(result.hints[uri]);
                }
                builders.clear();
                phase("editor references");
                std::map<Frontend::SourceRange, std::set<Frontend::SourceRange>> sites;
                std::map<Frontend::FileID, const std::set<std::size_t>*> refinedPatterns;
                for (const auto& [uri, navigation] : *result.navigation) {
                    refinedPatterns.try_emplace(navigation.source.id(), &navigation.refinedPatternNames);
                    for (const auto* indexed : {&navigation.referenceSites, &navigation.referenceBindings})
                        for (const auto& [offset, occurrence] : *indexed)
                            for (auto target : occurrence.targets) {
                                auto& matches = sites[target];
                                matches.insert(target);
                                matches.insert(occurrence.range);
                            }
                }
                std::set<std::string, std::less<>> variantNames;
                for (const auto& [target, uses] : sites)
                    if (const auto* entry = declarations.find(target); entry && entry->kind == SymbolKind::EnumMember)
                        variantNames.insert(declarations.text(target));
                std::map<Frontend::FileID, const Boot::AnalysisSession::Syntax*> syntaxByFile;
                for (const auto& syntax : session.syntax) syntaxByFile.try_emplace(syntax.source.id(), &syntax);
                for (const auto& [file, resolved] : session.resolved) {
                    check();
                    const auto path = session.sources.file(file).path();
                    if (path.starts_with('<') && !locations.uris.contains(file)) continue;
                    auto add = [&](const Declarations::Entry* entry, Frontend::SourceRange at) {
                        if (entry)
                            if (auto found = sites.find(entry->name); found != sites.end()) found->second.insert(at);
                    };
                    std::set<std::size_t> unopenedPatterns;
                    const auto typed = refinedPatterns.find(file);
                    if (typed == refinedPatterns.end()) {
                        if (const auto input = syntaxByFile.find(file); input != syntaxByFile.end()) {
                            auto interested = [&](const Frontend::NameUse& use) {
                                if (variantNames.contains(session.names.text(*use.name))) return true;
                                const auto* lexical = declarations.find(use.target);
                                return lexical && sites.contains(lexical->name);
                            };
                            NavigationBuilder::patternReferences(declarations, locations, *input->second, pointerBits, interested,
                                [&](auto at, const auto* entry) { unopenedPatterns.insert(at.begin); add(entry, at); });
                        }
                    }
                    const auto& refined = typed == refinedPatterns.end() ? unopenedPatterns : *typed->second;
                    for (const auto& use : resolved.uses) {
                        if (use.target.status == Frontend::NameStatus::Error || use.target.kind == "current-module") continue;
                        if (refined.contains(use.range.begin)) continue;
                        add(declarations.find(use.target), use.range);
                    }
                    const auto& scope = session.graph.files.at(file);
                    const auto source = session.sources.file(file).bytes();
                    for (const auto& [name, at] : scope.importSites) {
                        if (source.substr(at.begin, at.end - at.begin) != session.names.text(name)) continue;
                        add(declarations.find(scope.imports.at(name)), at);
                    }
                }
                for (const auto& [target, uses] : sites) {
                    check();
                    auto& matches = result.references[target];
                    for (auto at : uses) matches.emplace(at, locations.location(at, true));
                }
            }
            result.identities = identities.size();
        } catch (const std::exception& error) {
            result.inputs.incomplete = true;
            result.error = "AOO analysis failed for " + primary + " (" + error.what() + ")";
        }
        phase(nullptr);
        return result;
    }
} // namespace AOO::LSP