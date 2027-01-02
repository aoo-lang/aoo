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
#include "ImportEdits.hpp"
#include "NavigationBuilder.hpp"
#include "PerformanceLog.hpp"
#include "SourceLocations.hpp"
#include "HintTypeNames.hpp"
#include "DestructionHovers.hpp"
#include "syntax/BodyEdits.hpp"
#include "types/IgnoredCode.hpp"
#include "WatchedInputs.hpp"
#include "Workspace.hpp"
#include "locations.hpp"

namespace AOO::LSP {
    using Diagnostics = std::map<std::string, DocumentDiagnostics>;

    struct DiagnosticWriter {
        SourceLocations& locations;
        Diagnostics results{};
        std::map<Frontend::SourceRange, std::optional<Frontend::DiagnosticFix>> missingMethods;
        std::map<Frontend::FileID, std::set<Frontend::Symbol, Frontend::SymbolOrder>> localNames;

        inline std::vector<Frontend::DiagnosticFix> importMethods(Frontend::SourceRange at,
            const std::set<Frontend::DeclarationSite>& traits) {
            const auto& session = locations.session;
            const auto& file = *session.index->files.at(at.file);
            const ImportEdits imports{session, file.ast, file.sourceBytes};
            auto [locals, fresh] = localNames.try_emplace(at.file);
            if (fresh) {
                const auto remember = [&](const Frontend::FileNames& resolved) {
                    for (const auto& binding : resolved.bindings) locals->second.insert(binding.name.symbol);
                };
                const auto& resolved = session.resolved.at(at.file);
                if (resolved.bindings.empty()) remember(Frontend::resolveNames(file, *session.index, session.names, false, true));
                else remember(resolved);
            }
            std::map<std::string, Frontend::DiagnosticEdit> edits;
            for (const auto& [origin, declaration] : traits) {
                const auto path = imports.exportedName({origin, {declaration}},
                    [&](Frontend::Symbol symbol) { return locals->second.contains(symbol); });
                if (!path) continue;
                if (auto edit = imports.addImport(path->first, path->second))
                    edits.try_emplace(path->first + path->second, Frontend::DiagnosticEdit{
                        {at.file, edit->begin, edit->end}, std::move(edit->text)});
            }
            std::vector<Frontend::DiagnosticFix> fixes;
            for (auto& [path, edit] : edits)
                fixes.push_back({"Import " + Frontend::diagnosticCode(path), {std::move(edit)}, edits.size() == 1});
            return fixes;
        }

        inline std::optional<Frontend::DiagnosticFix> addMethods(Frontend::SourceRange at) {
            const auto& session = locations.session;
            const auto info = session.types.requiredMethods.find(at);
            if (info == session.types.requiredMethods.end() || !info->second.consistent) return {};
            const auto& missing = info->second;
            const auto& implementation = missing.implementation;
            const auto& unit = *session.index->files.at(implementation.file);
            const auto& syntax = unit.ast.decls[implementation.declaration.index].syntax;
            const auto* impl = std::get_if<Frontend::TraitImplementationDecl>(&syntax);
            if (!impl || impl->forwarding || impl->body.hole) return {};
            const auto body = impl->body.at.source;
            if (body.file != at.file || body.end <= body.begin || body.end > unit.sourceBytes.size()
                || unit.sourceBytes[body.end - 1] != '}') return {};
            HintTypeNames names{session, at.file};
            names.collect();
            const auto& scope = session.graph.files.at(at.file);
            const auto global = [&](Frontend::Symbol name) { return scope.names.contains(name) || scope.imports.contains(name); };
            std::vector<std::string> stubs;
            for (const auto& [method, type, generic] : missing.methods) {
                if (type <= Frontend::TypeTable::inferred) return {};
                const auto& declaration = session.index->files.at(method.file)->ast.decls[method.declaration.index].syntax;
                const auto* fn = std::get_if<Frontend::FunctionDecl>(&declaration);
                const auto* op = std::get_if<Frontend::OperatorDecl>(&declaration);
                if (fn ? !fn->name || fn->condition || fn->contracts : !op || !op->operation.spelling || op->condition) return {};
                const auto& parameters = fn ? fn->parameters : op->parameters;
                const auto& comptime = fn ? fn->comptimeParameters : op->comptimeParameters;
                const auto& parts = session.types.table[type].parts;
                if (parts.size() != 1 + parameters.items.size()) return {};
                auto signature = names.spellForEdit(parts.front(), session.types, generic);
                if (signature.empty()) return {};
                signature += " ";
                if (fn) signature += session.names.text(fn->name->symbol);
                else signature += Frontend::FunctionInstance::operatorSpelling(session.names.text(*op->operation.spelling));
                if (comptime) {
                    if (generic.size() != comptime->items.size()) return {};
                    signature += "<";
                    bool first = true;
                    for (const auto& parameter : comptime->items) {
                        if (!parameter.name || !parameter.category || session.names.text(*parameter.category) != "type"
                            || parameter.constraint || parameter.pack || !parameter.defaults.empty()
                            || global(parameter.name->symbol)) return {};
                        if (!std::exchange(first, false)) signature += ", ";
                        signature += "type " + std::string(session.names.text(parameter.name->symbol));
                    }
                    signature += ">";
                }
                signature += "(";
                std::set<std::string, std::less<>> bindings;
                for (const auto& parameter : parameters.items) if (parameter.name)
                    bindings.emplace(session.names.text(parameter.name->symbol));
                if (comptime) for (const auto& parameter : comptime->items)
                    bindings.emplace(session.names.text(parameter.name->symbol));
                const auto shadows = [&](std::string_view spelling) {
                    const auto symbol = session.names.find(spelling);
                    return symbol && global(*symbol);
                };
                for (std::size_t i = 0; i != parameters.items.size(); ++i) {
                    const auto& parameter = parameters.items[i];
                    if (i) signature += ", ";
                    if (parameter.transfer) signature += "~";
                    if (parameter.receiver) {
                        signature += parameter.mutableReceiver ? "self!" : "self";
                    } else {
                        const auto spelling = names.spellForEdit(parts[i + 1], session.types, generic);
                        if (spelling.empty() || parameter.expansion || parameter.pack || !parameter.name) return {};
                        auto binding = std::string(session.names.text(parameter.name->symbol));
                        if (shadows(binding)) {
                            do binding.insert(binding.begin(), '_');
                            while (bindings.contains(binding) || shadows(binding));
                            bindings.insert(binding);
                        }
                        signature += spelling + " " + binding;
                    }
                }
                stubs.push_back(signature + ") {...}");
            }
            if (stubs.empty()) return {};
            const auto example = impl->body.members.empty() ? std::nullopt
                : std::optional{unit.ast.decls[impl->body.members.front().index].source.begin};
            return Frontend::DiagnosticFix{"Implement missing trait methods",
                {Frontend::appendBodyItems(unit.sourceBytes, body, example, stubs)}, true};
        }

        inline void add(SourceLocations::Location at, int severity, const std::string& code, std::string message, const Frontend::Diagnostic* diagnostic = nullptr) {
            json::Object item{
                {"range", std::move(at.range)},
                {"severity", severity},
                {"source", "aoo"},
                {"code", code}
            };
            if (code == "flow.discarded") item["tags"] = json::Array{1};
            if (diagnostic) {
                if (const auto* warning = Frontend::findWarning(code); warning && warning->unnecessary)
                    item["tags"] = json::Array{1}; // DiagnosticTag.Unnecessary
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
            item["message"] = json::fixUTF8(message.empty() ? code : message);
            auto& document = results[at.uri];
            if (diagnostic && diagnostic->code == "type.trait-required") {
                auto [fix, fresh] = missingMethods.try_emplace(diagnostic->range);
                if (fresh) fix->second = addMethods(diagnostic->range);
                if (fresh && fix->second) {
                    auto withFix = *diagnostic;
                    withFix.fixes.push_back(*fix->second);
                    document.addFixes(locations, at.uri, item, withFix);
                }
            } else if (diagnostic && !diagnostic->fixes.empty()) document.addFixes(locations, at.uri, item, *diagnostic);
            document.items.push_back(std::move(item));
        }

        inline Diagnostics write() {
            const auto& session = locations.session;
            const auto& primary = locations.primary;
            std::map<Frontend::SourceRange, std::set<Frontend::DeclarationSite>> methodTraits;
            std::set<Frontend::SourceRange> unreachable;
            for (const auto& d : session.types.diagnostics)
                if (!d.traitImportCandidates.empty())
                    methodTraits[d.range].insert(d.traitImportCandidates.begin(), d.traitImportCandidates.end());
            for (const auto& error : session.paths.errors) {
                const auto prefix = error.path.empty() ? std::string{} : SourceInputs::utf8(error.path) + ": ";
                add({primary, point()}, 1, "input.file", prefix + error.message);
            }
            session.forEachDiagnostic(
                [&](const Frontend::Diagnostic& d) {
                    const int severity = d.severity == Frontend::DiagnosticSeverity::Error ? 1 : 2;
                    if (d.code == "flow.unreachable") unreachable.insert(d.range);
                    std::optional<Frontend::Diagnostic> withFix;
                    if (!d.traitImportCandidates.empty())
                        if (auto traits = methodTraits.extract(d.range); traits) {
                            withFix = d;
                            withFix->fixes = importMethods(d.range, traits.mapped());
                        }
                    add(locations.location(d.range), severity, d.code, d.message, withFix ? &*withFix : &d);
                    if (d.severity == Frontend::DiagnosticSeverity::Error && d.outerInstantiation
                        && d.outerInstantiation->file != d.range.file) {
                        auto linked = d;
                        linked.related.insert(linked.related.begin(), {d.range, "Error in this instantiation"});
                        linked.fixes.clear();
                        add(locations.location(*d.outerInstantiation), 1, d.code, d.message, &linked);
                    }
                },
                [&](const Boot::HeaderDiagnostic& d, std::string_view, Frontend::DiagnosticSeverity level) {
                    const int severity = level == Frontend::DiagnosticSeverity::Error ? 1 : d.level == clang::DiagnosticsEngine::Warning ? 2 : 3;
                    add(d.location ? locations.header(*d.location) : SourceLocations::Location{primary, point()}, severity, "c." + std::to_string(d.id), d.message);
                }
            );
            for (const auto& syntax : session.syntax) {
                const auto file = syntax.source.id();
                const Frontend::AST* ast = nullptr;
                if (session.index) if (const auto unit = session.index->files.find(file); unit != session.index->files.end()) ast = &unit->second->ast;
                std::vector<Frontend::SourceRange> ranges;
                Frontend::IgnoredCode{syntax.source, syntax.lexed, syntax.parsed}.discardedContents(ast, session.types,
                    [&](auto at) { ranges.push_back(at); });
                std::ranges::sort(ranges, [](auto a, auto b) { return a.begin == b.begin ? a.end > b.end : a.begin < b.begin; });
                std::size_t covered = 0;
                for (const auto at : ranges) {
                    if (at.end <= covered) continue;
                    covered = at.end;
                    const auto next = unreachable.lower_bound({file, at.begin, 0});
                    if (next != unreachable.end() && next->file == file && next->begin < at.end) continue;
                    if (next != unreachable.begin()) {
                        const auto before = std::prev(next);
                        if (before->file == file && before->end > at.begin) continue;
                    }
                    add(locations.location(at), 4, "flow.discarded", "This code isn't compiled in this program.");
                }
            }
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
        std::map<std::string, CleanupHovers> cleanupHovers;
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
            std::set<Frontend::FileID> openFiles;
            std::optional<Declarations> index;
            std::map<std::string, std::unique_ptr<NavigationBuilder>> builders;
            std::shared_ptr<const NavigationMap> names;
            const auto pointerBits = llvm::Triple(program.options.target).getArchPointerBitWidth();
            const Frontend::CompilationTarget compilationTarget{program.options.target, program.options.buildFlags, program.options.buildOptions};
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
                            openFiles.insert(syntax.source.id());
                            auto& builder = builders[target];
                            builder = std::make_unique<NavigationBuilder>(*index, locations, syntax, markdown, pointerBits);
                            snapshot->emplace(target, builder->build(names->at(target), &compilationTarget));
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
            session.analyze(Boot::Stage::MIR, false, true, phase, ready, check, program.id == 0, &openFiles, nullptr, true);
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
                phase("destruction hovers");
                for (const auto& syntax : session.syntax) for (const auto& [uri, nav] : *result.navigation) {
                    if (nav.source.id() != syntax.source.id()) continue;
                    check();
                    auto hovers = DestructionHovers(session, syntax).collect(nav, check);
                    if (!hovers.empty()) result.cleanupHovers.emplace(uri, std::move(hovers));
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
                                if (declarations.compilerProvided(target.file)) continue;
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